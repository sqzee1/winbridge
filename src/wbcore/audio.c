/* audio.c - NtWbUnixCall(WB_UNIX_AUDIO): sound streams on the host
 * (phase 8f).
 *
 * Playback and capture go through libpulse-simple.so.0, loaded with dlopen
 * on first use: PipeWire (pipewire-pulse), PulseAudio and WSLg all speak
 * that protocol. Nothing links against it. Without a server, or with
 * WB_AUDIO=null, streams fall back to a null device that runs on the
 * monotonic clock: writes block once more than the buffer is queued, reads
 * return silence at the real rate, and the delay is what a real device
 * would still have queued. Either way callers see the same pacing.
 *
 * Playback never blocks on the server: WRITE is paced by the same clock as
 * the null device and only queues the data, and a feeder thread per stream
 * hands it to pa_simple_write. A server that stops consuming (seen with
 * WSLg) then stalls the feeder, not the program: its queue drops the oldest
 * data, and CLOSE gives up on a stuck feeder after a second and leaves the
 * stream to it, so releasing an audio client never hangs. For the same
 * reason DELAY comes from the pacing clock and the feeder does the server
 * side of FLUSH: pa_simple_get_latency and pa_simple_flush wait for the
 * server too.
 *
 * Capture is the mirror image: a reader thread per stream moves what
 * pa_simple_read returns into the same kind of queue (oldest data dropped
 * when nobody reads), and READ is paced by the clock like the null device,
 * taking what the queue has and filling the rest with silence. A server
 * that stops producing gives silence, never a blocked program.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE                     /* pthread_timedjoin_np */
#include "wbcore.h"
#include "wb/audioinfo.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---------------- the few libpulse declarations we use ---------------- */

enum { PA_SAMPLE_U8 = 0, PA_SAMPLE_S16LE = 3, PA_SAMPLE_FLOAT32LE = 5, PA_SAMPLE_S32LE = 7, PA_SAMPLE_S24LE = 9 };
enum { PA_STREAM_PLAYBACK = 1, PA_STREAM_RECORD = 2 };

typedef struct { int format; uint32_t rate; uint8_t channels; } pa_sample_spec;
typedef struct { uint32_t maxlength, tlength, prebuf, minreq, fragsize; } pa_buffer_attr;
typedef struct pa_simple pa_simple;

static pa_simple *(*p_pa_simple_new)(const char *server, const char *name, int dir, const char *dev,
                                     const char *stream_name, const pa_sample_spec *ss, const void *map,
                                     const pa_buffer_attr *attr, int *error);
static void      (*p_pa_simple_free)(pa_simple *s);
static int       (*p_pa_simple_write)(pa_simple *s, const void *data, size_t bytes, int *error);
static int       (*p_pa_simple_read)(pa_simple *s, void *data, size_t bytes, int *error);
static int       (*p_pa_simple_drain)(pa_simple *s, int *error);
static int       (*p_pa_simple_flush)(pa_simple *s, int *error);
static uint64_t  (*p_pa_simple_get_latency)(pa_simple *s, int *error);

static pthread_once_t pa_once = PTHREAD_ONCE_INIT;
static int pa_ok;                       /* library loaded */
static wb_audio_probe probe;            /* filled once */

static void pa_load(void)
{
    const char *force = getenv("WB_AUDIO");
    if (force && !strcmp(force, "null")) return;
    void *h = dlopen("libpulse-simple.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!h) return;
#define SYM(name) if (!(*(void **)&p_##name = dlsym(h, #name))) { dlclose(h); return; }
    SYM(pa_simple_new) SYM(pa_simple_free) SYM(pa_simple_write) SYM(pa_simple_read)
    SYM(pa_simple_drain) SYM(pa_simple_flush) SYM(pa_simple_get_latency)
#undef SYM
    pa_ok = 1;
}

static int pa_format(uint32_t f)
{
    switch (f) {
    case WB_AFMT_U8:  return PA_SAMPLE_U8;
    case WB_AFMT_S16: return PA_SAMPLE_S16LE;
    case WB_AFMT_S24: return PA_SAMPLE_S24LE;
    case WB_AFMT_S32: return PA_SAMPLE_S32LE;
    case WB_AFMT_F32: return PA_SAMPLE_FLOAT32LE;
    }
    return -1;
}

static uint32_t sample_bytes(uint32_t f)
{
    static const uint32_t n[] = { 1, 2, 3, 4, 4 };
    return f <= WB_AFMT_F32 ? n[f] : 0;
}

static const char *app_name(void)
{
    const char *n = getenv("WB_AUDIO_NAME");
    return n && *n ? n : "WinBridge";
}

/* is there a server, and does it have a sink / a source? A short-lived
 * stream answers both; the result is kept for the process. */
static void probe_once(void)
{
    pthread_once(&pa_once, pa_load);
    probe.out_rate = 48000;
    probe.out_channels = 2;
    probe.in_rate = 48000;
    probe.in_channels = 2;
    if (pa_ok) {
        pa_sample_spec ss = { PA_SAMPLE_FLOAT32LE, 48000, 2 };
        int err = 0;
        pa_simple *s = p_pa_simple_new(NULL, app_name(), PA_STREAM_PLAYBACK, NULL, "probe", &ss, NULL, NULL, &err);
        if (s) {
            probe.backend = WB_AUDIO_PULSE;
            p_pa_simple_free(s);
            s = p_pa_simple_new(NULL, app_name(), PA_STREAM_RECORD, NULL, "probe", &ss, NULL, NULL, &err);
            if (s) p_pa_simple_free(s);
            else probe.in_channels = 0;
        }
    }
    strcpy(probe.out_name, "Speakers");
    strcpy(probe.in_name, "Microphone");
}

static pthread_once_t probe_ctl = PTHREAD_ONCE_INIT;

/* ---------------- streams ---------------- */

typedef struct {
    pa_simple *pa;              /* NULL = null device */
    uint32_t   capture, rate, frame, buffer_frames;
    int        silence;         /* byte value of a silent sample (0x80 for U8) */
    /* pacing clock, for the null device and for pulse playback */
    pthread_mutex_t lock;
    uint64_t   start_ns;        /* when the first frame was queued (0 = idle) */
    uint64_t   frames;          /* written (playback) or read (capture) since start */
    /* pulse: queue drained (playback) or filled (capture) by the feeder thread; under lock */
    pthread_cond_t cond;
    pthread_t  feeder;
    int        has_feeder, quit, orphan, flush_req;
    uint8_t   *ring;
    uint32_t   ring_size, ring_rd, ring_len;    /* bytes */
} stream;

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void sleep_ns(uint64_t ns)
{
    struct timespec t = { (time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull) };
    while (nanosleep(&t, &t) == -1) {}
}

/* frames the null device has consumed (playback) or produced (capture) */
static uint64_t null_played(stream *s, uint64_t now)
{
    if (!s->start_ns) return 0;
    return (now - s->start_ns) * s->rate / 1000000000ull;
}

static void stream_free(stream *s)
{
    if (s->pa) p_pa_simple_free(s->pa);
    if (s->has_feeder) pthread_cond_destroy(&s->cond);
    pthread_mutex_destroy(&s->lock);
    free(s->ring);
    free(s);
}

static void ring_put(stream *s, const uint8_t *data, uint32_t n);

static void *feeder_main(void *arg)
{
    stream *s = arg;
    uint32_t cap = s->ring_size / 4;
    cap -= cap % s->frame;
    uint8_t *chunk = malloc(cap);
    pthread_mutex_lock(&s->lock);
    while (chunk && s->capture) {               /* capture: server -> queue */
        if (s->quit) break;
        int flush = s->flush_req;
        s->flush_req = 0;
        pthread_mutex_unlock(&s->lock);
        int err = 0;
        if (flush) p_pa_simple_flush(s->pa, &err);
        int r = p_pa_simple_read(s->pa, chunk, cap, &err);
        pthread_mutex_lock(&s->lock);
        if (r < 0) break;                       /* server gone: READ gives silence */
        if (!s->quit && !s->flush_req) ring_put(s, chunk, cap);
    }
    while (chunk && !s->capture) {              /* playback: queue -> server */
        while (!s->quit && !s->ring_len && !s->flush_req) pthread_cond_wait(&s->cond, &s->lock);
        if (s->quit) break;
        if (s->flush_req) {
            s->flush_req = 0;
            pthread_mutex_unlock(&s->lock);
            int err = 0;
            p_pa_simple_flush(s->pa, &err);
            pthread_mutex_lock(&s->lock);
            continue;
        }
        uint32_t n = s->ring_len < cap ? s->ring_len : cap;
        uint32_t first = s->ring_size - s->ring_rd < n ? s->ring_size - s->ring_rd : n;
        memcpy(chunk, s->ring + s->ring_rd, first);
        memcpy(chunk + first, s->ring, n - first);
        s->ring_rd = (s->ring_rd + n) % s->ring_size;
        s->ring_len -= n;
        pthread_cond_broadcast(&s->cond);       /* DRAIN waits for an empty queue */
        pthread_mutex_unlock(&s->lock);
        int err = 0;
        p_pa_simple_write(s->pa, chunk, n, &err);
        pthread_mutex_lock(&s->lock);
    }
    int orphan = s->orphan;
    pthread_mutex_unlock(&s->lock);
    free(chunk);
    if (orphan) stream_free(s);                 /* CLOSE gave up waiting and left it to us */
    return NULL;
}

/* queue for the feeder; when the server stalls, the oldest data goes */
static void ring_put(stream *s, const uint8_t *data, uint32_t n)
{
    if (n > s->ring_size) { data += n - s->ring_size; n = s->ring_size; }
    if (s->ring_len + n > s->ring_size) {
        uint32_t drop = s->ring_len + n - s->ring_size;
        s->ring_rd = (s->ring_rd + drop) % s->ring_size;
        s->ring_len -= drop;
    }
    uint32_t wr = (s->ring_rd + s->ring_len) % s->ring_size;
    uint32_t first = s->ring_size - wr < n ? s->ring_size - wr : n;
    memcpy(s->ring + wr, data, first);
    memcpy(s->ring, data + first, n - first);
    s->ring_len += n;
    pthread_cond_broadcast(&s->cond);
}

static NTSTATUS st_open(wb_audio_stream *p)
{
    pthread_once(&probe_ctl, probe_once);
    int fmt = pa_format(p->format);
    if (fmt < 0 || !p->rate || !p->channels || p->channels > 32 || p->rate > 384000) return STATUS_INVALID_PARAMETER;
    stream *s = calloc(1, sizeof *s);
    if (!s) return STATUS_NO_MEMORY;
    s->capture = p->capture;
    s->rate = p->rate;
    s->frame = sample_bytes(p->format) * p->channels;
    s->silence = p->format == WB_AFMT_U8 ? 0x80 : 0;
    s->buffer_frames = p->buffer_frames ? p->buffer_frames : p->rate / 10;
    pthread_mutex_init(&s->lock, NULL);
    if (probe.backend == WB_AUDIO_PULSE && !(p->capture && !probe.in_channels)) {
        pa_sample_spec ss = { fmt, p->rate, (uint8_t)p->channels };
        uint32_t bytes = s->buffer_frames * s->frame;
        pa_buffer_attr a;
        a.maxlength = (uint32_t)-1;
        a.tlength = p->capture ? (uint32_t)-1 : bytes;
        a.prebuf = (uint32_t)-1;
        a.minreq = (uint32_t)-1;
        a.fragsize = p->capture ? bytes / 2 : (uint32_t)-1;
        int err = 0;
        s->pa = p_pa_simple_new(NULL, app_name(), p->capture ? PA_STREAM_RECORD : PA_STREAM_PLAYBACK, NULL,
                                p->capture ? "capture" : "playback", &ss, NULL, &a, &err);
        if (s->pa) {
            s->ring_size = 2 * bytes;
            s->ring = malloc(s->ring_size);
            pthread_cond_init(&s->cond, NULL);
            s->has_feeder = s->ring && !pthread_create(&s->feeder, NULL, feeder_main, s);
            if (!s->has_feeder) {
                pthread_cond_destroy(&s->cond);
                p_pa_simple_free(s->pa);
                s->pa = NULL;                   /* the null device it is */
            }
        }
    }
    p->backend = s->pa ? WB_AUDIO_PULSE : WB_AUDIO_NULL;
    p->handle = (uint64_t)(uintptr_t)s;
    return STATUS_SUCCESS;
}

static NTSTATUS st_write(stream *s, wb_audio_io *p)
{
    if (s->capture) return STATUS_INVALID_PARAMETER;
    uint32_t n = p->bytes - p->bytes % s->frame;
    if (!n) return STATUS_SUCCESS;
    pthread_mutex_lock(&s->lock);
    if (s->has_feeder) ring_put(s, p->data, n);
    uint64_t now = now_ns();
    uint64_t played = null_played(s, now);
    if (!s->start_ns || played >= s->frames) {          /* idle or underrun: the clock restarts at the queue */
        s->start_ns = now;
        s->frames = 0;
        played = 0;
    }
    s->frames += n / s->frame;
    uint64_t queued = s->frames - played;
    uint64_t start = s->start_ns, target = s->frames;
    pthread_mutex_unlock(&s->lock);
    if (queued > s->buffer_frames) {                    /* wait for room, like a full device buffer */
        uint64_t due = start + (target - s->buffer_frames) * 1000000000ull / s->rate;
        if (due > now) sleep_ns(due - now);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS st_read(stream *s, wb_audio_io *p)
{
    if (!s->capture) return STATUS_INVALID_PARAMETER;
    uint32_t n = p->bytes - p->bytes % s->frame;
    if (!n) return STATUS_SUCCESS;
    pthread_mutex_lock(&s->lock);
    if (!s->start_ns) { s->start_ns = now_ns(); s->frames = 0; }
    s->frames += n / s->frame;
    uint64_t due = s->start_ns + s->frames * 1000000000ull / s->rate;
    pthread_mutex_unlock(&s->lock);
    uint64_t now = now_ns();
    if (due > now) sleep_ns(due - now);
    uint8_t *out = p->data;
    uint32_t got = 0;
    if (s->has_feeder) {                        /* what the reader has; the rest is silence */
        pthread_mutex_lock(&s->lock);
        got = s->ring_len < n ? s->ring_len : n;
        got -= got % s->frame;
        uint32_t first = s->ring_size - s->ring_rd < got ? s->ring_size - s->ring_rd : got;
        memcpy(out, s->ring + s->ring_rd, first);
        memcpy(out + first, s->ring, got - first);
        s->ring_rd = (s->ring_rd + got) % s->ring_size;
        s->ring_len -= got;
        pthread_mutex_unlock(&s->lock);
    }
    memset(out + got, s->silence, n - got);
    return STATUS_SUCCESS;
}

static NTSTATUS st_delay(stream *s, wb_audio_io *p)
{
    if (s->capture) {                           /* captured, not read yet */
        pthread_mutex_lock(&s->lock);
        p->usec = (uint64_t)(s->ring_len / s->frame) * 1000000ull / s->rate;
        pthread_mutex_unlock(&s->lock);
        return STATUS_SUCCESS;
    }
    /* playback, pulse or not: what the pacing clock says is still queued */
    pthread_mutex_lock(&s->lock);
    uint64_t played = null_played(s, now_ns());
    uint64_t q = s->capture || played >= s->frames ? 0 : s->frames - played;
    pthread_mutex_unlock(&s->lock);
    p->usec = q * 1000000ull / s->rate;
    return STATUS_SUCCESS;
}

static NTSTATUS st_drain(stream *s)
{
    if (s->capture) return STATUS_SUCCESS;
    if (s->has_feeder) {                        /* the queue first, bounded: the server may be stuck */
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += 2;
        pthread_mutex_lock(&s->lock);
        while (s->ring_len && pthread_cond_timedwait(&s->cond, &s->lock, &until) == 0) {}
        pthread_mutex_unlock(&s->lock);
    }
    wb_audio_io d = { 0 };
    st_delay(s, &d);
    if (d.usec > 2000000) d.usec = 2000000;
    if (d.usec) sleep_ns(d.usec * 1000ull);
    return STATUS_SUCCESS;
}

static NTSTATUS st_flush(stream *s)
{
    pthread_mutex_lock(&s->lock);
    s->start_ns = 0;
    s->frames = 0;
    s->ring_len = 0;
    if (s->has_feeder) {                        /* the feeder flushes the server: that waits for it */
        s->flush_req = 1;
        pthread_cond_broadcast(&s->cond);
    }
    pthread_mutex_unlock(&s->lock);
    return STATUS_SUCCESS;
}

NTSTATUS wb_audio_call(ULONG func, void *params)
{
    if (!params) return STATUS_INVALID_PARAMETER;
    if (func == WB_AUDIO_PROBE) {
        pthread_once(&probe_ctl, probe_once);
        *(wb_audio_probe *)params = probe;
        return STATUS_SUCCESS;
    }
    if (func == WB_AUDIO_OPEN) return st_open(params);
    wb_audio_io *p = params;
    stream *s = (stream *)(uintptr_t)p->handle;
    if (!s) return STATUS_INVALID_HANDLE;
    switch (func) {
    case WB_AUDIO_WRITE: return st_write(s, p);
    case WB_AUDIO_READ:  return st_read(s, p);
    case WB_AUDIO_DELAY: return st_delay(s, p);
    case WB_AUDIO_DRAIN: return st_drain(s);
    case WB_AUDIO_FLUSH: return st_flush(s);
    case WB_AUDIO_CLOSE:
        if (s->has_feeder) {
            pthread_t f = s->feeder;
            pthread_mutex_lock(&s->lock);
            s->quit = 1;
            pthread_cond_broadcast(&s->cond);
            pthread_mutex_unlock(&s->lock);
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec += 1;
            if (pthread_timedjoin_np(f, NULL, &until) != 0) {
                pthread_mutex_lock(&s->lock);   /* stuck in pa_simple_write: it frees the stream when it returns */
                s->orphan = 1;
                pthread_mutex_unlock(&s->lock);
                pthread_detach(f);
                return STATUS_SUCCESS;
            }
        }
        stream_free(s);
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_PARAMETER;
}

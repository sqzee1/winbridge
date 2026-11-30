/* wave.c - waveOut* and waveIn* over the host's sound server (phase 8f).
 *
 * One device each way (plus WAVE_MAPPER, which is the same device). Every
 * open handle has a worker thread: playback writes the queued WAVEHDRs to a
 * host stream (NtWbUnixCall(WB_UNIX_AUDIO), see wb/audioinfo.h) in 10 ms
 * slices, so reset and pause answer quickly, and hands each header back
 * with WHDR_DONE and WOM_DONE once the host took all of it. Capture fills
 * the queued headers from a host stream that only exists between
 * waveInStart and waveInStop/Reset (no microphone stays open in between).
 *
 * Callbacks (function, event, window, thread) run on the worker thread,
 * as they do on winmm's own thread in Windows; WOM_OPEN/WIM_OPEN and the
 * CLOSE messages come from the caller's thread.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wb/minidll.h"
#include "wb/audioinfo.h"

IMPORT HANDLE CreateThread(void *, SIZE_T, DWORD (__stdcall *)(void *), void *, DWORD, DWORD *);
IMPORT HANDLE CreateEventW(void *, BOOL, BOOL, LPCWSTR);
IMPORT BOOL   SetEvent(HANDLE);
IMPORT DWORD  WaitForSingleObject(HANDLE, DWORD);
IMPORT BOOL   CloseHandle(HANDLE);
IMPORT void   AcquireSRWLockExclusive(void *);
IMPORT void   ReleaseSRWLockExclusive(void *);
IMPORT void   AcquireSRWLockShared(void *);
IMPORT void   ReleaseSRWLockShared(void *);
IMPORT HMODULE LoadLibraryW(LPCWSTR);
IMPORT FARPROC GetProcAddress(HMODULE, const char *);

/* user32 only when a window or thread callback asks for it */
typedef BOOL (__stdcall *post_fn)(UINT_PTR, UINT, WPARAM, LPARAM);
static post_fn user32_post(int thread)
{
    static post_fn win, thr;
    post_fn *slot = thread ? &thr : &win;
    if (!*slot) {
        HMODULE m = LoadLibraryW(u"user32.dll");
        if (m) *slot = (post_fn)(void *)GetProcAddress(m, thread ? "PostThreadMessageW" : "PostMessageW");
    }
    return *slot;
}

#define MMSYSERR_NOERROR      0
#define MMSYSERR_ERROR        1
#define MMSYSERR_BADDEVICEID  2
#define MMSYSERR_NOTENABLED   3
#define MMSYSERR_INVALHANDLE  5
#define MMSYSERR_NODRIVER     6
#define MMSYSERR_NOMEM        7
#define MMSYSERR_NOTSUPPORTED 8
#define MMSYSERR_INVALFLAG    10
#define MMSYSERR_INVALPARAM   11
#define WAVERR_BADFORMAT      32
#define WAVERR_STILLPLAYING   33
#define WAVERR_UNPREPARED     34

#define WAVE_MAPPER           ((UINT)-1)
#define WAVE_FORMAT_QUERY     0x0001
#define CALLBACK_TYPEMASK     0x00070000
#define CALLBACK_NULL         0x00000000
#define CALLBACK_WINDOW       0x00010000
#define CALLBACK_THREAD       0x00020000
#define CALLBACK_FUNCTION     0x00030000
#define CALLBACK_EVENT        0x00050000

#define WOM_OPEN  0x3BB
#define WOM_CLOSE 0x3BC
#define WOM_DONE  0x3BD
#define WIM_OPEN  0x3BE
#define WIM_CLOSE 0x3BF
#define WIM_DATA  0x3C0

#define WHDR_DONE      0x01
#define WHDR_PREPARED  0x02
#define WHDR_BEGINLOOP 0x04
#define WHDR_ENDLOOP   0x08
#define WHDR_INQUEUE   0x10

#define TIME_MS      0x0001
#define TIME_SAMPLES 0x0002
#define TIME_BYTES   0x0004

typedef struct {
    WORD  wFormatTag, nChannels;
    DWORD nSamplesPerSec, nAvgBytesPerSec;
    WORD  nBlockAlign, wBitsPerSample, cbSize;
} __attribute__((packed)) WAVEFORMATEX;

typedef struct {
    WAVEFORMATEX Format;
    WORD  wValidBitsPerSample;
    DWORD dwChannelMask;
    GUID  SubFormat;
} __attribute__((packed)) WAVEFORMATEXTENSIBLE;

typedef struct wavehdr_tag {
    char *lpData;
    DWORD dwBufferLength, dwBytesRecorded;
    DWORD_PTR dwUser;
    DWORD dwFlags, dwLoops;
    struct wavehdr_tag *lpNext;
    DWORD_PTR reserved;
} WAVEHDR;

typedef struct {
    UINT wType;
    union { DWORD ms, sample, cb, ticks; struct { BYTE hour, min, sec, frame, fps, dummy, pad[2]; } smpte; DWORD songptrpos; } u;
} MMTIME;

typedef struct { WORD wMid, wPid; UINT vDriverVersion; WCHAR szPname[32]; DWORD dwFormats; WORD wChannels, wReserved1; DWORD dwSupport; } WAVEOUTCAPSW;
typedef struct { WORD wMid, wPid; UINT vDriverVersion; char  szPname[32]; DWORD dwFormats; WORD wChannels, wReserved1; DWORD dwSupport; } WAVEOUTCAPSA;
typedef struct { WORD wMid, wPid; UINT vDriverVersion; WCHAR szPname[32]; DWORD dwFormats; WORD wChannels, wReserved1; } WAVEINCAPSW;
typedef struct { WORD wMid, wPid; UINT vDriverVersion; char  szPname[32]; DWORD dwFormats; WORD wChannels, wReserved1; } WAVEINCAPSA;

typedef void (__stdcall *wave_cb)(HANDLE h, UINT msg, DWORD_PTR inst, DWORD_PTR p1, DWORD_PTR p2);

static wb_audio_probe probe;
static LONG probed;

static const wb_audio_probe *audio_probe(void)
{
    if (!__atomic_load_n(&probed, __ATOMIC_ACQUIRE)) {
        wb_audio_probe p;
        memset(&p, 0, sizeof p);
        if (NtWbUnixCall(WB_UNIX_AUDIO, WB_AUDIO_PROBE, &p) != 0) { p.out_rate = 48000; p.out_channels = 2; }
        probe = p;
        __atomic_store_n(&probed, 1, __ATOMIC_RELEASE);
    }
    return &probe;
}

static UINT num_in(void) { return audio_probe()->in_channels ? 1 : 0; }

/* ---------------- formats ---------------- */

static const GUID sub_pcm   = { 0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };
static const GUID sub_float = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };

/* a WB_AFMT_* for the format, or -1 (WAVERR_BADFORMAT) */
static int host_format(const WAVEFORMATEX *f)
{
    if (!f || !f->nChannels || f->nChannels > 8 || f->nSamplesPerSec < 1000 || f->nSamplesPerSec > 384000) return -1;
    int is_float;
    if (f->wFormatTag == 1) is_float = 0;
    else if (f->wFormatTag == 3) is_float = 1;
    else if (f->wFormatTag == 0xFFFE && f->cbSize >= 22) {
        GUID sub;
        memcpy(&sub, &((const WAVEFORMATEXTENSIBLE *)f)->SubFormat, sizeof sub);
        if (guid_eq(&sub, &sub_pcm)) is_float = 0;
        else if (guid_eq(&sub, &sub_float)) is_float = 1;
        else return -1;
    } else return -1;
    if (f->nBlockAlign != f->nChannels * (f->wBitsPerSample / 8) ||
        f->nAvgBytesPerSec != f->nSamplesPerSec * f->nBlockAlign) return -1;
    if (is_float) return f->wBitsPerSample == 32 ? WB_AFMT_F32 : -1;
    switch (f->wBitsPerSample) {
    case 8:  return WB_AFMT_U8;
    case 16: return WB_AFMT_S16;
    case 24: return WB_AFMT_S24;
    case 32: return WB_AFMT_S32;
    }
    return -1;
}

/* ---------------- devices ---------------- */

enum { CMD_NONE, CMD_RESET, CMD_QUIT };

typedef struct wave_dev {
    DWORD    magic;
    int      capture;
    void    *lock;              /* SRW lock */
    HANDLE   thread, wake, ack;
    WAVEHDR *head, *tail;       /* queued, not yet given back */
    int      cmd;               /* CMD_*, handled by the worker, then ack */
    int      paused;            /* playback: waveOutPause; capture: !started */
    uint64_t stream;            /* host stream (capture: only while started) */
    int      afmt;
    WAVEFORMATEX fmt;
    DWORD    cb_type;
    DWORD_PTR cb, inst;
    uint64_t bytes;             /* played/recorded since open or reset */
    DWORD    volume;
} wave_dev;

#define MAGIC_OUT 0x574F5554    /* 'WOUT' */
#define MAGIC_IN  0x5749494E    /* 'WIIN' */

static void run_cmd(wave_dev *d, int c);

/* Open devices, so a stale or made-up handle (or a device id passed where
 * a handle may be) is rejected without being dereferenced. */
#define MAX_DEVS 64
static wave_dev *live[MAX_DEVS];
static void *live_lock;

static int dev_register(wave_dev *d)
{
    int ok = 0;
    AcquireSRWLockExclusive(&live_lock);
    for (int i = 0; i < MAX_DEVS && !ok; i++) if (!live[i]) { live[i] = d; ok = 1; }
    ReleaseSRWLockExclusive(&live_lock);
    return ok;
}

static void dev_unregister(wave_dev *d)
{
    AcquireSRWLockExclusive(&live_lock);
    for (int i = 0; i < MAX_DEVS; i++) if (live[i] == d) live[i] = NULL;
    ReleaseSRWLockExclusive(&live_lock);
}

static wave_dev *dev_of(HANDLE h, int capture)
{
    wave_dev *found = NULL;
    if (!h) return NULL;
    AcquireSRWLockShared(&live_lock);
    for (int i = 0; i < MAX_DEVS; i++)
        if (live[i] == (wave_dev *)h && live[i]->magic == (capture ? MAGIC_IN : MAGIC_OUT)) found = live[i];
    ReleaseSRWLockShared(&live_lock);
    return found;
}

static void notify(wave_dev *d, UINT msg, DWORD_PTR p1)
{
    switch (d->cb_type) {
    case CALLBACK_FUNCTION: if (d->cb) ((wave_cb)d->cb)((HANDLE)d, msg, d->inst, p1, 0); break;
    case CALLBACK_EVENT:    if (d->cb) SetEvent((HANDLE)d->cb); break;
    case CALLBACK_WINDOW:
    case CALLBACK_THREAD: {
        post_fn post = d->cb ? user32_post(d->cb_type == CALLBACK_THREAD) : NULL;
        if (post) post(d->cb, msg, (WPARAM)d, (LPARAM)p1);
        break;
    }
    }
}

static int audio_open(wave_dev *d)
{
    wb_audio_stream s;
    memset(&s, 0, sizeof s);
    s.capture = (uint32_t)d->capture;
    s.rate = d->fmt.nSamplesPerSec;
    s.channels = d->fmt.nChannels;
    s.format = (uint32_t)d->afmt;
    s.buffer_frames = d->fmt.nSamplesPerSec / 20;       /* 50 ms in the device */
    if (NtWbUnixCall(WB_UNIX_AUDIO, WB_AUDIO_OPEN, &s) != 0) return 0;
    d->stream = s.handle;
    return 1;
}

static void audio_simple(wave_dev *d, ULONG func)
{
    if (!d->stream) return;
    wb_audio_io io;
    memset(&io, 0, sizeof io);
    io.handle = d->stream;
    NtWbUnixCall(WB_UNIX_AUDIO, func, &io);
    if (func == WB_AUDIO_CLOSE) d->stream = 0;
}

static uint64_t audio_delay_bytes(wave_dev *d)
{
    if (!d->stream) return 0;
    wb_audio_io io;
    memset(&io, 0, sizeof io);
    io.handle = d->stream;
    if (NtWbUnixCall(WB_UNIX_AUDIO, WB_AUDIO_DELAY, &io) != 0) return 0;
    uint64_t frames = io.usec * d->fmt.nSamplesPerSec / 1000000;
    return frames * d->fmt.nBlockAlign;
}

/* hand back every queued header (reset) */
static void return_all(wave_dev *d)
{
    for (;;) {
        AcquireSRWLockExclusive(&d->lock);
        WAVEHDR *h = d->head;
        if (h) { d->head = h->lpNext; if (!d->head) d->tail = NULL; }
        ReleaseSRWLockExclusive(&d->lock);
        if (!h) break;
        h->lpNext = NULL;
        h->dwFlags = (h->dwFlags & ~WHDR_INQUEUE) | WHDR_DONE;
        notify(d, d->capture ? WIM_DATA : WOM_DONE, (DWORD_PTR)h);
    }
}

/* the command waiting for the worker, if any; called with the lock free */
static int take_cmd(wave_dev *d)
{
    AcquireSRWLockExclusive(&d->lock);
    int c = d->cmd;
    ReleaseSRWLockExclusive(&d->lock);
    return c;
}

static int do_cmd(wave_dev *d, int c)
{
    if (c == CMD_NONE) return 0;
    if (d->capture) audio_simple(d, WB_AUDIO_CLOSE);
    else audio_simple(d, WB_AUDIO_FLUSH);
    return_all(d);
    AcquireSRWLockExclusive(&d->lock);
    d->cmd = CMD_NONE;
    d->bytes = 0;
    if (d->capture) d->paused = 1;
    ReleaseSRWLockExclusive(&d->lock);
    SetEvent(d->ack);
    return c == CMD_QUIT;
}

static DWORD __stdcall out_worker(void *arg)
{
    wave_dev *d = arg;
    DWORD slice = d->fmt.nAvgBytesPerSec / 100;               /* 10 ms */
    slice -= slice % d->fmt.nBlockAlign;
    if (!slice) slice = d->fmt.nBlockAlign;
    for (;;) {
        int c = take_cmd(d);
        if (do_cmd(d, c)) return 0;
        AcquireSRWLockExclusive(&d->lock);
        WAVEHDR *h = d->paused ? NULL : d->head;
        ReleaseSRWLockExclusive(&d->lock);
        if (!h) { WaitForSingleObject(d->wake, INFINITE); continue; }

        /* one header, or the loop it starts: [BEGINLOOP .. ENDLOOP] x dwLoops */
        DWORD loops = (h->dwFlags & WHDR_BEGINLOOP) && (h->dwFlags & WHDR_ENDLOOP) && h->dwLoops ? h->dwLoops : 1;
        int aborted = 0;
        for (DWORD l = 0; l < loops && !aborted; l++) {
            DWORD off = 0;
            while (off < h->dwBufferLength) {
                if (take_cmd(d) != CMD_NONE) { aborted = 1; break; }
                AcquireSRWLockExclusive(&d->lock);
                int paused = d->paused;
                ReleaseSRWLockExclusive(&d->lock);
                if (paused) { WaitForSingleObject(d->wake, 20); continue; }
                DWORD n = h->dwBufferLength - off < slice ? h->dwBufferLength - off : slice;
                wb_audio_io io;
                memset(&io, 0, sizeof io);
                io.handle = d->stream;
                io.data = h->lpData + off;
                io.bytes = n;
                NtWbUnixCall(WB_UNIX_AUDIO, WB_AUDIO_WRITE, &io);
                off += n;
                AcquireSRWLockExclusive(&d->lock);
                d->bytes += n;
                ReleaseSRWLockExclusive(&d->lock);
            }
        }
        if (aborted) continue;                                 /* do_cmd returns it with the rest */
        AcquireSRWLockExclusive(&d->lock);
        if (d->head == h) { d->head = h->lpNext; if (!d->head) d->tail = NULL; }
        ReleaseSRWLockExclusive(&d->lock);
        h->lpNext = NULL;
        h->dwFlags = (h->dwFlags & ~WHDR_INQUEUE) | WHDR_DONE;
        notify(d, WOM_DONE, (DWORD_PTR)h);
    }
}

static DWORD __stdcall in_worker(void *arg)
{
    wave_dev *d = arg;
    DWORD slice = d->fmt.nAvgBytesPerSec / 100;
    slice -= slice % d->fmt.nBlockAlign;
    if (!slice) slice = d->fmt.nBlockAlign;
    for (;;) {
        int c = take_cmd(d);
        if (do_cmd(d, c)) return 0;
        AcquireSRWLockExclusive(&d->lock);
        int stopped = d->paused;
        WAVEHDR *h = stopped ? NULL : d->head;
        ReleaseSRWLockExclusive(&d->lock);
        if (stopped) audio_simple(d, WB_AUDIO_CLOSE);          /* the microphone is open only while started */
        if (!h) { WaitForSingleObject(d->wake, INFINITE); continue; }
        if (!d->stream && !audio_open(d)) {                    /* no microphone after all: hand back empty */
            h->dwBytesRecorded = 0;
        }
        int stop = 0;
        while (h->dwBytesRecorded < h->dwBufferLength) {
            if (take_cmd(d) != CMD_NONE) { stop = 2; break; }
            AcquireSRWLockExclusive(&d->lock);
            int paused = d->paused;
            ReleaseSRWLockExclusive(&d->lock);
            if (paused) { stop = 1; break; }                   /* waveInStop: the current buffer is done */
            DWORD n = h->dwBufferLength - h->dwBytesRecorded;
            n -= n % d->fmt.nBlockAlign;
            if (!n) break;
            if (n > slice) n = slice;
            wb_audio_io io;
            memset(&io, 0, sizeof io);
            io.handle = d->stream;
            io.data = h->lpData + h->dwBytesRecorded;
            io.bytes = n;
            if (!d->stream || NtWbUnixCall(WB_UNIX_AUDIO, WB_AUDIO_READ, &io) != 0) memset(io.data, 0, n);
            h->dwBytesRecorded += n;
            AcquireSRWLockExclusive(&d->lock);
            d->bytes += n;
            ReleaseSRWLockExclusive(&d->lock);
        }
        if (stop == 2) continue;
        if (stop == 1 && !h->dwBytesRecorded) continue;         /* untouched buffers stay queued */
        AcquireSRWLockExclusive(&d->lock);
        if (d->head == h) { d->head = h->lpNext; if (!d->head) d->tail = NULL; }
        ReleaseSRWLockExclusive(&d->lock);
        h->lpNext = NULL;
        h->dwFlags = (h->dwFlags & ~WHDR_INQUEUE) | WHDR_DONE;
        notify(d, WIM_DATA, (DWORD_PTR)h);
    }
}

static UINT dev_open(HANDLE *out, UINT id, const WAVEFORMATEX *fmt, DWORD_PTR cb, DWORD_PTR inst, DWORD flags,
                     int capture)
{
    if (!fmt) return MMSYSERR_INVALPARAM;
    if (id != WAVE_MAPPER && id != 0) return MMSYSERR_BADDEVICEID;
    if (capture && !num_in()) return MMSYSERR_BADDEVICEID;
    int afmt = host_format(fmt);
    if (afmt < 0) return WAVERR_BADFORMAT;
    DWORD type = flags & CALLBACK_TYPEMASK;
    if (type != CALLBACK_NULL && type != CALLBACK_WINDOW && type != CALLBACK_THREAD && type != CALLBACK_FUNCTION &&
        type != CALLBACK_EVENT) return MMSYSERR_INVALFLAG;
    if (flags & WAVE_FORMAT_QUERY) return MMSYSERR_NOERROR;
    if (!out) return MMSYSERR_INVALPARAM;

    wave_dev *d = heap_zalloc(sizeof *d);
    if (!d) return MMSYSERR_NOMEM;
    d->capture = capture;
    d->afmt = afmt;
    memcpy(&d->fmt, fmt, sizeof d->fmt);
    d->cb_type = type;
    d->cb = cb;
    d->inst = inst;
    d->paused = capture;                                       /* capture waits for waveInStart */
    d->volume = 0xFFFFFFFF;
    d->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    d->ack = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!capture && !audio_open(d)) {
        CloseHandle(d->wake); CloseHandle(d->ack); heap_free(d);
        return MMSYSERR_NODRIVER;
    }
    d->magic = capture ? MAGIC_IN : MAGIC_OUT;
    d->thread = CreateThread(NULL, 0, capture ? in_worker : out_worker, d, 0, NULL);
    if (!d->thread || !dev_register(d)) {
        if (d->thread) { run_cmd(d, CMD_QUIT); WaitForSingleObject(d->thread, INFINITE); CloseHandle(d->thread); }
        audio_simple(d, WB_AUDIO_CLOSE);
        CloseHandle(d->wake); CloseHandle(d->ack); heap_free(d);
        return MMSYSERR_NOMEM;
    }
    *out = (HANDLE)d;
    notify(d, capture ? WIM_OPEN : WOM_OPEN, 0);
    return MMSYSERR_NOERROR;
}

static void run_cmd(wave_dev *d, int c)
{
    AcquireSRWLockExclusive(&d->lock);
    d->cmd = c;
    ReleaseSRWLockExclusive(&d->lock);
    SetEvent(d->wake);
    WaitForSingleObject(d->ack, INFINITE);
}

static UINT dev_close(HANDLE h, int capture)
{
    wave_dev *d = dev_of(h, capture);
    if (!d) return MMSYSERR_INVALHANDLE;
    AcquireSRWLockExclusive(&d->lock);
    int busy = d->head != NULL;
    ReleaseSRWLockExclusive(&d->lock);
    if (busy) return WAVERR_STILLPLAYING;
    if (!capture) audio_simple(d, WB_AUDIO_DRAIN);             /* WOM_DONE came when the host took the data */
    run_cmd(d, CMD_QUIT);
    WaitForSingleObject(d->thread, INFINITE);
    CloseHandle(d->thread);
    audio_simple(d, WB_AUDIO_CLOSE);
    dev_unregister(d);
    d->magic = 0;
    notify(d, capture ? WIM_CLOSE : WOM_CLOSE, 0);
    CloseHandle(d->wake);
    CloseHandle(d->ack);
    heap_free(d);
    return MMSYSERR_NOERROR;
}

static UINT hdr_prepare(HANDLE h, WAVEHDR *hdr, UINT size, int capture)
{
    if (!dev_of(h, capture)) return MMSYSERR_INVALHANDLE;
    if (!hdr || size < sizeof *hdr) return MMSYSERR_INVALPARAM;
    if (hdr->dwFlags & WHDR_INQUEUE) return WAVERR_STILLPLAYING;
    hdr->dwFlags |= WHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

static UINT hdr_unprepare(HANDLE h, WAVEHDR *hdr, UINT size, int capture)
{
    if (!dev_of(h, capture)) return MMSYSERR_INVALHANDLE;
    if (!hdr || size < sizeof *hdr) return MMSYSERR_INVALPARAM;
    if (hdr->dwFlags & WHDR_INQUEUE) return WAVERR_STILLPLAYING;
    hdr->dwFlags &= ~WHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

static UINT hdr_queue(HANDLE h, WAVEHDR *hdr, UINT size, int capture)
{
    wave_dev *d = dev_of(h, capture);
    if (!d) return MMSYSERR_INVALHANDLE;
    if (!hdr || size < sizeof *hdr || !hdr->lpData) return MMSYSERR_INVALPARAM;
    if (!(hdr->dwFlags & WHDR_PREPARED)) return WAVERR_UNPREPARED;
    if (hdr->dwFlags & WHDR_INQUEUE) return WAVERR_STILLPLAYING;
    hdr->dwFlags = (hdr->dwFlags & ~WHDR_DONE) | WHDR_INQUEUE;
    hdr->lpNext = NULL;
    if (capture) hdr->dwBytesRecorded = 0;
    AcquireSRWLockExclusive(&d->lock);
    if (d->tail) d->tail->lpNext = hdr; else d->head = hdr;
    d->tail = hdr;
    ReleaseSRWLockExclusive(&d->lock);
    SetEvent(d->wake);
    return MMSYSERR_NOERROR;
}

static UINT dev_position(HANDLE h, MMTIME *t, UINT size, int capture)
{
    wave_dev *d = dev_of(h, capture);
    if (!d) return MMSYSERR_INVALHANDLE;
    if (!t || size < sizeof(UINT) + sizeof(DWORD)) return MMSYSERR_INVALPARAM;
    AcquireSRWLockExclusive(&d->lock);
    uint64_t b = d->bytes;
    ReleaseSRWLockExclusive(&d->lock);
    if (!capture) {
        uint64_t q = audio_delay_bytes(d);
        b = q < b ? b - q : 0;
    }
    switch (t->wType) {
    case TIME_SAMPLES: t->u.sample = (DWORD)(b / d->fmt.nBlockAlign); break;
    case TIME_MS:      t->u.ms = (DWORD)(b * 1000 / d->fmt.nAvgBytesPerSec); break;
    default:           t->wType = TIME_BYTES; t->u.cb = (DWORD)b; break;
    }
    return MMSYSERR_NOERROR;
}

static void caps_name(WCHAR *dst, const char *name)
{
    int i = 0;
    for (; name[i] && i < 31; i++) dst[i] = (WCHAR)(BYTE)name[i];
    dst[i] = 0;
}

/* ---------------- waveOut ---------------- */

EXPORT UINT waveOutGetNumDevs(void) { audio_probe(); return 1; }

EXPORT UINT waveOutGetDevCapsW(UINT_PTR id, WAVEOUTCAPSW *caps, UINT size)
{
    if (!caps) return MMSYSERR_INVALPARAM;
    if (id != 0 && id != (UINT_PTR)WAVE_MAPPER && id != (UINT)WAVE_MAPPER) {
        if (dev_of((HANDLE)id, 0)) id = 0; else return MMSYSERR_BADDEVICEID;
    }
    WAVEOUTCAPSW c;
    memset(&c, 0, sizeof c);
    c.wMid = 1;                                                /* MM_MICROSOFT */
    c.wPid = id == 0 ? 101 : 2;                                /* MM_MSFT_WDMAUDIO_WAVEOUT / MM_WAVE_MAPPER */
    c.vDriverVersion = 0x0A00;
    caps_name(c.szPname, id == 0 ? audio_probe()->out_name : "Microsoft Sound Mapper");
    c.dwFormats = 0xFFFFF;
    c.wChannels = 2;
    c.dwSupport = 0x2C;                                        /* VOLUME | LRVOLUME | SAMPLEACCURATE */
    memcpy(caps, &c, size < sizeof c ? size : sizeof c);
    return MMSYSERR_NOERROR;
}

EXPORT UINT waveOutGetDevCapsA(UINT_PTR id, WAVEOUTCAPSA *caps, UINT size)
{
    if (!caps) return MMSYSERR_INVALPARAM;
    WAVEOUTCAPSW w;
    UINT r = waveOutGetDevCapsW(id, &w, sizeof w);
    if (r) return r;
    WAVEOUTCAPSA a;
    memset(&a, 0, sizeof a);
    a.wMid = w.wMid; a.wPid = w.wPid; a.vDriverVersion = w.vDriverVersion;
    for (int i = 0; i < 32; i++) a.szPname[i] = (char)w.szPname[i];
    a.dwFormats = w.dwFormats; a.wChannels = w.wChannels; a.dwSupport = w.dwSupport;
    memcpy(caps, &a, size < sizeof a ? size : sizeof a);
    return MMSYSERR_NOERROR;
}

EXPORT UINT waveOutOpen(HANDLE *out, UINT id, const WAVEFORMATEX *fmt, DWORD_PTR cb, DWORD_PTR inst, DWORD flags)
{
    return dev_open(out, id, fmt, cb, inst, flags, 0);
}

EXPORT UINT waveOutClose(HANDLE h) { return dev_close(h, 0); }
EXPORT UINT waveOutPrepareHeader(HANDLE h, WAVEHDR *hdr, UINT size) { return hdr_prepare(h, hdr, size, 0); }
EXPORT UINT waveOutUnprepareHeader(HANDLE h, WAVEHDR *hdr, UINT size) { return hdr_unprepare(h, hdr, size, 0); }
EXPORT UINT waveOutWrite(HANDLE h, WAVEHDR *hdr, UINT size) { return hdr_queue(h, hdr, size, 0); }
EXPORT UINT waveOutGetPosition(HANDLE h, MMTIME *t, UINT size) { return dev_position(h, t, size, 0); }

EXPORT UINT waveOutReset(HANDLE h)
{
    wave_dev *d = dev_of(h, 0);
    if (!d) return MMSYSERR_INVALHANDLE;
    run_cmd(d, CMD_RESET);
    AcquireSRWLockExclusive(&d->lock);
    d->paused = 0;
    ReleaseSRWLockExclusive(&d->lock);
    return MMSYSERR_NOERROR;
}

EXPORT UINT waveOutPause(HANDLE h)
{
    wave_dev *d = dev_of(h, 0);
    if (!d) return MMSYSERR_INVALHANDLE;
    AcquireSRWLockExclusive(&d->lock);
    d->paused = 1;
    ReleaseSRWLockExclusive(&d->lock);
    return MMSYSERR_NOERROR;
}

EXPORT UINT waveOutRestart(HANDLE h)
{
    wave_dev *d = dev_of(h, 0);
    if (!d) return MMSYSERR_INVALHANDLE;
    AcquireSRWLockExclusive(&d->lock);
    d->paused = 0;
    ReleaseSRWLockExclusive(&d->lock);
    SetEvent(d->wake);
    return MMSYSERR_NOERROR;
}

EXPORT UINT waveOutBreakLoop(HANDLE h) { return dev_of(h, 0) ? MMSYSERR_NOERROR : MMSYSERR_INVALHANDLE; }

EXPORT UINT waveOutGetVolume(HANDLE h, DWORD *vol)
{
    if (!vol) return MMSYSERR_INVALPARAM;
    wave_dev *d = dev_of(h, 0);
    *vol = d ? d->volume : 0xFFFFFFFF;
    return MMSYSERR_NOERROR;
}

EXPORT UINT waveOutSetVolume(HANDLE h, DWORD vol)
{
    wave_dev *d = dev_of(h, 0);
    if (d) d->volume = vol;
    return MMSYSERR_NOERROR;
}

EXPORT UINT waveOutGetID(HANDLE h, UINT *id)
{
    if (!dev_of(h, 0)) return MMSYSERR_INVALHANDLE;
    if (!id) return MMSYSERR_INVALPARAM;
    *id = 0;
    return MMSYSERR_NOERROR;
}

EXPORT UINT waveOutMessage(HANDLE h, UINT msg, DWORD_PTR p1, DWORD_PTR p2)
{
    (void)h; (void)msg; (void)p1; (void)p2;
    return MMSYSERR_NOTSUPPORTED;
}

/* ---------------- waveIn ---------------- */

EXPORT UINT waveInGetNumDevs(void) { return num_in(); }

EXPORT UINT waveInGetDevCapsW(UINT_PTR id, WAVEINCAPSW *caps, UINT size)
{
    if (!caps) return MMSYSERR_INVALPARAM;
    if (!num_in()) return MMSYSERR_BADDEVICEID;
    if (id != 0 && id != (UINT_PTR)WAVE_MAPPER && id != (UINT)WAVE_MAPPER) {
        if (dev_of((HANDLE)id, 1)) id = 0; else return MMSYSERR_BADDEVICEID;
    }
    WAVEINCAPSW c;
    memset(&c, 0, sizeof c);
    c.wMid = 1;
    c.wPid = id == 0 ? 100 : 3;                                /* MM_MSFT_WDMAUDIO_WAVEIN / MM_WAVE_MAPPER */
    c.vDriverVersion = 0x0A00;
    caps_name(c.szPname, id == 0 ? audio_probe()->in_name : "Microsoft Sound Mapper");
    c.dwFormats = 0xFFFFF;
    c.wChannels = 2;
    memcpy(caps, &c, size < sizeof c ? size : sizeof c);
    return MMSYSERR_NOERROR;
}

EXPORT UINT waveInGetDevCapsA(UINT_PTR id, WAVEINCAPSA *caps, UINT size)
{
    if (!caps) return MMSYSERR_INVALPARAM;
    WAVEINCAPSW w;
    UINT r = waveInGetDevCapsW(id, &w, sizeof w);
    if (r) return r;
    WAVEINCAPSA a;
    memset(&a, 0, sizeof a);
    a.wMid = w.wMid; a.wPid = w.wPid; a.vDriverVersion = w.vDriverVersion;
    for (int i = 0; i < 32; i++) a.szPname[i] = (char)w.szPname[i];
    a.dwFormats = w.dwFormats; a.wChannels = w.wChannels;
    memcpy(caps, &a, size < sizeof a ? size : sizeof a);
    return MMSYSERR_NOERROR;
}

EXPORT UINT waveInOpen(HANDLE *out, UINT id, const WAVEFORMATEX *fmt, DWORD_PTR cb, DWORD_PTR inst, DWORD flags)
{
    return dev_open(out, id, fmt, cb, inst, flags, 1);
}

EXPORT UINT waveInClose(HANDLE h) { return dev_close(h, 1); }
EXPORT UINT waveInPrepareHeader(HANDLE h, WAVEHDR *hdr, UINT size) { return hdr_prepare(h, hdr, size, 1); }
EXPORT UINT waveInUnprepareHeader(HANDLE h, WAVEHDR *hdr, UINT size) { return hdr_unprepare(h, hdr, size, 1); }
EXPORT UINT waveInAddBuffer(HANDLE h, WAVEHDR *hdr, UINT size) { return hdr_queue(h, hdr, size, 1); }
EXPORT UINT waveInGetPosition(HANDLE h, MMTIME *t, UINT size) { return dev_position(h, t, size, 1); }

EXPORT UINT waveInStart(HANDLE h)
{
    wave_dev *d = dev_of(h, 1);
    if (!d) return MMSYSERR_INVALHANDLE;
    AcquireSRWLockExclusive(&d->lock);
    d->paused = 0;
    ReleaseSRWLockExclusive(&d->lock);
    SetEvent(d->wake);
    return MMSYSERR_NOERROR;
}

EXPORT UINT waveInStop(HANDLE h)
{
    wave_dev *d = dev_of(h, 1);
    if (!d) return MMSYSERR_INVALHANDLE;
    AcquireSRWLockExclusive(&d->lock);
    d->paused = 1;
    ReleaseSRWLockExclusive(&d->lock);
    SetEvent(d->wake);
    return MMSYSERR_NOERROR;
}

EXPORT UINT waveInReset(HANDLE h)
{
    wave_dev *d = dev_of(h, 1);
    if (!d) return MMSYSERR_INVALHANDLE;
    run_cmd(d, CMD_RESET);
    return MMSYSERR_NOERROR;
}

EXPORT UINT waveInGetID(HANDLE h, UINT *id)
{
    if (!dev_of(h, 1)) return MMSYSERR_INVALHANDLE;
    if (!id) return MMSYSERR_INVALPARAM;
    *id = 0;
    return MMSYSERR_NOERROR;
}

EXPORT UINT waveInMessage(HANDLE h, UINT msg, DWORD_PTR p1, DWORD_PTR p2)
{
    (void)h; (void)msg; (void)p1; (void)p2;
    return MMSYSERR_NOTSUPPORTED;
}

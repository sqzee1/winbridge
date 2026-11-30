/* msacm32.c - the Audio Compression Manager, PCM only (phase 8f).
 *
 * There are no codec drivers: a stream converts between PCM and float
 * layouts (8/16/24/32-bit integer, 32-bit float) and between mono and
 * stereo, at one sample rate. Anything else, compressed formats and rate
 * changes included, is ACMERR_NOTPOSSIBLE, which is what Windows answers
 * when no installed codec takes the pair; callers then decode on their own.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"

#define MMSYSERR_NOERROR      0
#define MMSYSERR_INVALHANDLE  5
#define MMSYSERR_NOMEM        7
#define MMSYSERR_INVALFLAG    10
#define MMSYSERR_INVALPARAM   11
#define ACMERR_NOTPOSSIBLE    512
#define ACMERR_BUSY           513
#define ACMERR_UNPREPARED     514

#define ACM_STREAMOPENF_QUERY       0x00000001
#define ACM_STREAMSIZEF_SOURCE      0x00000000
#define ACM_STREAMSIZEF_DESTINATION 0x00000001
#define ACM_STREAMCONVERTF_BLOCKALIGN 0x00000004
#define ACMSTREAMHEADER_STATUSF_DONE     0x00010000
#define ACMSTREAMHEADER_STATUSF_PREPARED 0x00020000
#define ACMSTREAMHEADER_STATUSF_INQUEUE  0x00100000

#define ACM_FORMATSUGGESTF_WFORMATTAG     0x00010000
#define ACM_FORMATSUGGESTF_NCHANNELS      0x00020000
#define ACM_FORMATSUGGESTF_NSAMPLESPERSEC 0x00040000
#define ACM_FORMATSUGGESTF_WBITSPERSAMPLE 0x00080000

typedef struct {
    WORD  wFormatTag, nChannels;
    DWORD nSamplesPerSec, nAvgBytesPerSec;
    WORD  nBlockAlign, wBitsPerSample, cbSize;
} __attribute__((packed)) WAVEFORMATEX;

typedef struct {
    DWORD cbStruct, fdwStatus;
    DWORD_PTR dwUser;
    BYTE *pbSrc;
    DWORD cbSrcLength, cbSrcLengthUsed;
    DWORD_PTR dwSrcUser;
    BYTE *pbDst;
    DWORD cbDstLength, cbDstLengthUsed;
    DWORD_PTR dwDstUser;
    DWORD dwReservedDriver[15];
} __attribute__((packed)) ACMSTREAMHEADER;              /* msacm.h is pack(1): 124 bytes */

static const GUID sub_pcm   = { 0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };
static const GUID sub_float = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };

/* 0 = not PCM; else bytes per sample, negated for float */
static int sample_kind(const WAVEFORMATEX *f)
{
    if (!f || !f->nChannels || f->nChannels > 2 || !f->nSamplesPerSec) return 0;
    int is_float;
    if (f->wFormatTag == 1) is_float = 0;
    else if (f->wFormatTag == 3) is_float = 1;
    else if (f->wFormatTag == 0xFFFE && f->cbSize >= 22) {
        GUID g;
        memcpy(&g, (const BYTE *)f + 24, sizeof g);
        if (guid_eq(&g, &sub_pcm)) is_float = 0;
        else if (guid_eq(&g, &sub_float)) is_float = 1;
        else return 0;
    } else return 0;
    if (f->nBlockAlign != f->nChannels * (f->wBitsPerSample / 8)) return 0;
    if (is_float) return f->wBitsPerSample == 32 ? -4 : 0;
    int b = f->wBitsPerSample / 8;
    return f->wBitsPerSample % 8 == 0 && b >= 1 && b <= 4 ? b : 0;
}

typedef struct {
    DWORD magic;
    WAVEFORMATEX src, dst;
    int skind, dkind;
} acm_stream;
#define MAGIC 0x41434D53

static acm_stream *stream_of(HANDLE h)
{
    acm_stream *s = h;
    return s && s->magic == MAGIC ? s : NULL;
}

/* one sample to float -1..1 and back */
static float load(const BYTE *p, int kind)
{
    switch (kind) {
    case 1: return ((int)p[0] - 128) / 128.0f;
    case 2: return (int16_t)(p[0] | p[1] << 8) / 32768.0f;
    case 3: return (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) / 2147483648.0f;
    case 4: return (int32_t)((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24) / 2147483648.0f;
    case -4: { float f; memcpy(&f, p, 4); return f; }
    }
    return 0.0f;
}

/* v * range rounded down and clipped, like Windows' integer shifts */
static int64_t scale(float v, double range)
{
    double d = (double)v * range;
    int64_t x = (int64_t)d;
    if ((double)x > d) x--;
    if (x > (int64_t)range - 1) x = (int64_t)range - 1;
    if (x < -(int64_t)range) x = -(int64_t)range;
    return x;
}

static void store(BYTE *p, int kind, float v)
{
    if (kind == -4) { memcpy(p, &v, 4); return; }
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    switch (kind) {
    case 1: { int64_t x = scale(v, 128.0) + 128; p[0] = (BYTE)x; break; }
    case 2: { int64_t x = scale(v, 32768.0); p[0] = (BYTE)x; p[1] = (BYTE)(x >> 8); break; }
    case 3: { int64_t x = scale(v, 8388608.0); p[0] = (BYTE)x; p[1] = (BYTE)(x >> 8); p[2] = (BYTE)(x >> 16); break; }
    case 4: {
        int64_t x = scale(v, 2147483648.0);
        p[0] = (BYTE)x; p[1] = (BYTE)(x >> 8); p[2] = (BYTE)(x >> 16); p[3] = (BYTE)(x >> 24);
        break;
    }
    }
}

EXPORT UINT acmStreamOpen(HANDLE *out, HANDLE driver, WAVEFORMATEX *src, WAVEFORMATEX *dst, void *filter,
                          DWORD_PTR cb, DWORD_PTR inst, DWORD flags)
{
    (void)driver; (void)cb; (void)inst;
    if (!src || !dst) return MMSYSERR_INVALPARAM;
    if (out) *out = NULL;
    if (filter) return ACMERR_NOTPOSSIBLE;
    int sk = sample_kind(src), dk = sample_kind(dst);
    if (!sk || !dk || src->nSamplesPerSec != dst->nSamplesPerSec) return ACMERR_NOTPOSSIBLE;
    if (flags & ACM_STREAMOPENF_QUERY) return MMSYSERR_NOERROR;
    if (!out) return MMSYSERR_INVALPARAM;
    acm_stream *s = heap_zalloc(sizeof *s);
    if (!s) return MMSYSERR_NOMEM;
    s->magic = MAGIC;
    memcpy(&s->src, src, sizeof s->src);
    memcpy(&s->dst, dst, sizeof s->dst);
    s->skind = sk;
    s->dkind = dk;
    *out = s;
    return MMSYSERR_NOERROR;
}

EXPORT UINT acmStreamClose(HANDLE h, DWORD flags)
{
    (void)flags;
    acm_stream *s = stream_of(h);
    if (!s) return MMSYSERR_INVALHANDLE;
    s->magic = 0;
    heap_free(s);
    return MMSYSERR_NOERROR;
}

EXPORT UINT acmStreamSize(HANDLE h, DWORD in, DWORD *out, DWORD flags)
{
    acm_stream *s = stream_of(h);
    if (!s) return MMSYSERR_INVALHANDLE;
    if (!out) return MMSYSERR_INVALPARAM;
    const WAVEFORMATEX *from = flags & ACM_STREAMSIZEF_DESTINATION ? &s->dst : &s->src;
    const WAVEFORMATEX *to = flags & ACM_STREAMSIZEF_DESTINATION ? &s->src : &s->dst;
    DWORD frames = in / from->nBlockAlign;
    *out = frames * to->nBlockAlign;
    return frames || !in ? MMSYSERR_NOERROR : ACMERR_NOTPOSSIBLE;
}

EXPORT UINT acmStreamPrepareHeader(HANDLE h, ACMSTREAMHEADER *hdr, DWORD flags)
{
    (void)flags;
    if (!stream_of(h)) return MMSYSERR_INVALHANDLE;
    if (!hdr || hdr->cbStruct < sizeof *hdr) return MMSYSERR_INVALPARAM;
    hdr->fdwStatus |= ACMSTREAMHEADER_STATUSF_PREPARED;
    return MMSYSERR_NOERROR;
}

EXPORT UINT acmStreamUnprepareHeader(HANDLE h, ACMSTREAMHEADER *hdr, DWORD flags)
{
    (void)flags;
    if (!stream_of(h)) return MMSYSERR_INVALHANDLE;
    if (!hdr || hdr->cbStruct < sizeof *hdr) return MMSYSERR_INVALPARAM;
    if (!(hdr->fdwStatus & ACMSTREAMHEADER_STATUSF_PREPARED)) return ACMERR_UNPREPARED;
    hdr->fdwStatus &= ~ACMSTREAMHEADER_STATUSF_PREPARED;
    return MMSYSERR_NOERROR;
}

EXPORT UINT acmStreamConvert(HANDLE h, ACMSTREAMHEADER *hdr, DWORD flags)
{
    (void)flags;
    acm_stream *s = stream_of(h);
    if (!s) return MMSYSERR_INVALHANDLE;
    if (!hdr || hdr->cbStruct < sizeof *hdr) return MMSYSERR_INVALPARAM;
    if (!(hdr->fdwStatus & ACMSTREAMHEADER_STATUSF_PREPARED)) return ACMERR_UNPREPARED;
    DWORD frames = hdr->cbSrcLength / s->src.nBlockAlign;
    DWORD room = hdr->cbDstLength / s->dst.nBlockAlign;
    if (frames > room) frames = room;
    int sb = s->skind < 0 ? -s->skind : s->skind, db = s->dkind < 0 ? -s->dkind : s->dkind;
    WORD sc = s->src.nChannels, dc = s->dst.nChannels;
    for (DWORD f = 0; f < frames; f++) {
        const BYTE *in = hdr->pbSrc + (SIZE_T)f * s->src.nBlockAlign;
        BYTE *o = hdr->pbDst + (SIZE_T)f * s->dst.nBlockAlign;
        float l = load(in, s->skind), r = sc == 2 ? load(in + sb, s->skind) : l;
        if (dc == 1) store(o, s->dkind, sc == 2 ? l + r : l);      /* Windows sums, then clips */
        else { store(o, s->dkind, l); store(o + db, s->dkind, r); }
    }
    hdr->cbSrcLengthUsed = frames * s->src.nBlockAlign;
    hdr->cbDstLengthUsed = frames * s->dst.nBlockAlign;
    hdr->fdwStatus |= ACMSTREAMHEADER_STATUSF_DONE;
    return MMSYSERR_NOERROR;
}

EXPORT UINT acmStreamReset(HANDLE h, DWORD flags) { (void)flags; return stream_of(h) ? MMSYSERR_NOERROR : MMSYSERR_INVALHANDLE; }

EXPORT UINT acmFormatSuggest(HANDLE driver, WAVEFORMATEX *src, WAVEFORMATEX *dst, DWORD size, DWORD flags)
{
    (void)driver;
    if (!src || !dst || size < 16) return MMSYSERR_INVALPARAM;
    if (flags & ~(ACM_FORMATSUGGESTF_WFORMATTAG | ACM_FORMATSUGGESTF_NCHANNELS | ACM_FORMATSUGGESTF_NSAMPLESPERSEC |
                  ACM_FORMATSUGGESTF_WBITSPERSAMPLE)) return MMSYSERR_INVALFLAG;
    if (!sample_kind(src)) return ACMERR_NOTPOSSIBLE;
    WAVEFORMATEX w;
    w.wFormatTag = flags & ACM_FORMATSUGGESTF_WFORMATTAG ? dst->wFormatTag : 1;
    w.nChannels = flags & ACM_FORMATSUGGESTF_NCHANNELS ? dst->nChannels : src->nChannels;
    w.nSamplesPerSec = flags & ACM_FORMATSUGGESTF_NSAMPLESPERSEC ? dst->nSamplesPerSec : src->nSamplesPerSec;
    w.wBitsPerSample = flags & ACM_FORMATSUGGESTF_WBITSPERSAMPLE ? dst->wBitsPerSample
                     : (src->wFormatTag == 1 ? src->wBitsPerSample : 16);
    if (w.wFormatTag != 1 || w.nSamplesPerSec != src->nSamplesPerSec) return ACMERR_NOTPOSSIBLE;
    w.nBlockAlign = (WORD)(w.nChannels * (w.wBitsPerSample / 8));
    w.nAvgBytesPerSec = w.nSamplesPerSec * w.nBlockAlign;
    w.cbSize = 0;
    if (!sample_kind(&w)) return ACMERR_NOTPOSSIBLE;
    memcpy(dst, &w, size < sizeof w ? size : sizeof w);
    return MMSYSERR_NOERROR;
}

EXPORT UINT acmMetrics(HANDLE obj, UINT metric, void *out)
{
    (void)obj;
    if (!out) return MMSYSERR_INVALPARAM;
    switch (metric) {
    case 1: case 2: case 3: case 4: case 5: case 6:          /* driver and codec counts */
        *(DWORD *)out = 0;
        return MMSYSERR_NOERROR;
    case 50:                                                  /* ACM_METRIC_MAX_SIZE_FORMAT */
        *(DWORD *)out = sizeof(WAVEFORMATEX);
        return MMSYSERR_NOERROR;
    }
    return ACMERR_NOTPOSSIBLE;
}

EXPORT UINT acmDriverEnum(void *cb, DWORD_PTR inst, DWORD flags) { (void)cb; (void)inst; (void)flags; return MMSYSERR_NOERROR; }
EXPORT DWORD acmGetVersion(void) { return 0x04000000; }

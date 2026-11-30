/* mmdevapi.c - the Core Audio API (WASAPI) over the host's sound server
 * (phase 8f).
 *
 * One render endpoint and, when the host has a microphone, one capture
 * endpoint, both always the default. IMMDeviceEnumerator, IMMDevice,
 * IMMEndpoint, IPropertyStore (names, form factor, the engine format),
 * IAudioEndpointVolume and the session manager hold their state in this
 * process. IAudioClient(2/3) is shared mode only: the program writes into a
 * ring buffer of the size it asked for, and a worker thread per stream
 * moves one 10 ms period at a time to a host stream (wb/audioinfo.h),
 * whose small buffer blocks the worker and paces the stream; capture runs
 * the other way. Event-driven streams get their event once per period.
 *
 * The mix format is 32-bit float at the host's rate and channel count (in
 * practice 48 kHz stereo), what Windows' engine reports too. A stream may
 * use any PCM or float format the host server takes when the program asks
 * for AUTOCONVERTPCM; without it only the mix format is accepted, as in
 * Windows.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"
#include "wb/audioinfo.h"

typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef int64_t  REFERENCE_TIME;
#ifndef FAILED
#define FAILED(hr) ((HRESULT)(hr) < 0)
#endif

IMPORT HANDLE CreateThread(void *, SIZE_T, DWORD (__stdcall *)(void *), void *, DWORD, DWORD *);
IMPORT HANDLE CreateEventW(void *, BOOL, BOOL, LPCWSTR);
IMPORT BOOL   SetEvent(HANDLE);
IMPORT DWORD  WaitForSingleObject(HANDLE, DWORD);
IMPORT BOOL   CloseHandle(HANDLE);
IMPORT void   AcquireSRWLockExclusive(void *);
IMPORT void   ReleaseSRWLockExclusive(void *);
IMPORT BOOL   QueryPerformanceCounter(LARGE_INTEGER *);
IMPORT BOOL   QueryPerformanceFrequency(LARGE_INTEGER *);
IMPORT DWORD  GetCurrentProcessId(void);
IMPORT LPVOID CoTaskMemAlloc(SIZE_T);
IMPORT void   CoTaskMemFree(LPVOID);
IMPORT int    StringFromGUID2(REFGUID, LPWSTR, int);

#define InterlockedIncrement(p) __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedDecrement(p) __atomic_sub_fetch((p), 1, __ATOMIC_SEQ_CST)

#ifndef INFINITE
#define INFINITE 0xFFFFFFFF
#endif

#define E_NOTFOUND                        ((HRESULT)0x80070490)
#define CLASS_E_NOAGGREGATION             ((HRESULT)0x80040110)
#define CLASS_E_CLASSNOTAVAILABLE         ((HRESULT)0x80040111)
#define STG_E_ACCESSDENIED                ((HRESULT)0x80030005)
#define AUDCLNT_E_NOT_INITIALIZED         ((HRESULT)0x88890001)
#define AUDCLNT_E_ALREADY_INITIALIZED     ((HRESULT)0x88890002)
#define AUDCLNT_E_WRONG_ENDPOINT_TYPE     ((HRESULT)0x88890003)
#define AUDCLNT_E_NOT_STOPPED             ((HRESULT)0x88890005)
#define AUDCLNT_E_BUFFER_TOO_LARGE        ((HRESULT)0x88890006)
#define AUDCLNT_E_OUT_OF_ORDER            ((HRESULT)0x88890007)
#define AUDCLNT_E_UNSUPPORTED_FORMAT      ((HRESULT)0x88890008)
#define AUDCLNT_E_INVALID_SIZE            ((HRESULT)0x88890009)
#define AUDCLNT_E_BUFFER_OPERATION_PENDING ((HRESULT)0x8889000B)
#define AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED ((HRESULT)0x8889000E)
#define AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED ((HRESULT)0x88890011)
#define AUDCLNT_E_EVENTHANDLE_NOT_SET     ((HRESULT)0x88890014)
#define AUDCLNT_S_BUFFER_EMPTY            ((HRESULT)0x08890001)

#define AUDCLNT_SHAREMODE_SHARED          0
#define AUDCLNT_STREAMFLAGS_LOOPBACK      0x00020000
#define AUDCLNT_STREAMFLAGS_EVENTCALLBACK 0x00040000
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#define AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY 0x1
#define AUDCLNT_BUFFERFLAGS_SILENT        0x2

#define DEVICE_STATE_ACTIVE 1
enum { eRender = 0, eCapture = 1, eAll = 2 };

#define VT_EMPTY  0
#define VT_UI4    19
#define VT_LPWSTR 31
#define VT_BLOB   65
#define VT_CLSID  72

#define PERIOD_HNS  100000                      /* 10 ms: Windows' default engine period */
#define MIN_PERIOD_HNS 30000

/* ---------------- GUIDs ---------------- */

#define G(a, b, c, d0, d1, d2, d3, d4, d5, d6, d7) { a, b, c, { d0, d1, d2, d3, d4, d5, d6, d7 } }
static const IID IID_IUnknown_            = OLE_IID(0x00000000);
static const IID IID_IClassFactory        = OLE_IID(0x00000001);
static const CLSID CLSID_MMDeviceEnumerator = G(0xBCDE0395, 0xE52F, 0x467C, 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E);
static const IID IID_IMMDeviceEnumerator  = G(0xA95664D2, 0x9614, 0x4F35, 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6);
static const IID IID_IMMDevice            = G(0xD666063F, 0x1587, 0x4E43, 0x81, 0xF1, 0xB9, 0x48, 0xE8, 0x07, 0x36, 0x3F);
static const IID IID_IMMDeviceCollection  = G(0x0BD7A1BE, 0x7A1A, 0x44DB, 0x83, 0x97, 0xCC, 0x53, 0x92, 0x38, 0x7B, 0x5E);
static const IID IID_IMMEndpoint          = G(0x1BE09788, 0x6894, 0x4089, 0x85, 0x86, 0x9A, 0x2A, 0x6C, 0x26, 0x5A, 0xC5);
static const IID IID_IPropertyStore       = G(0x886D8EEB, 0x8CF2, 0x4446, 0x8D, 0x02, 0xCD, 0xBA, 0x1D, 0xBD, 0xCF, 0x99);
static const IID IID_IAudioClient         = G(0x1CB9AD4C, 0xDBFA, 0x4C32, 0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2);
static const IID IID_IAudioClient2        = G(0x726778CD, 0xF60A, 0x4EDA, 0x82, 0xDE, 0xE4, 0x76, 0x10, 0xCD, 0x78, 0xAA);
static const IID IID_IAudioClient3        = G(0x7ED4EE07, 0x8E67, 0x4CD4, 0x8C, 0x1A, 0x2B, 0x7A, 0x59, 0x87, 0xAD, 0x42);
static const IID IID_IAudioRenderClient   = G(0xF294ACFC, 0x3146, 0x4483, 0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2);
static const IID IID_IAudioCaptureClient  = G(0xC8ADBD64, 0xE71E, 0x48A0, 0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17);
static const IID IID_IAudioClock          = G(0xCD63314F, 0x3FBA, 0x4A1B, 0x81, 0x2C, 0xEF, 0x96, 0x35, 0x87, 0x28, 0xE7);
static const IID IID_IAudioClock2         = G(0x6F49FF73, 0x6727, 0x49AC, 0xA0, 0x08, 0xD9, 0x8C, 0xF5, 0xE7, 0x00, 0x48);
static const IID IID_ISimpleAudioVolume   = G(0x87CE5498, 0x68D6, 0x44E5, 0x92, 0x15, 0x6D, 0xA4, 0x7E, 0xF8, 0x83, 0xD8);
static const IID IID_IAudioStreamVolume   = G(0x93014887, 0x242D, 0x4068, 0x8A, 0x15, 0xCF, 0x5E, 0x93, 0xB9, 0x0F, 0xE3);
static const IID IID_IAudioSessionControl = G(0xF4B1A599, 0x7266, 0x4319, 0xA8, 0xCA, 0xE7, 0x0A, 0xCB, 0x11, 0xE8, 0xCD);
static const IID IID_IAudioSessionControl2 = G(0xBFB7FF88, 0x7239, 0x4FC9, 0x8F, 0xA2, 0x07, 0xC9, 0x50, 0xBE, 0x9C, 0x6D);
static const IID IID_IAudioSessionManager = G(0xBFA971F1, 0x4D5E, 0x40BB, 0x93, 0x5E, 0x96, 0x70, 0x39, 0xBF, 0xBE, 0xE4);
static const IID IID_IAudioSessionManager2 = G(0x77AA99A0, 0x1BD6, 0x484F, 0x8B, 0xC7, 0x2C, 0x65, 0x4C, 0x9A, 0x9B, 0x6F);
static const IID IID_IAudioEndpointVolume = G(0x5CDF2C82, 0x841E, 0x4546, 0x97, 0x22, 0x0C, 0xF7, 0x40, 0x78, 0x22, 0x9A);

static const GUID sub_pcm   = G(0x00000001, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71);
static const GUID sub_float = G(0x00000003, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71);

/* endpoint ids: "{0.0.<flow>.00000000}.{guid}" like Windows' */
static const GUID endpoint_guid[2] = {
    G(0x5D8C3A2E, 0x0B3A, 0x4C6F, 0x9E, 0x51, 0x57, 0x42, 0x52, 0x49, 0x44, 0x01),
    G(0x5D8C3A2E, 0x0B3A, 0x4C6F, 0x9E, 0x51, 0x57, 0x42, 0x52, 0x49, 0x44, 0x02),
};

typedef struct { GUID fmtid; DWORD pid; } PROPERTYKEY;
static const GUID fmt_device    = G(0xA45C254E, 0xDF1C, 0x4EFD, 0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0);
static const GUID fmt_iface     = G(0x026E516E, 0xB814, 0x414B, 0x83, 0xCD, 0x85, 0x6D, 0x6F, 0xEF, 0x48, 0x22);
static const GUID fmt_endpoint  = G(0x1DA5D803, 0xD492, 0x4EDD, 0x8C, 0x23, 0xE0, 0xC0, 0xFF, 0xEE, 0x7F, 0x0E);
static const GUID fmt_engine    = G(0xF19F064D, 0x082C, 0x4E27, 0xBC, 0x73, 0x68, 0x82, 0xA1, 0xBB, 0x8E, 0x4C);

typedef struct {
    WORD vt, r1, r2, r3;
    union {
        DWORD ulVal;
        WCHAR *pwszVal;
        GUID *puuid;
        struct { DWORD cbSize; BYTE *pBlobData; } blob;
        uint64_t pad[2];
    };
} PROPVARIANT;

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

#define container(p, type, field) ((type *)((char *)(p) - __builtin_offsetof(type, field)))
typedef const void *const *vtbl_t;

/* ---------------- host ---------------- */

static wb_audio_probe probe;
static LONG probed;

static const wb_audio_probe *audio_probe(void)
{
    if (!__atomic_load_n(&probed, __ATOMIC_ACQUIRE)) {
        wb_audio_probe p;
        memset(&p, 0, sizeof p);
        if (NtWbUnixCall(WB_UNIX_AUDIO, WB_AUDIO_PROBE, &p) != 0) { p.out_rate = 48000; p.out_channels = 2; }
        if (!p.out_rate) p.out_rate = 48000;
        if (!p.out_channels) p.out_channels = 2;
        probe = p;
        __atomic_store_n(&probed, 1, __ATOMIC_RELEASE);
    }
    return &probe;
}

static int has_flow(int flow) { return flow == eRender || audio_probe()->in_channels != 0; }

static DWORD channel_mask(WORD ch)
{
    static const DWORD m[] = { 0, 0x4, 0x3, 0x7, 0x33, 0x37, 0x3F, 0x13F, 0x63F };
    return ch < sizeof m / sizeof *m ? m[ch] : 0;
}

static void mix_format(int flow, WAVEFORMATEXTENSIBLE *x)
{
    const wb_audio_probe *p = audio_probe();
    memset(x, 0, sizeof *x);
    WORD ch = (WORD)(flow == eCapture ? p->in_channels : p->out_channels);
    if (!ch) ch = 2;
    x->Format.wFormatTag = 0xFFFE;
    x->Format.nChannels = ch;
    x->Format.nSamplesPerSec = flow == eCapture && p->in_rate ? p->in_rate : p->out_rate;
    x->Format.wBitsPerSample = 32;
    x->Format.nBlockAlign = (WORD)(ch * 4);
    x->Format.nAvgBytesPerSec = x->Format.nSamplesPerSec * x->Format.nBlockAlign;
    x->Format.cbSize = 22;
    x->wValidBitsPerSample = 32;
    x->dwChannelMask = channel_mask(ch);
    x->SubFormat = sub_float;
}

static GUID sub_of(const WAVEFORMATEX *f)
{
    GUID g;
    memcpy(&g, &((const WAVEFORMATEXTENSIBLE *)f)->SubFormat, sizeof g);
    return g;
}

/* WB_AFMT_* or -1 */
static int host_format(const WAVEFORMATEX *f)
{
    if (!f || !f->nChannels || f->nChannels > 8 || f->nSamplesPerSec < 1000 || f->nSamplesPerSec > 384000) return -1;
    int is_float;
    if (f->wFormatTag == 1) is_float = 0;
    else if (f->wFormatTag == 3) is_float = 1;
    else if (f->wFormatTag == 0xFFFE && f->cbSize >= 22) {
        GUID s = sub_of(f);
        if (guid_eq(&s, &sub_pcm)) is_float = 0;
        else if (guid_eq(&s, &sub_float)) is_float = 1;
        else return -1;
    } else return -1;
    if (f->nBlockAlign != f->nChannels * (f->wBitsPerSample / 8) ||
        f->nAvgBytesPerSec != f->nSamplesPerSec * f->nBlockAlign) return -1;
    if (is_float) return f->wBitsPerSample == 32 ? WB_AFMT_F32 : -1;
    switch (f->wBitsPerSample) {
    case 8: return WB_AFMT_U8;
    case 16: return WB_AFMT_S16;
    case 24: return WB_AFMT_S24;
    case 32: return WB_AFMT_S32;
    }
    return -1;
}

static int is_mix_format(int flow, const WAVEFORMATEX *f)
{
    WAVEFORMATEXTENSIBLE m;
    mix_format(flow, &m);
    if (host_format(f) != WB_AFMT_F32) return 0;
    return f->nChannels == m.Format.nChannels && f->nSamplesPerSec == m.Format.nSamplesPerSec;
}

static WAVEFORMATEX *copy_format(const WAVEFORMATEX *f)
{
    SIZE_T n = sizeof(WAVEFORMATEX) + (f->wFormatTag == 1 ? 0 : f->cbSize);
    WAVEFORMATEX *c = CoTaskMemAlloc(n);
    if (c) { memcpy(c, f, n); if (f->wFormatTag == 1) c->cbSize = 0; }
    return c;
}

static UINT64 qpc_hns(void)
{
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (UINT64)((c.QuadPart / f.QuadPart) * 10000000 + (c.QuadPart % f.QuadPart) * 10000000 / f.QuadPart);
}

static WCHAR *co_wcsdup(const WCHAR *s)
{
    SIZE_T n = 0;
    while (s[n]) n++;
    WCHAR *d = CoTaskMemAlloc((n + 1) * sizeof(WCHAR));
    if (d) memcpy(d, s, (n + 1) * sizeof(WCHAR));
    return d;
}

static void ascii_to_w(WCHAR *d, const char *s, int cap)
{
    int i = 0;
    for (; s[i] && i + 1 < cap; i++) d[i] = (WCHAR)(BYTE)s[i];
    d[i] = 0;
}

static void wcat(WCHAR *d, const WCHAR *s) { while (*d) d++; while ((*d++ = *s++)) {} }

/* the process's one audio session: its volume scales every stream */
static float session_level = 1.0f;
static BOOL  session_mute;

/* ---------------- endpoint volume (per device, process-local) ---------------- */

typedef struct {
    vtbl_t vt;
    float  level;               /* scalar 0..1 */
    BOOL   mute;
} endpoint_volume;

/* ---------------- audio client ---------------- */

enum { CMD_NONE, CMD_QUIT };

typedef struct client {
    vtbl_t vt_client, vt_render, vt_capture, vt_clock, vt_clock2, vt_svol, vt_stvol, vt_session;
    LONG   refs;
    int    flow;
    void  *lock;
    int    initialized, started, cmd;
    DWORD  flags;
    WAVEFORMATEX *fmt;
    int    afmt;
    UINT32 frame, rate;
    UINT32 period;              /* frames */
    UINT32 size;                /* ring, frames */
    BYTE  *ring, *scratch, *tmp;
    UINT32 rd, queued;          /* ring read index and frames in it */
    UINT32 pending;             /* GetBuffer frames not yet released */
    UINT32 gen;                 /* bumped by Reset */
    int    pending_scratch;
    int    discont;
    UINT64 total;               /* render: frames handed to the host; capture: frames captured */
    UINT64 read_total;          /* capture: frames released by the program */
    uint64_t stream;
    HANDLE event, wake, thread;
    float  master, chan[8];
    BOOL   mute;
    endpoint_volume *epvol;
} client;

static void client_lock(client *c) { AcquireSRWLockExclusive(&c->lock); }
static void client_unlock(client *c) { ReleaseSRWLockExclusive(&c->lock); }

static int open_host(client *c)
{
    wb_audio_stream s;
    memset(&s, 0, sizeof s);
    s.capture = c->flow == eCapture;
    s.rate = c->rate;
    s.channels = c->fmt->nChannels;
    s.format = (uint32_t)c->afmt;
    s.buffer_frames = c->period * 2;
    if (NtWbUnixCall(WB_UNIX_AUDIO, WB_AUDIO_OPEN, &s) != 0) return 0;
    c->stream = s.handle;
    return 1;
}

static void host_simple(client *c, ULONG func)
{
    if (!c->stream) return;
    wb_audio_io io;
    memset(&io, 0, sizeof io);
    io.handle = c->stream;
    NtWbUnixCall(WB_UNIX_AUDIO, func, &io);
    if (func == WB_AUDIO_CLOSE) c->stream = 0;
}

static UINT64 host_delay_frames(client *c)
{
    if (!c->stream) return 0;
    wb_audio_io io;
    memset(&io, 0, sizeof io);
    io.handle = c->stream;
    if (NtWbUnixCall(WB_UNIX_AUDIO, WB_AUDIO_DELAY, &io) != 0) return 0;
    return io.usec * c->rate / 1000000;
}

static void silence(client *c, BYTE *p, UINT32 frames)
{
    memset(p, c->afmt == WB_AFMT_U8 ? 0x80 : 0, (SIZE_T)frames * c->frame);
}

/* session volume, stream volume and endpoint volume, applied in place */
static void apply_volume(client *c, BYTE *p, UINT32 frames)
{
    float g = c->mute || session_mute ? 0.0f : c->master * session_level;
    if (c->epvol) g *= c->epvol->mute ? 0.0f : c->epvol->level;
    WORD ch = c->fmt->nChannels;
    int unity = g == 1.0f;
    for (WORD i = 0; i < ch && i < 8; i++) if (c->chan[i] != 1.0f) unity = 0;
    if (unity) return;
    if (c->afmt == WB_AFMT_F32) {
        float *s = (float *)p;
        for (UINT32 f = 0; f < frames; f++)
            for (WORD i = 0; i < ch; i++, s++) *s *= g * (i < 8 ? c->chan[i] : 1.0f);
    } else if (c->afmt == WB_AFMT_S16) {
        int16_t *s = (int16_t *)p;
        for (UINT32 f = 0; f < frames; f++)
            for (WORD i = 0; i < ch; i++, s++) *s = (int16_t)(*s * g * (i < 8 ? c->chan[i] : 1.0f));
    } else if (g == 0.0f) {
        silence(c, p, frames);
    }
}

static DWORD __stdcall render_worker(void *arg)
{
    client *c = arg;
    DWORD period_ms = c->period * 1000 / c->rate;
    if (!period_ms) period_ms = 1;
    for (;;) {
        client_lock(c);
        int cmd = c->cmd, started = c->started;
        UINT32 gen = c->gen;
        UINT32 n = c->queued < c->period ? c->queued : c->period;
        if (started && n) {                           /* copy out; the frames stay queued until the host has them */
            UINT32 first = c->size - c->rd < n ? c->size - c->rd : n;
            memcpy(c->tmp, c->ring + (SIZE_T)c->rd * c->frame, (SIZE_T)first * c->frame);
            if (n > first) memcpy(c->tmp + (SIZE_T)first * c->frame, c->ring, (SIZE_T)(n - first) * c->frame);
        }
        client_unlock(c);
        if (cmd == CMD_QUIT) return 0;
        if (!started) { WaitForSingleObject(c->wake, INFINITE); continue; }
        if (n) {
            apply_volume(c, c->tmp, n);
            wb_audio_io io;
            memset(&io, 0, sizeof io);
            io.handle = c->stream;
            io.data = c->tmp;
            io.bytes = n * c->frame;
            NtWbUnixCall(WB_UNIX_AUDIO, WB_AUDIO_WRITE, &io);
            client_lock(c);
            if (c->gen == gen) {                      /* a Reset in between already emptied the ring */
                c->rd = (c->rd + n) % c->size;
                c->queued -= n;
                c->total += n;
            }
            client_unlock(c);
        } else {
            WaitForSingleObject(c->wake, period_ms);  /* underrun: the engine plays silence for a period */
        }
        if (c->event) SetEvent(c->event);
    }
}

static DWORD __stdcall capture_worker(void *arg)
{
    client *c = arg;
    for (;;) {
        client_lock(c);
        int cmd = c->cmd, started = c->started;
        client_unlock(c);
        if (cmd == CMD_QUIT) return 0;
        if (!started) {
            host_simple(c, WB_AUDIO_CLOSE);           /* the microphone is open only while started */
            WaitForSingleObject(c->wake, INFINITE);
            continue;
        }
        if (!c->stream && !open_host(c)) { WaitForSingleObject(c->wake, c->period * 1000 / c->rate); continue; }
        wb_audio_io io;
        memset(&io, 0, sizeof io);
        io.handle = c->stream;
        io.data = c->tmp;
        io.bytes = c->period * c->frame;
        if (NtWbUnixCall(WB_UNIX_AUDIO, WB_AUDIO_READ, &io) != 0) silence(c, c->tmp, c->period);
        apply_volume(c, c->tmp, c->period);
        client_lock(c);
        if (c->started) {
            UINT32 n = c->period;
            if (c->queued + n > c->size) {            /* overrun: the oldest frames go */
                UINT32 drop = c->queued + n - c->size;
                if (drop > c->queued) drop = c->queued;
                c->rd = (c->rd + drop) % c->size;
                c->queued -= drop;
                c->read_total += drop;
                c->discont = 1;
            }
            UINT32 wr = (c->rd + c->queued) % c->size;
            UINT32 first = c->size - wr < n ? c->size - wr : n;
            memcpy(c->ring + (SIZE_T)wr * c->frame, c->tmp, (SIZE_T)first * c->frame);
            if (n > first) memcpy(c->ring, c->tmp + (SIZE_T)first * c->frame, (SIZE_T)(n - first) * c->frame);
            c->queued += n;
            c->total += n;
        }
        client_unlock(c);
        if (c->event) SetEvent(c->event);
    }
}

static void client_free(client *c)
{
    if (c->thread) {
        client_lock(c);
        c->cmd = CMD_QUIT;
        client_unlock(c);
        SetEvent(c->wake);
        WaitForSingleObject(c->thread, INFINITE);
        CloseHandle(c->thread);
    }
    host_simple(c, WB_AUDIO_CLOSE);
    if (c->wake) CloseHandle(c->wake);
    CoTaskMemFree(c->fmt);
    heap_free(c->ring);
    heap_free(c->scratch);
    heap_free(c->tmp);
    heap_free(c);
}

/* one QueryInterface for every face of the client */
static HRESULT client_qi(client *c, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    void *p = NULL;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IAudioClient) || guid_eq(iid, &IID_IAudioClient2) ||
        guid_eq(iid, &IID_IAudioClient3)) p = &c->vt_client;
    else if (c->initialized && guid_eq(iid, &IID_IAudioRenderClient) && c->flow == eRender) p = &c->vt_render;
    else if (c->initialized && guid_eq(iid, &IID_IAudioCaptureClient) && c->flow == eCapture) p = &c->vt_capture;
    else if (c->initialized && guid_eq(iid, &IID_IAudioClock)) p = &c->vt_clock;
    else if (c->initialized && guid_eq(iid, &IID_IAudioClock2)) p = &c->vt_clock2;
    else if (c->initialized && guid_eq(iid, &IID_ISimpleAudioVolume)) p = &c->vt_svol;
    else if (c->initialized && guid_eq(iid, &IID_IAudioStreamVolume)) p = &c->vt_stvol;
    else if (c->initialized && (guid_eq(iid, &IID_IAudioSessionControl) || guid_eq(iid, &IID_IAudioSessionControl2)))
        p = &c->vt_session;
    *out = p;
    if (!p) return E_NOINTERFACE;
    InterlockedIncrement(&c->refs);
    return S_OK;
}

static ULONG client_addref(client *c) { return (ULONG)InterlockedIncrement(&c->refs); }
static ULONG client_release(client *c)
{
    LONG r = InterlockedDecrement(&c->refs);
    if (!r) client_free(c);
    return (ULONG)r;
}

/* IUnknown thunks for each face */
#define FACE(name, field) \
    static HRESULT name##_qi(void *s, REFIID i, void **o) { return client_qi(container(s, client, field), i, o); } \
    static ULONG name##_addref(void *s) { return client_addref(container(s, client, field)); } \
    static ULONG name##_release(void *s) { return client_release(container(s, client, field)); }
FACE(ac, vt_client)
FACE(rc, vt_render)
FACE(cc, vt_capture)
FACE(ck, vt_clock)
FACE(ck2, vt_clock2)
FACE(sv, vt_svol)
FACE(stv, vt_stvol)
FACE(ses, vt_session)
#define CL(s, field) container(s, client, field)

/* ---- IAudioClient ---- */

static HRESULT ac_Initialize(void *s, int mode, DWORD flags, REFERENCE_TIME duration, REFERENCE_TIME periodicity,
                             const WAVEFORMATEX *fmt, const GUID *session)
{
    (void)session;
    client *c = CL(s, vt_client);
    if (!fmt) return E_POINTER;
    if (mode != AUDCLNT_SHAREMODE_SHARED) return mode == 1 ? AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED : E_INVALIDARG;
    if (flags & AUDCLNT_STREAMFLAGS_LOOPBACK) return AUDCLNT_E_WRONG_ENDPOINT_TYPE;
    if (duration < 0 || periodicity < 0) return E_INVALIDARG;
    if (periodicity) return E_INVALIDARG;                     /* shared mode: must be 0 */
    int afmt = host_format(fmt);
    if (afmt < 0) return AUDCLNT_E_UNSUPPORTED_FORMAT;
    if (!is_mix_format(c->flow, fmt) && !(flags & AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM))
        return AUDCLNT_E_UNSUPPORTED_FORMAT;
    client_lock(c);
    if (c->initialized) { client_unlock(c); return AUDCLNT_E_ALREADY_INITIALIZED; }
    client_unlock(c);

    c->fmt = copy_format(fmt);
    if (!c->fmt) return E_OUTOFMEMORY;
    c->afmt = afmt;
    c->flags = flags;
    c->rate = fmt->nSamplesPerSec;
    c->frame = fmt->nBlockAlign;
    c->period = (UINT32)((UINT64)c->rate * PERIOD_HNS / 10000000);
    if (duration < 2 * PERIOD_HNS) duration = 2 * PERIOD_HNS;
    c->size = (UINT32)(((UINT64)c->rate * (UINT64)duration + 9999999) / 10000000);
    if (c->size < c->period * 2) c->size = c->period * 2;
    c->ring = heap_zalloc((SIZE_T)c->size * c->frame);
    c->scratch = heap_zalloc((SIZE_T)c->size * c->frame);
    c->tmp = heap_zalloc((SIZE_T)c->period * c->frame);
    c->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    for (int i = 0; i < 8; i++) c->chan[i] = 1.0f;
    if (!c->ring || !c->scratch || !c->tmp || !c->wake) return E_OUTOFMEMORY;
    if (c->flow == eRender && !open_host(c)) return E_FAIL;
    c->thread = CreateThread(NULL, 0, c->flow == eRender ? render_worker : capture_worker, c, 0, NULL);
    if (!c->thread) return E_OUTOFMEMORY;
    client_lock(c);
    c->initialized = 1;
    client_unlock(c);
    return S_OK;
}

static HRESULT ac_GetBufferSize(void *s, UINT32 *out)
{
    client *c = CL(s, vt_client);
    if (!out) return E_POINTER;
    if (!c->initialized) return AUDCLNT_E_NOT_INITIALIZED;
    *out = c->size;
    return S_OK;
}

static HRESULT ac_GetStreamLatency(void *s, REFERENCE_TIME *out)
{
    client *c = CL(s, vt_client);
    if (!out) return E_POINTER;
    if (!c->initialized) return AUDCLNT_E_NOT_INITIALIZED;
    *out = 2 * PERIOD_HNS;
    return S_OK;
}

static HRESULT ac_GetCurrentPadding(void *s, UINT32 *out)
{
    client *c = CL(s, vt_client);
    if (!out) return E_POINTER;
    if (!c->initialized) return AUDCLNT_E_NOT_INITIALIZED;
    client_lock(c);
    *out = c->queued;
    client_unlock(c);
    return S_OK;
}

static HRESULT ac_IsFormatSupported(void *s, int mode, const WAVEFORMATEX *fmt, WAVEFORMATEX **closest)
{
    client *c = CL(s, vt_client);
    if (!fmt) return E_POINTER;
    if (mode == AUDCLNT_SHAREMODE_SHARED && !closest) return E_POINTER;
    if (closest) *closest = NULL;
    if (mode != AUDCLNT_SHAREMODE_SHARED) return mode == 1 ? AUDCLNT_E_UNSUPPORTED_FORMAT : E_INVALIDARG;
    if (host_format(fmt) < 0) return AUDCLNT_E_UNSUPPORTED_FORMAT;
    if (is_mix_format(c->flow, fmt)) return S_OK;
    WAVEFORMATEXTENSIBLE m;
    mix_format(c->flow, &m);
    *closest = copy_format(&m.Format);
    return *closest ? S_FALSE : E_OUTOFMEMORY;
}

static HRESULT ac_GetMixFormat(void *s, WAVEFORMATEX **out)
{
    client *c = CL(s, vt_client);
    if (!out) return E_POINTER;
    WAVEFORMATEXTENSIBLE m;
    mix_format(c->flow, &m);
    *out = copy_format(&m.Format);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static HRESULT ac_GetDevicePeriod(void *s, REFERENCE_TIME *def, REFERENCE_TIME *min)
{
    (void)s;
    if (!def && !min) return E_POINTER;
    if (def) *def = PERIOD_HNS;
    if (min) *min = MIN_PERIOD_HNS;
    return S_OK;
}

static HRESULT ac_Start(void *s)
{
    client *c = CL(s, vt_client);
    if (!c->initialized) return AUDCLNT_E_NOT_INITIALIZED;
    client_lock(c);
    if (c->started) { client_unlock(c); return AUDCLNT_E_NOT_STOPPED; }
    if ((c->flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK) && !c->event) {
        client_unlock(c);
        return AUDCLNT_E_EVENTHANDLE_NOT_SET;
    }
    c->started = 1;
    client_unlock(c);
    SetEvent(c->wake);
    return S_OK;
}

static HRESULT ac_Stop(void *s)
{
    client *c = CL(s, vt_client);
    if (!c->initialized) return AUDCLNT_E_NOT_INITIALIZED;
    client_lock(c);
    int was = c->started;
    c->started = 0;
    client_unlock(c);
    SetEvent(c->wake);
    return was ? S_OK : S_FALSE;
}

static HRESULT ac_Reset(void *s)
{
    client *c = CL(s, vt_client);
    if (!c->initialized) return AUDCLNT_E_NOT_INITIALIZED;
    client_lock(c);
    if (c->started) { client_unlock(c); return AUDCLNT_E_NOT_STOPPED; }
    if (c->pending) { client_unlock(c); return AUDCLNT_E_BUFFER_OPERATION_PENDING; }
    c->rd = c->queued = 0;
    c->gen++;
    c->total = c->read_total = 0;
    c->discont = 0;
    client_unlock(c);
    if (c->flow == eRender) host_simple(c, WB_AUDIO_FLUSH);
    return S_OK;
}

static HRESULT ac_SetEventHandle(void *s, HANDLE ev)
{
    client *c = CL(s, vt_client);
    if (!ev) return E_INVALIDARG;
    if (!c->initialized) return AUDCLNT_E_NOT_INITIALIZED;
    if (!(c->flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK)) return AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED;
    c->event = ev;
    return S_OK;
}

static HRESULT ac_GetService(void *s, REFIID iid, void **out)
{
    client *c = CL(s, vt_client);
    if (!out) return E_POINTER;
    *out = NULL;
    if (!c->initialized) return AUDCLNT_E_NOT_INITIALIZED;
    if (guid_eq(iid, &IID_IAudioRenderClient) && c->flow != eRender) return AUDCLNT_E_WRONG_ENDPOINT_TYPE;
    if (guid_eq(iid, &IID_IAudioCaptureClient) && c->flow != eCapture) return AUDCLNT_E_WRONG_ENDPOINT_TYPE;
    if (guid_eq(iid, &IID_IAudioClient) || guid_eq(iid, &IID_IUnknown_)) return E_NOINTERFACE;
    return client_qi(c, iid, out);
}

/* IAudioClient2 */
static HRESULT ac_IsOffloadCapable(void *s, int cat, BOOL *out) { (void)s; (void)cat; if (!out) return E_POINTER; *out = FALSE; return S_OK; }
static HRESULT ac_SetClientProperties(void *s, const void *props) { (void)s; return props ? S_OK : E_POINTER; }
static HRESULT ac_GetBufferSizeLimits(void *s, const WAVEFORMATEX *f, BOOL ev, REFERENCE_TIME *mn, REFERENCE_TIME *mx)
{
    (void)s; (void)f; (void)ev; (void)mn; (void)mx;
    return E_NOTIMPL;                                         /* offload/exclusive only */
}

/* IAudioClient3 */
static HRESULT ac_GetSharedModeEnginePeriod(void *s, const WAVEFORMATEX *f, UINT32 *def, UINT32 *fund, UINT32 *mn,
                                            UINT32 *mx)
{
    (void)s;
    if (!f || !def || !fund || !mn || !mx) return E_POINTER;
    UINT32 p = (UINT32)((UINT64)f->nSamplesPerSec * PERIOD_HNS / 10000000);
    *def = *fund = *mn = *mx = p;
    return S_OK;
}

static HRESULT ac_GetCurrentSharedModeEnginePeriod(void *s, WAVEFORMATEX **fmt, UINT32 *period)
{
    client *c = CL(s, vt_client);
    if (!fmt || !period) return E_POINTER;
    WAVEFORMATEXTENSIBLE m;
    mix_format(c->flow, &m);
    *fmt = copy_format(&m.Format);
    *period = (UINT32)((UINT64)m.Format.nSamplesPerSec * PERIOD_HNS / 10000000);
    return *fmt ? S_OK : E_OUTOFMEMORY;
}

static HRESULT ac_InitializeSharedAudioStream(void *s, DWORD flags, UINT32 period, const WAVEFORMATEX *fmt,
                                              const GUID *session)
{
    (void)period;
    return ac_Initialize(s, AUDCLNT_SHAREMODE_SHARED, flags, 0, 0, fmt, session);
}

static const void *const ac_vtbl[] = {
    ac_qi, ac_addref, ac_release,
    ac_Initialize, ac_GetBufferSize, ac_GetStreamLatency, ac_GetCurrentPadding, ac_IsFormatSupported,
    ac_GetMixFormat, ac_GetDevicePeriod, ac_Start, ac_Stop, ac_Reset, ac_SetEventHandle, ac_GetService,
    ac_IsOffloadCapable, ac_SetClientProperties, ac_GetBufferSizeLimits,
    ac_GetSharedModeEnginePeriod, ac_GetCurrentSharedModeEnginePeriod, ac_InitializeSharedAudioStream,
};

/* ---- IAudioRenderClient ---- */

static HRESULT rc_GetBuffer(void *s, UINT32 n, BYTE **data)
{
    client *c = CL(s, vt_render);
    if (!data) return E_POINTER;
    *data = NULL;
    client_lock(c);
    if (c->pending) { client_unlock(c); return AUDCLNT_E_OUT_OF_ORDER; }
    if (n > c->size - c->queued) { client_unlock(c); return AUDCLNT_E_BUFFER_TOO_LARGE; }
    if (!n) { client_unlock(c); return S_OK; }
    UINT32 wr = (c->rd + c->queued) % c->size;
    c->pending_scratch = wr + n > c->size;
    *data = c->pending_scratch ? c->scratch : c->ring + (SIZE_T)wr * c->frame;
    c->pending = n;
    client_unlock(c);
    return S_OK;
}

static HRESULT rc_ReleaseBuffer(void *s, UINT32 n, DWORD flags)
{
    client *c = CL(s, vt_render);
    client_lock(c);
    if (!c->pending) { client_unlock(c); return n ? AUDCLNT_E_OUT_OF_ORDER : S_OK; }
    if (n > c->pending) { client_unlock(c); return AUDCLNT_E_INVALID_SIZE; }
    UINT32 wr = (c->rd + c->queued) % c->size;
    if (n) {
        if (c->pending_scratch) {
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) silence(c, c->scratch, n);
            UINT32 first = c->size - wr < n ? c->size - wr : n;
            memcpy(c->ring + (SIZE_T)wr * c->frame, c->scratch, (SIZE_T)first * c->frame);
            if (n > first) memcpy(c->ring, c->scratch + (SIZE_T)first * c->frame, (SIZE_T)(n - first) * c->frame);
        } else if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
            silence(c, c->ring + (SIZE_T)wr * c->frame, n);
        }
        c->queued += n;
    }
    c->pending = 0;
    client_unlock(c);
    SetEvent(c->wake);
    return S_OK;
}

static const void *const rc_vtbl[] = { rc_qi, rc_addref, rc_release, rc_GetBuffer, rc_ReleaseBuffer };

/* ---- IAudioCaptureClient ---- */

static HRESULT cc_GetBuffer(void *s, BYTE **data, UINT32 *frames, DWORD *flags, UINT64 *devpos, UINT64 *qpc)
{
    client *c = CL(s, vt_capture);
    if (!data || !frames || !flags) return E_POINTER;
    client_lock(c);
    if (c->pending) { client_unlock(c); return AUDCLNT_E_OUT_OF_ORDER; }
    UINT32 n = c->queued < c->period ? c->queued : c->period;
    if (n > c->size - c->rd) n = c->size - c->rd;             /* one contiguous packet */
    *frames = n;
    if (!n) {
        *data = NULL;
        *flags = 0;
        client_unlock(c);
        if (devpos) *devpos = 0;
        if (qpc) *qpc = 0;
        return AUDCLNT_S_BUFFER_EMPTY;
    }
    *data = c->ring + (SIZE_T)c->rd * c->frame;
    *flags = c->discont ? AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY : 0;
    c->discont = 0;
    if (devpos) *devpos = c->read_total;
    c->pending = n;
    client_unlock(c);
    if (qpc) *qpc = qpc_hns();
    return S_OK;
}

static HRESULT cc_ReleaseBuffer(void *s, UINT32 n)
{
    client *c = CL(s, vt_capture);
    client_lock(c);
    if (!c->pending) { client_unlock(c); return n ? AUDCLNT_E_OUT_OF_ORDER : S_OK; }
    if (n && n != c->pending) { client_unlock(c); return AUDCLNT_E_INVALID_SIZE; }
    if (n) {
        c->rd = (c->rd + n) % c->size;
        c->queued -= n;
        c->read_total += n;
    }
    c->pending = 0;
    client_unlock(c);
    return S_OK;
}

static HRESULT cc_GetNextPacketSize(void *s, UINT32 *out)
{
    client *c = CL(s, vt_capture);
    if (!out) return E_POINTER;
    client_lock(c);
    UINT32 n = c->queued < c->period ? c->queued : c->period;
    if (n > c->size - c->rd) n = c->size - c->rd;
    *out = n;
    client_unlock(c);
    return S_OK;
}

static const void *const cc_vtbl[] = { cc_qi, cc_addref, cc_release, cc_GetBuffer, cc_ReleaseBuffer, cc_GetNextPacketSize };

/* ---- IAudioClock / IAudioClock2 ---- */

static UINT64 played_frames(client *c)
{
    client_lock(c);
    UINT64 t = c->flow == eRender ? c->total : c->read_total;
    client_unlock(c);
    if (c->flow == eRender) {
        UINT64 d = host_delay_frames(c);
        t = d < t ? t - d : 0;
    }
    return t;
}

static HRESULT ck_GetFrequency(void *s, UINT64 *f)
{
    client *c = CL(s, vt_clock);
    if (!f) return E_POINTER;
    *f = (UINT64)c->rate * c->frame;                           /* bytes per second in shared mode */
    return S_OK;
}

static HRESULT ck_GetPosition(void *s, UINT64 *pos, UINT64 *qpc)
{
    client *c = CL(s, vt_clock);
    if (!pos) return E_POINTER;
    *pos = played_frames(c) * c->frame;
    if (qpc) *qpc = qpc_hns();
    return S_OK;
}

static HRESULT ck_GetCharacteristics(void *s, DWORD *out) { (void)s; if (!out) return E_POINTER; *out = 1; return S_OK; }

static const void *const ck_vtbl[] = { ck_qi, ck_addref, ck_release, ck_GetFrequency, ck_GetPosition, ck_GetCharacteristics };

static HRESULT ck2_GetDevicePosition(void *s, UINT64 *pos, UINT64 *qpc)
{
    client *c = CL(s, vt_clock2);
    if (!pos) return E_POINTER;
    *pos = played_frames(c);
    if (qpc) *qpc = qpc_hns();
    return S_OK;
}

static const void *const ck2_vtbl[] = { ck2_qi, ck2_addref, ck2_release, ck2_GetDevicePosition };

/* ---- ISimpleAudioVolume ---- */

static HRESULT sv_SetMasterVolume(void *s, float v, const GUID *ctx)
{
    (void)ctx;
    if (v < 0.0f || v > 1.0f) return E_INVALIDARG;
    CL(s, vt_svol)->master = v;
    return S_OK;
}
static HRESULT sv_GetMasterVolume(void *s, float *v) { if (!v) return E_POINTER; *v = CL(s, vt_svol)->master; return S_OK; }
static HRESULT sv_SetMute(void *s, BOOL m, const GUID *ctx) { (void)ctx; CL(s, vt_svol)->mute = m ? TRUE : FALSE; return S_OK; }
static HRESULT sv_GetMute(void *s, BOOL *m) { if (!m) return E_POINTER; *m = CL(s, vt_svol)->mute; return S_OK; }

static const void *const sv_vtbl[] = { sv_qi, sv_addref, sv_release, sv_SetMasterVolume, sv_GetMasterVolume, sv_SetMute, sv_GetMute };

/* ---- IAudioStreamVolume ---- */

static HRESULT stv_GetChannelCount(void *s, UINT32 *n) { if (!n) return E_POINTER; *n = CL(s, vt_stvol)->fmt->nChannels; return S_OK; }
static HRESULT stv_SetChannelVolume(void *s, UINT32 i, float v)
{
    client *c = CL(s, vt_stvol);
    if (i >= c->fmt->nChannels || v < 0.0f || v > 1.0f) return E_INVALIDARG;
    if (i < 8) c->chan[i] = v;
    return S_OK;
}
static HRESULT stv_GetChannelVolume(void *s, UINT32 i, float *v)
{
    client *c = CL(s, vt_stvol);
    if (!v) return E_POINTER;
    if (i >= c->fmt->nChannels) return E_INVALIDARG;
    *v = i < 8 ? c->chan[i] : 1.0f;
    return S_OK;
}
static HRESULT stv_SetAllVolumes(void *s, UINT32 n, const float *v)
{
    client *c = CL(s, vt_stvol);
    if (!v) return E_POINTER;
    if (n != c->fmt->nChannels) return E_INVALIDARG;
    for (UINT32 i = 0; i < n; i++) if (v[i] < 0.0f || v[i] > 1.0f) return E_INVALIDARG;
    for (UINT32 i = 0; i < n && i < 8; i++) c->chan[i] = v[i];
    return S_OK;
}
static HRESULT stv_GetAllVolumes(void *s, UINT32 n, float *v)
{
    client *c = CL(s, vt_stvol);
    if (!v) return E_POINTER;
    if (n != c->fmt->nChannels) return E_INVALIDARG;
    for (UINT32 i = 0; i < n; i++) v[i] = i < 8 ? c->chan[i] : 1.0f;
    return S_OK;
}

static const void *const stv_vtbl[] = {
    stv_qi, stv_addref, stv_release, stv_GetChannelCount, stv_SetChannelVolume, stv_GetChannelVolume,
    stv_SetAllVolumes, stv_GetAllVolumes,
};

/* ---- IAudioSessionControl2 ---- */

static HRESULT ses_GetState(void *s, int *st)
{
    client *c = CL(s, vt_session);
    if (!st) return E_POINTER;
    *st = c->started ? 1 : 0;                                  /* AudioSessionStateActive / Inactive */
    return S_OK;
}
static HRESULT ses_GetString(void *s, WCHAR **out) { (void)s; if (!out) return E_POINTER; *out = co_wcsdup(u""); return *out ? S_OK : E_OUTOFMEMORY; }
static HRESULT ses_SetString(void *s, const WCHAR *v, const GUID *ctx) { (void)s; (void)ctx; return v ? S_OK : E_POINTER; }
static HRESULT ses_GetGroupingParam(void *s, GUID *g) { (void)s; if (!g) return E_POINTER; memset(g, 0, sizeof *g); return S_OK; }
static HRESULT ses_SetGroupingParam(void *s, const GUID *g, const GUID *ctx) { (void)s; (void)ctx; return g ? S_OK : E_POINTER; }
static HRESULT ses_RegisterNotification(void *s, void *cb) { (void)s; return cb ? S_OK : E_POINTER; }
static HRESULT ses_GetSessionIdentifier(void *s, WCHAR **out)
{
    (void)s;
    if (!out) return E_POINTER;
    *out = co_wcsdup(u"{0.0.0.00000000}.{5d8c3a2e-0b3a-4c6f-9e51-574252494401}|WinBridge%b{00000000-0000-0000-0000-000000000000}");
    return *out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT ses_GetProcessId(void *s, DWORD *pid) { (void)s; if (!pid) return E_POINTER; *pid = GetCurrentProcessId(); return S_OK; }
static HRESULT ses_IsSystemSoundsSession(void *s) { (void)s; return S_FALSE; }
static HRESULT ses_SetDuckingPreference(void *s, BOOL opt) { (void)s; (void)opt; return S_OK; }

static const void *const ses_vtbl[] = {
    ses_qi, ses_addref, ses_release,
    ses_GetState, ses_GetString, ses_SetString, ses_GetString, ses_SetString, ses_GetGroupingParam,
    ses_SetGroupingParam, ses_RegisterNotification, ses_RegisterNotification,
    ses_GetSessionIdentifier, ses_GetSessionIdentifier, ses_GetProcessId, ses_IsSystemSoundsSession,
    ses_SetDuckingPreference,
};

/* ---------------- devices ---------------- */

typedef struct {
    vtbl_t vt_device, vt_endpoint, vt_props, vt_sessions;
    int    flow;
    endpoint_volume vol;
} device;

static device devices[2];

static HRESULT client_new(device *d, void **out, REFIID iid)
{
    client *c = heap_zalloc(sizeof *c);
    if (!c) return E_OUTOFMEMORY;
    c->vt_client = ac_vtbl;
    c->vt_render = rc_vtbl;
    c->vt_capture = cc_vtbl;
    c->vt_clock = ck_vtbl;
    c->vt_clock2 = ck2_vtbl;
    c->vt_svol = sv_vtbl;
    c->vt_stvol = stv_vtbl;
    c->vt_session = ses_vtbl;
    c->refs = 1;
    c->flow = d->flow;
    c->master = 1.0f;
    c->epvol = &d->vol;
    HRESULT hr = client_qi(c, iid, out);
    client_release(c);
    return hr;
}

/* devices live as long as the process; their counts are cosmetic */
static ULONG static_addref(void *s) { (void)s; return 2; }
static ULONG static_release(void *s) { (void)s; return 1; }

static HRESULT dev_qi(device *d, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IMMDevice)) *out = &d->vt_device;
    else if (guid_eq(iid, &IID_IMMEndpoint)) *out = &d->vt_endpoint;
    else { *out = NULL; return E_NOINTERFACE; }
    return S_OK;
}

#define DEV(s, f) container(s, device, f)
static HRESULT md_qi(void *s, REFIID i, void **o) { return dev_qi(DEV(s, vt_device), i, o); }
static HRESULT ep_qi(void *s, REFIID i, void **o) { return dev_qi(DEV(s, vt_endpoint), i, o); }

static HRESULT md_Activate(void *s, REFIID iid, DWORD ctx, void *params, void **out)
{
    (void)ctx; (void)params;
    device *d = DEV(s, vt_device);
    if (!iid || !out) return E_POINTER;
    *out = NULL;
    if (guid_eq(iid, &IID_IAudioClient) || guid_eq(iid, &IID_IAudioClient2) || guid_eq(iid, &IID_IAudioClient3))
        return client_new(d, out, iid);
    if (guid_eq(iid, &IID_IAudioEndpointVolume)) { *out = &d->vol.vt; return S_OK; }
    if (guid_eq(iid, &IID_IAudioSessionManager) || guid_eq(iid, &IID_IAudioSessionManager2)) {
        *out = &d->vt_sessions;
        return S_OK;
    }
    return E_NOINTERFACE;
}

static HRESULT md_OpenPropertyStore(void *s, DWORD access, void **out)
{
    (void)access;
    device *d = DEV(s, vt_device);
    if (!out) return E_POINTER;
    *out = &d->vt_props;
    return S_OK;
}

static void device_id(int flow, WCHAR *buf)
{
    buf[0] = 0;
    wcat(buf, flow == eRender ? u"{0.0.0.00000000}." : u"{0.0.1.00000000}.");
    WCHAR g[40];
    StringFromGUID2(&endpoint_guid[flow], g, 40);
    for (int i = 0; g[i]; i++) if (g[i] >= 'A' && g[i] <= 'F') g[i] = (WCHAR)(g[i] - 'A' + 'a');
    wcat(buf, g);
}

static HRESULT md_GetId(void *s, WCHAR **out)
{
    device *d = DEV(s, vt_device);
    if (!out) return E_POINTER;
    WCHAR id[64];
    device_id(d->flow, id);
    *out = co_wcsdup(id);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static HRESULT md_GetState(void *s, DWORD *st) { (void)s; if (!st) return E_POINTER; *st = DEVICE_STATE_ACTIVE; return S_OK; }

static const void *const md_vtbl[] = { md_qi, static_addref, static_release, md_Activate, md_OpenPropertyStore, md_GetId, md_GetState };

static HRESULT ep_GetDataFlow(void *s, int *flow) { if (!flow) return E_POINTER; *flow = DEV(s, vt_endpoint)->flow; return S_OK; }
static const void *const ep_vtbl[] = { ep_qi, static_addref, static_release, ep_GetDataFlow };

/* ---- IPropertyStore ---- */

static const struct { const GUID *fmtid; DWORD pid; } prop_keys[] = {
    { &fmt_device, 14 },        /* PKEY_Device_FriendlyName */
    { &fmt_device, 2 },         /* PKEY_Device_DeviceDesc */
    { &fmt_iface, 2 },          /* PKEY_DeviceInterface_FriendlyName */
    { &fmt_endpoint, 0 },       /* PKEY_AudioEndpoint_FormFactor */
    { &fmt_endpoint, 3 },       /* PKEY_AudioEndpoint_PhysicalSpeakers */
    { &fmt_endpoint, 4 },       /* PKEY_AudioEndpoint_GUID */
    { &fmt_engine, 0 },         /* PKEY_AudioEngine_DeviceFormat */
};
#define NPROPS (sizeof prop_keys / sizeof *prop_keys)

static HRESULT ps_qi(void *s, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IPropertyStore)) { *out = s; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}

static HRESULT ps_GetCount(void *s, DWORD *n) { (void)s; if (!n) return E_POINTER; *n = NPROPS; return S_OK; }

static HRESULT ps_GetAt(void *s, DWORD i, PROPERTYKEY *key)
{
    (void)s;
    if (!key) return E_POINTER;
    if (i >= NPROPS) return E_INVALIDARG;
    key->fmtid = *prop_keys[i].fmtid;
    key->pid = prop_keys[i].pid;
    return S_OK;
}

static HRESULT ps_GetValue(void *s, const PROPERTYKEY *key, PROPVARIANT *pv)
{
    device *d = DEV(s, vt_props);
    if (!key || !pv) return E_POINTER;
    memset(pv, 0, sizeof *pv);
    const wb_audio_probe *p = audio_probe();
    WCHAR name[96], desc[40];
    ascii_to_w(desc, d->flow == eRender ? p->out_name : p->in_name, 40);
    if (guid_eq(&key->fmtid, &fmt_device) && (key->pid == 14 || key->pid == 2)) {
        if (key->pid == 2) { pv->vt = VT_LPWSTR; pv->pwszVal = co_wcsdup(desc); }
        else {
            name[0] = 0;
            wcat(name, desc);
            wcat(name, u" (WinBridge Audio)");
            pv->vt = VT_LPWSTR;
            pv->pwszVal = co_wcsdup(name);
        }
        return pv->pwszVal ? S_OK : E_OUTOFMEMORY;
    }
    if (guid_eq(&key->fmtid, &fmt_iface) && key->pid == 2) {
        pv->vt = VT_LPWSTR;
        pv->pwszVal = co_wcsdup(u"WinBridge Audio");
        return pv->pwszVal ? S_OK : E_OUTOFMEMORY;
    }
    if (guid_eq(&key->fmtid, &fmt_endpoint) && key->pid == 0) {
        pv->vt = VT_UI4;
        pv->ulVal = d->flow == eRender ? 1 /* Speakers */ : 4 /* Microphone */;
        return S_OK;
    }
    if (guid_eq(&key->fmtid, &fmt_endpoint) && key->pid == 3) {
        WAVEFORMATEXTENSIBLE m;
        mix_format(d->flow, &m);
        pv->vt = VT_UI4;
        pv->ulVal = m.dwChannelMask;
        return S_OK;
    }
    if (guid_eq(&key->fmtid, &fmt_endpoint) && key->pid == 4) {
        WCHAR g[40];
        StringFromGUID2(&endpoint_guid[d->flow], g, 40);
        pv->vt = VT_LPWSTR;
        pv->pwszVal = co_wcsdup(g);
        return pv->pwszVal ? S_OK : E_OUTOFMEMORY;
    }
    if (guid_eq(&key->fmtid, &fmt_engine) && key->pid == 0) {
        WAVEFORMATEXTENSIBLE m;
        mix_format(d->flow, &m);
        BYTE *b = CoTaskMemAlloc(sizeof m);
        if (!b) return E_OUTOFMEMORY;
        memcpy(b, &m, sizeof m);
        pv->vt = VT_BLOB;
        pv->blob.cbSize = sizeof m;
        pv->blob.pBlobData = b;
        return S_OK;
    }
    return S_OK;                                               /* unknown keys: VT_EMPTY */
}

static HRESULT ps_SetValue(void *s, const PROPERTYKEY *k, const PROPVARIANT *v) { (void)s; (void)k; (void)v; return STG_E_ACCESSDENIED; }
static HRESULT ps_Commit(void *s) { (void)s; return STG_E_ACCESSDENIED; }

static const void *const ps_vtbl[] = { ps_qi, static_addref, static_release, ps_GetCount, ps_GetAt, ps_GetValue, ps_SetValue, ps_Commit };

/* ---- IAudioEndpointVolume ---- */

static HRESULT ev_qi(void *s, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IAudioEndpointVolume)) { *out = s; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}

#define EV(s) container(s, endpoint_volume, vt)
static HRESULT ev_RegisterNotify(void *s, void *cb) { (void)s; return cb ? S_OK : E_POINTER; }
static HRESULT ev_GetChannelCount(void *s, UINT *n) { (void)s; if (!n) return E_POINTER; *n = 2; return S_OK; }

/* dB <-> scalar over Windows' usual -96..0 dB range, linear in dB like its curve's ends */
static float db_of(float x) { return x <= 0.0f ? -96.0f : -96.0f * (1.0f - x); }
static float scalar_of(float db) { return db <= -96.0f ? 0.0f : db >= 0.0f ? 1.0f : 1.0f + db / 96.0f; }

static HRESULT ev_SetMasterLevel(void *s, float db, const GUID *ctx) { (void)ctx; if (db < -96.0f || db > 0.0f) return E_INVALIDARG; EV(s)->level = scalar_of(db); return S_OK; }
static HRESULT ev_SetMasterScalar(void *s, float x, const GUID *ctx) { (void)ctx; if (x < 0.0f || x > 1.0f) return E_INVALIDARG; EV(s)->level = x; return S_OK; }
static HRESULT ev_GetMasterLevel(void *s, float *db) { if (!db) return E_POINTER; *db = db_of(EV(s)->level); return S_OK; }
static HRESULT ev_GetMasterScalar(void *s, float *x) { if (!x) return E_POINTER; *x = EV(s)->level; return S_OK; }
static HRESULT ev_SetChannelLevel(void *s, UINT i, float db, const GUID *ctx) { return i < 2 ? ev_SetMasterLevel(s, db, ctx) : E_INVALIDARG; }
static HRESULT ev_SetChannelScalar(void *s, UINT i, float x, const GUID *ctx) { return i < 2 ? ev_SetMasterScalar(s, x, ctx) : E_INVALIDARG; }
static HRESULT ev_GetChannelLevel(void *s, UINT i, float *db) { return i < 2 ? ev_GetMasterLevel(s, db) : E_INVALIDARG; }
static HRESULT ev_GetChannelScalar(void *s, UINT i, float *x) { return i < 2 ? ev_GetMasterScalar(s, x) : E_INVALIDARG; }
static HRESULT ev_SetMute(void *s, BOOL m, const GUID *ctx)
{
    (void)ctx;
    endpoint_volume *v = EV(s);
    BOOL old = v->mute;
    v->mute = m ? TRUE : FALSE;
    return old == v->mute ? S_FALSE : S_OK;
}
static HRESULT ev_GetMute(void *s, BOOL *m) { if (!m) return E_POINTER; *m = EV(s)->mute; return S_OK; }
static HRESULT ev_GetVolumeStepInfo(void *s, UINT *step, UINT *count)
{
    if (!step && !count) return E_POINTER;
    if (count) *count = 101;
    if (step) *step = (UINT)(EV(s)->level * 100.0f + 0.5f);
    return S_OK;
}
static HRESULT ev_VolumeStepUp(void *s, const GUID *ctx) { (void)ctx; endpoint_volume *v = EV(s); v->level = v->level + 0.01f > 1.0f ? 1.0f : v->level + 0.01f; return S_OK; }
static HRESULT ev_VolumeStepDown(void *s, const GUID *ctx) { (void)ctx; endpoint_volume *v = EV(s); v->level = v->level - 0.01f < 0.0f ? 0.0f : v->level - 0.01f; return S_OK; }
static HRESULT ev_QueryHardwareSupport(void *s, DWORD *m) { (void)s; if (!m) return E_POINTER; *m = 0; return S_OK; }
static HRESULT ev_GetVolumeRange(void *s, float *mn, float *mx, float *inc)
{
    (void)s;
    if (!mn || !mx || !inc) return E_POINTER;
    *mn = -96.0f; *mx = 0.0f; *inc = 0.96f;
    return S_OK;
}

static const void *const epvol_vtbl[] = {
    ev_qi, static_addref, static_release, ev_RegisterNotify, ev_RegisterNotify, ev_GetChannelCount,
    ev_SetMasterLevel, ev_SetMasterScalar, ev_GetMasterLevel, ev_GetMasterScalar,
    ev_SetChannelLevel, ev_SetChannelScalar, ev_GetChannelLevel, ev_GetChannelScalar,
    ev_SetMute, ev_GetMute, ev_GetVolumeStepInfo, ev_VolumeStepUp, ev_VolumeStepDown,
    ev_QueryHardwareSupport, ev_GetVolumeRange,
};

/* ---- IAudioSessionManager2: one session per process, volume kept here ---- */

typedef struct { vtbl_t vt_svol, vt_ctl; } session;
static session the_session;

static HRESULT sm_qi(void *s, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IAudioSessionManager) ||
        guid_eq(iid, &IID_IAudioSessionManager2)) { *out = s; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}

static HRESULT ssv_qi(void *s, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_ISimpleAudioVolume)) { *out = s; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static HRESULT ssv_SetMasterVolume(void *s, float v, const GUID *ctx) { (void)s; (void)ctx; if (v < 0.0f || v > 1.0f) return E_INVALIDARG; session_level = v; return S_OK; }
static HRESULT ssv_GetMasterVolume(void *s, float *v) { (void)s; if (!v) return E_POINTER; *v = session_level; return S_OK; }
static HRESULT ssv_SetMute(void *s, BOOL m, const GUID *ctx) { (void)s; (void)ctx; session_mute = m ? TRUE : FALSE; return S_OK; }
static HRESULT ssv_GetMute(void *s, BOOL *m) { (void)s; if (!m) return E_POINTER; *m = session_mute; return S_OK; }
static const void *const ssv_vtbl[] = { ssv_qi, static_addref, static_release, ssv_SetMasterVolume, ssv_GetMasterVolume, ssv_SetMute, ssv_GetMute };

static HRESULT sctl_qi(void *s, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IAudioSessionControl) ||
        guid_eq(iid, &IID_IAudioSessionControl2)) { *out = s; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static HRESULT sctl_GetState(void *s, int *st) { (void)s; if (!st) return E_POINTER; *st = 0; return S_OK; }
static const void *const sctl_vtbl[] = {
    sctl_qi, static_addref, static_release,
    sctl_GetState, ses_GetString, ses_SetString, ses_GetString, ses_SetString, ses_GetGroupingParam,
    ses_SetGroupingParam, ses_RegisterNotification, ses_RegisterNotification,
    ses_GetSessionIdentifier, ses_GetSessionIdentifier, ses_GetProcessId, ses_IsSystemSoundsSession,
    ses_SetDuckingPreference,
};

static HRESULT sm_GetAudioSessionControl(void *s, const GUID *g, DWORD flags, void **out)
{
    (void)s; (void)g; (void)flags;
    if (!out) return E_POINTER;
    *out = &the_session.vt_ctl;
    return S_OK;
}
static HRESULT sm_GetSimpleAudioVolume(void *s, const GUID *g, DWORD flags, void **out)
{
    (void)s; (void)g; (void)flags;
    if (!out) return E_POINTER;
    *out = &the_session.vt_svol;
    return S_OK;
}
static HRESULT sm_GetSessionEnumerator(void *s, void **out) { (void)s; if (out) *out = NULL; return E_NOTIMPL; }
static HRESULT sm_RegisterSessionNotification(void *s, void *cb) { (void)s; return cb ? S_OK : E_POINTER; }
static HRESULT sm_RegisterDuckNotification(void *s, const WCHAR *id, void *cb) { (void)s; (void)id; return cb ? S_OK : E_POINTER; }

static const void *const sessions_vtbl[] = {
    sm_qi, static_addref, static_release, sm_GetAudioSessionControl, sm_GetSimpleAudioVolume,
    sm_GetSessionEnumerator, sm_RegisterSessionNotification, sm_RegisterSessionNotification,
    sm_RegisterDuckNotification, sm_RegisterSessionNotification,
};

static void devices_init(void)
{
    static LONG done;
    if (__atomic_load_n(&done, __ATOMIC_ACQUIRE)) return;
    for (int f = 0; f < 2; f++) {
        devices[f].vt_device = md_vtbl;
        devices[f].vt_endpoint = ep_vtbl;
        devices[f].vt_props = ps_vtbl;
        devices[f].vt_sessions = sessions_vtbl;
        devices[f].flow = f;
        devices[f].vol.vt = epvol_vtbl;
        devices[f].vol.level = 1.0f;
    }
    the_session.vt_svol = ssv_vtbl;
    the_session.vt_ctl = sctl_vtbl;
    __atomic_store_n(&done, 1, __ATOMIC_RELEASE);
}

/* ---------------- IMMDeviceCollection ---------------- */

typedef struct { vtbl_t vt; LONG refs; UINT n; int flows[2]; } collection;

static HRESULT col_qi(void *s, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IMMDeviceCollection)) {
        *out = s;
        InterlockedIncrement(&((collection *)s)->refs);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG col_addref(void *s) { return (ULONG)InterlockedIncrement(&((collection *)s)->refs); }
static ULONG col_release(void *s)
{
    LONG r = InterlockedDecrement(&((collection *)s)->refs);
    if (!r) heap_free(s);
    return (ULONG)r;
}
static HRESULT col_GetCount(void *s, UINT *n) { if (!n) return E_POINTER; *n = ((collection *)s)->n; return S_OK; }
static HRESULT col_Item(void *s, UINT i, void **out)
{
    collection *c = s;
    if (!out) return E_POINTER;
    if (i >= c->n) { *out = NULL; return E_INVALIDARG; }
    *out = &devices[c->flows[i]].vt_device;
    return S_OK;
}
static const void *const col_vtbl[] = { col_qi, col_addref, col_release, col_GetCount, col_Item };

/* ---------------- IMMDeviceEnumerator ---------------- */

static vtbl_t enumerator;

static HRESULT en_qi(void *s, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IMMDeviceEnumerator)) { *out = s; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}

static HRESULT en_EnumAudioEndpoints(void *s, int flow, DWORD mask, void **out)
{
    (void)s;
    if (!out) return E_POINTER;
    *out = NULL;
    if (flow < eRender || flow > eAll || !mask || (mask & ~0xFu)) return E_INVALIDARG;
    collection *c = heap_zalloc(sizeof *c);
    if (!c) return E_OUTOFMEMORY;
    c->vt = col_vtbl;
    c->refs = 1;
    if (mask & DEVICE_STATE_ACTIVE)
        for (int f = 0; f < 2; f++)
            if ((flow == eAll || flow == f) && has_flow(f)) c->flows[c->n++] = f;
    *out = c;
    return S_OK;
}

static HRESULT en_GetDefaultAudioEndpoint(void *s, int flow, int role, void **out)
{
    (void)s;
    if (!out) return E_POINTER;
    *out = NULL;
    if (flow != eRender && flow != eCapture) return E_INVALIDARG;
    if (role < 0 || role > 2) return E_INVALIDARG;
    if (!has_flow(flow)) return E_NOTFOUND;
    *out = &devices[flow].vt_device;
    return S_OK;
}

static HRESULT en_GetDevice(void *s, const WCHAR *id, void **out)
{
    (void)s;
    if (!id || !out) return E_POINTER;
    *out = NULL;
    for (int f = 0; f < 2; f++) {
        if (!has_flow(f)) continue;
        WCHAR mine[64];
        device_id(f, mine);
        int i = 0;
        for (; mine[i]; i++) {
            WCHAR a = mine[i], b = id[i];
            if (b >= 'A' && b <= 'Z') b = (WCHAR)(b - 'A' + 'a');
            if (a != b) break;
        }
        if (!mine[i] && !id[i]) { *out = &devices[f].vt_device; return S_OK; }
    }
    return E_NOTFOUND;
}

static HRESULT en_RegisterCallback(void *s, void *cb) { (void)s; return cb ? S_OK : E_POINTER; }

static const void *const en_vtbl[] = {
    en_qi, static_addref, static_release, en_EnumAudioEndpoints, en_GetDefaultAudioEndpoint, en_GetDevice,
    en_RegisterCallback, en_RegisterCallback,
};

/* ---------------- class factory ---------------- */

static HRESULT cf_qi(void *s, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    if (guid_eq(iid, &IID_IUnknown_) || guid_eq(iid, &IID_IClassFactory)) { *out = s; return S_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}

static HRESULT cf_CreateInstance(void *s, IUnknown *outer, REFIID iid, void **out)
{
    (void)s;
    if (!out) return E_POINTER;
    *out = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    devices_init();
    enumerator = en_vtbl;
    return en_qi(&enumerator, iid, out);
}

static HRESULT cf_LockServer(void *s, BOOL lock) { (void)s; (void)lock; return S_OK; }

static const void *const cf_vtbl[] = { cf_qi, static_addref, static_release, cf_CreateInstance, cf_LockServer };
static vtbl_t factory = cf_vtbl;

EXPORT HRESULT DllGetClassObject(REFCLSID clsid, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (!guid_eq(clsid, &CLSID_MMDeviceEnumerator)) return CLASS_E_CLASSNOTAVAILABLE;
    return cf_qi(&factory, iid, out);
}

EXPORT HRESULT DllCanUnloadNow(void) { return S_FALSE; }

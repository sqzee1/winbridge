/* audio_basic.c - phase 8f: waveOut playback with callbacks, reset and
 * position; waveIn device consistency (no microphone is opened); WASAPI
 * through CoCreateInstance(MMDeviceEnumerator): endpoints, ids, property
 * store, IAudioClient errors and formats, event-driven shared-mode
 * rendering, the clock, stop/reset and the volume interfaces; the PCM
 * converter of msacm32. Output must match tests/expected/audio_basic.out.
 * Anything that depends on the hardware (rates, names, latencies) is only
 * checked for sanity, never printed.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <mmsystem.h>
#include <mmreg.h>
#include <msacm.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <functiondiscoverykeys_devpkey.h>
#include "testlib.h"

TESTLIB_CRT
int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *p = a, *q = b;
    for (; n; n--, p++, q++) if (*p != *q) return *p < *q ? -1 : 1;
    return 0;
}

#define G(a, b, c, d0, d1, d2, d3, d4, d5, d6, d7) { a, b, c, { d0, d1, d2, d3, d4, d5, d6, d7 } }
static const CLSID t_CLSID_MMDeviceEnumerator = G(0xBCDE0395, 0xE52F, 0x467C, 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E);
static const IID t_IID_IMMDeviceEnumerator = G(0xA95664D2, 0x9614, 0x4F35, 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6);
static const IID t_IID_IAudioClient = G(0x1CB9AD4C, 0xDBFA, 0x4C32, 0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2);
static const IID t_IID_IAudioRenderClient = G(0xF294ACFC, 0x3146, 0x4483, 0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2);
static const IID t_IID_IAudioCaptureClient = G(0xC8ADBD64, 0xE71E, 0x48A0, 0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17);
static const IID t_IID_IAudioClock = G(0xCD63314F, 0x3FBA, 0x4A1B, 0x81, 0x2C, 0xEF, 0x96, 0x35, 0x87, 0x28, 0xE7);
static const IID t_IID_ISimpleAudioVolume = G(0x87CE5498, 0x68D6, 0x44E5, 0x92, 0x15, 0x6D, 0xA4, 0x7E, 0xF8, 0x83, 0xD8);
static const IID t_IID_IMMEndpoint = G(0x1BE09788, 0x6894, 0x4089, 0x85, 0x86, 0x9A, 0x2A, 0x6C, 0x26, 0x5A, 0xC5);
static const GUID t_sub_float = G(0x00000003, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71);
static const PROPERTYKEY t_PKEY_Device_FriendlyName = { G(0xA45C254E, 0xDF1C, 0x4EFD, 0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0), 14 };

static int w_prefix(const WCHAR *s, const WCHAR *p) { while (*p) if (*s++ != *p++) return 0; return 1; }

/* ---------------- waveOut ---------------- */

static volatile LONG g_open, g_done, g_close;
static HANDLE g_done_event;

static void CALLBACK wave_cb(HWAVEOUT h, UINT msg, DWORD_PTR inst, DWORD_PTR p1, DWORD_PTR p2)
{
    (void)h; (void)inst; (void)p1; (void)p2;
    if (msg == WOM_OPEN) InterlockedIncrement(&g_open);
    else if (msg == WOM_CLOSE) InterlockedIncrement(&g_close);
    else if (msg == WOM_DONE) { InterlockedIncrement(&g_done); SetEvent(g_done_event); }
}

static void fill_fmt(WAVEFORMATEX *f, DWORD rate, WORD ch, WORD bits)
{
    f->wFormatTag = WAVE_FORMAT_PCM;
    f->nChannels = ch;
    f->nSamplesPerSec = rate;
    f->wBitsPerSample = bits;
    f->nBlockAlign = (WORD)(ch * bits / 8);
    f->nAvgBytesPerSec = rate * f->nBlockAlign;
    f->cbSize = 0;
}

static void test_waveout(void)
{
    t_check(waveOutGetNumDevs() >= 1, "waveOutGetNumDevs >= 1", waveOutGetNumDevs());
    WAVEOUTCAPSW caps;
    MMRESULT r = waveOutGetDevCapsW(WAVE_MAPPER, &caps, sizeof caps);
    t_check(r == MMSYSERR_NOERROR && caps.szPname[0], "waveOutGetDevCapsW(WAVE_MAPPER)", r);
    r = waveOutGetDevCapsW(5, &caps, sizeof caps);
    t_check(r == MMSYSERR_BADDEVICEID, "waveOutGetDevCapsW bad id", r);

    WAVEFORMATEX f;
    fill_fmt(&f, 44100, 2, 16);
    r = waveOutOpen(NULL, WAVE_MAPPER, &f, 0, 0, WAVE_FORMAT_QUERY);
    t_check(r == MMSYSERR_NOERROR, "WAVE_FORMAT_QUERY 44100/16/2", r);
    f.wFormatTag = 0x7777;
    r = waveOutOpen(NULL, WAVE_MAPPER, &f, 0, 0, WAVE_FORMAT_QUERY);
    t_check(r == WAVERR_BADFORMAT, "WAVE_FORMAT_QUERY unknown tag", r);
    fill_fmt(&f, 44100, 2, 16);

    g_done_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    HWAVEOUT wo = NULL;
    r = waveOutOpen(&wo, WAVE_MAPPER, &f, (DWORD_PTR)wave_cb, 0, CALLBACK_FUNCTION);
    t_check(r == MMSYSERR_NOERROR && wo, "waveOutOpen CALLBACK_FUNCTION", r);
    t_check(g_open == 1, "WOM_OPEN once", g_open);

    static BYTE pcm[3][8820];                                  /* 3 x 50 ms of silence */
    WAVEHDR h[3];
    memset(h, 0, sizeof h);
    for (int i = 0; i < 3; i++) {
        h[i].lpData = (LPSTR)pcm[i];
        h[i].dwBufferLength = sizeof pcm[i];
    }
    r = waveOutWrite(wo, &h[0], sizeof h[0]);
    t_check(r == WAVERR_UNPREPARED, "waveOutWrite unprepared", r);
    int ok = 1;
    for (int i = 0; i < 3; i++) ok &= waveOutPrepareHeader(wo, &h[i], sizeof h[i]) == 0 && (h[i].dwFlags & WHDR_PREPARED);
    t_check(ok, "waveOutPrepareHeader x3", 0);
    DWORD t0 = GetTickCount();
    for (int i = 0; i < 3; i++) ok &= waveOutWrite(wo, &h[i], sizeof h[i]) == 0;
    t_check(ok, "waveOutWrite x3", 0);
    while (g_done < 3 && GetTickCount() - t0 < 3000) WaitForSingleObject(g_done_event, 500);
    DWORD el = GetTickCount() - t0;
    t_check(g_done == 3, "three WOM_DONE", g_done);
    t_check(el >= 60 && el < 2000, "playback took real time", el);
    ok = 1;
    for (int i = 0; i < 3; i++) ok &= (h[i].dwFlags & WHDR_DONE) && !(h[i].dwFlags & WHDR_INQUEUE);
    t_check(ok, "headers marked WHDR_DONE", 0);
    MMTIME mt;
    mt.wType = TIME_BYTES;
    r = waveOutGetPosition(wo, &mt, sizeof mt);
    t_check(r == 0 && mt.wType == TIME_BYTES && mt.u.cb > 0 && mt.u.cb <= 3 * 8820, "waveOutGetPosition bytes", mt.u.cb);

    /* a long buffer comes back at once on reset */
    static BYTE longpcm[44100 * 4 * 2];
    WAVEHDR lh;
    memset(&lh, 0, sizeof lh);
    lh.lpData = (LPSTR)longpcm;
    lh.dwBufferLength = sizeof longpcm;
    waveOutPrepareHeader(wo, &lh, sizeof lh);
    g_done = 0;
    waveOutWrite(wo, &lh, sizeof lh);
    Sleep(50);
    r = waveOutUnprepareHeader(wo, &lh, sizeof lh);
    t_check(r == WAVERR_STILLPLAYING, "unprepare while queued", r);
    t0 = GetTickCount();
    r = waveOutReset(wo);
    el = GetTickCount() - t0;
    t_check(r == 0 && (lh.dwFlags & WHDR_DONE) && g_done == 1, "waveOutReset returns the buffer", g_done);
    t_check(el < 1000, "waveOutReset is quick", el);
    mt.wType = TIME_SAMPLES;
    waveOutGetPosition(wo, &mt, sizeof mt);
    t_check(mt.wType == TIME_SAMPLES && mt.u.sample < 4410, "position restarts after reset", mt.u.sample);

    ok = waveOutUnprepareHeader(wo, &lh, sizeof lh) == 0;
    for (int i = 0; i < 3; i++) ok &= waveOutUnprepareHeader(wo, &h[i], sizeof h[i]) == 0 && !(h[i].dwFlags & WHDR_PREPARED);
    t_check(ok, "waveOutUnprepareHeader", 0);
    r = waveOutClose(wo);
    t_check(r == 0 && g_close == 1, "waveOutClose and WOM_CLOSE", r);
    r = waveOutClose(wo);
    t_check(r == MMSYSERR_INVALHANDLE, "waveOutClose twice", r);
    CloseHandle(g_done_event);
}

static void test_wavein(void)
{
    UINT n = waveInGetNumDevs();
    WAVEINCAPSW caps;
    MMRESULT r = waveInGetDevCapsW(0, &caps, sizeof caps);
    t_check(n ? r == 0 : r == MMSYSERR_BADDEVICEID, "waveIn device count matches caps", r);
    r = waveInGetDevCapsW(7, &caps, sizeof caps);
    t_check(r == MMSYSERR_BADDEVICEID, "waveInGetDevCapsW bad id", r);
}

/* ---------------- WASAPI ---------------- */

static void test_wasapi(void)
{
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    t_check(hr == S_OK, "CoInitializeEx MTA", (ULONG)hr);
    IMMDeviceEnumerator *en = NULL;
    hr = CoCreateInstance(&t_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &t_IID_IMMDeviceEnumerator, (void **)&en);
    t_check(hr == S_OK && en, "CoCreateInstance(MMDeviceEnumerator)", (ULONG)hr);
    if (!en) return;

    IMMDeviceCollection *col = NULL;
    UINT count = 0;
    hr = IMMDeviceEnumerator_EnumAudioEndpoints(en, eRender, DEVICE_STATE_ACTIVE, &col);
    if (col) IMMDeviceCollection_GetCount(col, &count);
    t_check(hr == S_OK && count >= 1, "EnumAudioEndpoints(eRender) >= 1", count);
    if (col) IMMDeviceCollection_Release(col);

    IMMDevice *dev = NULL;
    hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev);
    t_check(hr == S_OK && dev, "GetDefaultAudioEndpoint(eRender)", (ULONG)hr);
    if (!dev) return;
    LPWSTR id = NULL;
    hr = IMMDevice_GetId(dev, &id);
    t_check(hr == S_OK && id && w_prefix(id, L"{0.0.0.00000000}.{"), "IMMDevice_GetId render form", (ULONG)hr);
    IMMDevice *again = NULL;
    hr = IMMDeviceEnumerator_GetDevice(en, id, &again);
    t_check(hr == S_OK && again, "GetDevice(id)", (ULONG)hr);
    if (again) IMMDevice_Release(again);
    CoTaskMemFree(id);
    DWORD state = 0;
    IMMDevice_GetState(dev, &state);
    t_check(state == DEVICE_STATE_ACTIVE, "device state ACTIVE", state);
    IMMEndpoint *ep = NULL;
    EDataFlow flow = eAll;
    hr = IMMDevice_QueryInterface(dev, &t_IID_IMMEndpoint, (void **)&ep);
    if (ep) { IMMEndpoint_GetDataFlow(ep, &flow); IMMEndpoint_Release(ep); }
    t_check(hr == S_OK && flow == eRender, "IMMEndpoint data flow", flow);

    IPropertyStore *ps = NULL;
    hr = IMMDevice_OpenPropertyStore(dev, STGM_READ, &ps);
    PROPVARIANT pv;
    memset(&pv, 0, sizeof pv);
    if (ps) IPropertyStore_GetValue(ps, &t_PKEY_Device_FriendlyName, &pv);
    t_check(hr == S_OK && pv.vt == VT_LPWSTR && pv.pwszVal && pv.pwszVal[0], "PKEY_Device_FriendlyName", pv.vt);
    PropVariantClear(&pv);
    if (ps) IPropertyStore_Release(ps);

    IAudioClient *ac = NULL;
    hr = IMMDevice_Activate(dev, &t_IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&ac);
    t_check(hr == S_OK && ac, "Activate(IAudioClient)", (ULONG)hr);
    if (!ac) return;
    UINT32 frames = 0;
    hr = IAudioClient_GetBufferSize(ac, &frames);
    t_check(hr == AUDCLNT_E_NOT_INITIALIZED, "GetBufferSize before Initialize", (ULONG)hr);
    WAVEFORMATEX *mix = NULL;
    hr = IAudioClient_GetMixFormat(ac, &mix);
    WAVEFORMATEXTENSIBLE *mx = (WAVEFORMATEXTENSIBLE *)mix;
    t_check(hr == S_OK && mix && mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mix->wBitsPerSample == 32 &&
            IsEqualGUID(&mx->SubFormat, &t_sub_float), "mix format is float extensible", (ULONG)hr);
    REFERENCE_TIME def = 0, min = 0;
    hr = IAudioClient_GetDevicePeriod(ac, &def, &min);
    t_check(hr == S_OK && def > 0 && min > 0 && min <= def, "GetDevicePeriod", (ULONG)hr);
    WAVEFORMATEX *closest = (WAVEFORMATEX *)1;
    hr = IAudioClient_IsFormatSupported(ac, AUDCLNT_SHAREMODE_SHARED, mix, &closest);
    t_check(hr == S_OK && closest == NULL, "IsFormatSupported(mix)", (ULONG)hr);

    WAVEFORMATEX pcm;
    fill_fmt(&pcm, 44100, 2, 16);
    IAudioClient *bad = NULL;
    IMMDevice_Activate(dev, &t_IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&bad);
    hr = bad ? IAudioClient_Initialize(bad, AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, &pcm, NULL) : E_FAIL;
    t_check(hr == AUDCLNT_E_UNSUPPORTED_FORMAT, "Initialize 16-bit 44.1k without autoconvert", (ULONG)hr);
    if (bad) IAudioClient_Release(bad);

    hr = IAudioClient_Initialize(ac, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, mix, NULL);
    t_check(hr == S_OK, "Initialize shared event-driven", (ULONG)hr);
    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    hr = IAudioClient_SetEventHandle(ac, ev);
    t_check(hr == S_OK, "SetEventHandle", (ULONG)hr);
    hr = IAudioClient_GetBufferSize(ac, &frames);
    t_check(hr == S_OK && frames > 0, "GetBufferSize", (ULONG)hr);

    IAudioRenderClient *rc = NULL;
    hr = IAudioClient_GetService(ac, &t_IID_IAudioRenderClient, (void **)&rc);
    t_check(hr == S_OK && rc, "GetService(IAudioRenderClient)", (ULONG)hr);
    void *cc = NULL;
    hr = IAudioClient_GetService(ac, &t_IID_IAudioCaptureClient, &cc);
    t_check(hr == AUDCLNT_E_WRONG_ENDPOINT_TYPE, "GetService(IAudioCaptureClient) on render", (ULONG)hr);
    if (!rc) return;
    BYTE *data = NULL;
    hr = IAudioRenderClient_GetBuffer(rc, frames + 1, &data);
    t_check(hr == AUDCLNT_E_BUFFER_TOO_LARGE, "GetBuffer larger than the buffer", (ULONG)hr);
    hr = IAudioRenderClient_GetBuffer(rc, frames, &data);
    t_check(hr == S_OK && data, "GetBuffer whole buffer", (ULONG)hr);
    hr = IAudioRenderClient_ReleaseBuffer(rc, frames, AUDCLNT_BUFFERFLAGS_SILENT);
    t_check(hr == S_OK, "ReleaseBuffer silent", (ULONG)hr);
    UINT32 pad = 0;
    IAudioClient_GetCurrentPadding(ac, &pad);
    t_check(pad == frames, "padding is the whole buffer", pad);

    hr = IAudioClient_Start(ac);
    t_check(hr == S_OK, "Start", (ULONG)hr);
    hr = IAudioClient_Start(ac);
    t_check(hr == AUDCLNT_E_NOT_STOPPED, "Start twice", (ULONG)hr);
    int events = 0, writes_ok = 1;
    DWORD t0 = GetTickCount();
    for (int i = 0; i < 30; i++) {
        if (WaitForSingleObject(ev, 1000) != WAIT_OBJECT_0) break;
        events++;
        IAudioClient_GetCurrentPadding(ac, &pad);
        UINT32 room = frames - pad;
        if (room) {
            if (IAudioRenderClient_GetBuffer(rc, room, &data) != S_OK) writes_ok = 0;
            else {
                memset(data, 0, (SIZE_T)room * mix->nBlockAlign);
                if (IAudioRenderClient_ReleaseBuffer(rc, room, 0) != S_OK) writes_ok = 0;
            }
        }
    }
    DWORD el = GetTickCount() - t0;
    t_check(events == 30 && writes_ok, "30 buffer events while rendering", events);
    t_check(el >= 100 && el < 3000, "events follow the device period", el);

    IAudioClock *clk = NULL;
    hr = IAudioClient_GetService(ac, &t_IID_IAudioClock, (void **)&clk);
    UINT64 freq = 0, pos = 0;
    if (clk) { IAudioClock_GetFrequency(clk, &freq); IAudioClock_GetPosition(clk, &pos, NULL); }
    t_check(hr == S_OK && freq > 0 && pos > 0, "IAudioClock frequency and position", (ULONG)hr);
    if (clk) IAudioClock_Release(clk);

    hr = IAudioClient_Reset(ac);
    t_check(hr == AUDCLNT_E_NOT_STOPPED, "Reset while running", (ULONG)hr);
    hr = IAudioClient_Stop(ac);
    t_check(hr == S_OK, "Stop", (ULONG)hr);
    hr = IAudioClient_Stop(ac);
    t_check(hr == S_FALSE, "Stop twice is S_FALSE", (ULONG)hr);
    hr = IAudioClient_Reset(ac);
    IAudioClient_GetCurrentPadding(ac, &pad);
    t_check(hr == S_OK && pad == 0, "Reset empties the buffer", pad);

    ISimpleAudioVolume *sv = NULL;
    hr = IAudioClient_GetService(ac, &t_IID_ISimpleAudioVolume, (void **)&sv);
    float v = 0.0f;
    if (sv) { ISimpleAudioVolume_SetMasterVolume(sv, 0.5f, NULL); ISimpleAudioVolume_GetMasterVolume(sv, &v); }
    t_check(hr == S_OK && v == 0.5f, "ISimpleAudioVolume", (ULONG)hr);
    if (sv) { ISimpleAudioVolume_SetMasterVolume(sv, 1.0f, NULL); ISimpleAudioVolume_Release(sv); }

    IAudioRenderClient_Release(rc);
    IAudioClient_Release(ac);
    CloseHandle(ev);

    /* any PCM format with AUTOCONVERTPCM */
    ac = NULL;
    IMMDevice_Activate(dev, &t_IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&ac);
    hr = ac ? IAudioClient_Initialize(ac, AUDCLNT_SHAREMODE_SHARED,
                                      AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                      1000000, 0, &pcm, NULL) : E_FAIL;
    t_check(hr == S_OK, "Initialize 16-bit 44.1k with AUTOCONVERTPCM", (ULONG)hr);
    if (ac) IAudioClient_Release(ac);

    CoTaskMemFree(mix);
    IMMDevice_Release(dev);
    IMMDeviceEnumerator_Release(en);
    CoUninitialize();
}

/* ---------------- msacm32 ---------------- */

static void test_acm(void)
{
    WAVEFORMATEX s16, u8;
    fill_fmt(&s16, 48000, 2, 16);
    fill_fmt(&u8, 48000, 1, 8);
    HACMSTREAM st = NULL;
    MMRESULT r = acmStreamOpen(&st, NULL, &s16, &u8, NULL, 0, 0, 0);
    t_check(r == 0 && st, "acmStreamOpen PCM 16-bit stereo -> 8-bit mono", r);
    if (!st) return;
    DWORD out = 0;
    r = acmStreamSize(st, 400, &out, ACM_STREAMSIZEF_SOURCE);
    t_check(r == 0 && out == 100, "acmStreamSize", out);
    short in[6] = { 8192, 8192, -8192, -8192, 0, 0 };
    BYTE res[3] = { 0 };
    ACMSTREAMHEADER h;
    memset(&h, 0, sizeof h);
    h.cbStruct = sizeof h;
    h.pbSrc = (LPBYTE)in;
    h.cbSrcLength = sizeof in;
    h.pbDst = res;
    h.cbDstLength = sizeof res;
    r = acmStreamPrepareHeader(st, &h, 0);
    t_check(r == 0, "acmStreamPrepareHeader", r);
    r = acmStreamConvert(st, &h, 0);
    t_check(r == 0 && h.cbDstLengthUsed == 3 && res[0] == 192 && res[1] == 64 && res[2] == 128,
            "acmStreamConvert values", res[0] << 16 | res[1] << 8 | res[2]);
    acmStreamUnprepareHeader(st, &h, 0);
    acmStreamClose(st, 0);
}

void start(void)
{
    test_waveout();
    test_wavein();
    test_wasapi();
    test_acm();
    t_out(t_failures ? "audio_basic: FAILED\n" : "audio_basic: all passed\n");
    ExitProcess(t_failures != 0);
}

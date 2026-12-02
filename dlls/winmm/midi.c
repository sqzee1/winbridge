/* midi.c - MIDI with no devices (phase 10). Chromium's Web MIDI imports
 * these and only counts devices; every open is refused.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wb/minidll.h"

#define MMSYSERR_BADDEVICEID  2
#define MMSYSERR_INVALHANDLE  5

typedef void *HMIDIIN, *HMIDIOUT;
typedef ULONG_PTR UINT_PTR;

UINT midiInGetNumDevs(void)  { return 0; }
UINT midiOutGetNumDevs(void) { return 0; }

UINT midiInGetDevCapsW(UINT_PTR id, void *caps, UINT size)  { (void)id; (void)caps; (void)size; return MMSYSERR_BADDEVICEID; }
UINT midiOutGetDevCapsW(UINT_PTR id, void *caps, UINT size) { (void)id; (void)caps; (void)size; return MMSYSERR_BADDEVICEID; }

UINT midiInOpen(HMIDIIN *h, UINT id, DWORD_PTR cb, DWORD_PTR inst, DWORD flags)
{
    (void)id; (void)cb; (void)inst; (void)flags;
    if (h) *h = NULL;
    return MMSYSERR_BADDEVICEID;
}

UINT midiOutOpen(HMIDIOUT *h, UINT id, DWORD_PTR cb, DWORD_PTR inst, DWORD flags)
{
    (void)id; (void)cb; (void)inst; (void)flags;
    if (h) *h = NULL;
    return MMSYSERR_BADDEVICEID;
}

UINT midiInClose(HMIDIIN h)                               { (void)h; return MMSYSERR_INVALHANDLE; }
UINT midiInStart(HMIDIIN h)                               { (void)h; return MMSYSERR_INVALHANDLE; }
UINT midiInReset(HMIDIIN h)                               { (void)h; return MMSYSERR_INVALHANDLE; }
UINT midiInAddBuffer(HMIDIIN h, void *hdr, UINT n)        { (void)h; (void)hdr; (void)n; return MMSYSERR_INVALHANDLE; }
UINT midiInPrepareHeader(HMIDIIN h, void *hdr, UINT n)    { (void)h; (void)hdr; (void)n; return MMSYSERR_INVALHANDLE; }
UINT midiInUnprepareHeader(HMIDIIN h, void *hdr, UINT n)  { (void)h; (void)hdr; (void)n; return MMSYSERR_INVALHANDLE; }
UINT midiOutClose(HMIDIOUT h)                             { (void)h; return MMSYSERR_INVALHANDLE; }
UINT midiOutReset(HMIDIOUT h)                             { (void)h; return MMSYSERR_INVALHANDLE; }
UINT midiOutShortMsg(HMIDIOUT h, DWORD msg)               { (void)h; (void)msg; return MMSYSERR_INVALHANDLE; }
UINT midiOutLongMsg(HMIDIOUT h, void *hdr, UINT n)        { (void)h; (void)hdr; (void)n; return MMSYSERR_INVALHANDLE; }
UINT midiOutPrepareHeader(HMIDIOUT h, void *hdr, UINT n)  { (void)h; (void)hdr; (void)n; return MMSYSERR_INVALHANDLE; }
UINT midiOutUnprepareHeader(HMIDIOUT h, void *hdr, UINT n){ (void)h; (void)hdr; (void)n; return MMSYSERR_INVALHANDLE; }

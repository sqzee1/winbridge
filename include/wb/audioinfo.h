/* audioinfo.h - sound through NtWbUnixCall(WB_UNIX_AUDIO) (phase 8f).
 *
 * The host side (src/wbcore/audio.c) plays and records through the
 * PulseAudio protocol (libpulse-simple.so.0 loaded with dlopen), which both
 * PipeWire (pipewire-pulse) and WSLg serve. When no server answers, or with
 * WB_AUDIO=null, a null device consumes and produces silence at the real
 * rate, so programs that pace themselves on the device keep working.
 *
 * A stream is a host pointer carried as a 64-bit handle. WRITE and READ
 * block until the device takes or gives the data; callers run them on a
 * worker thread of their own (winmm, mmdevapi).
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef WB_AUDIOINFO_H
#define WB_AUDIOINFO_H

#include <stdint.h>

#define WB_UNIX_AUDIO 8

enum {
    WB_AUDIO_PROBE = 1,         /* wb_audio_probe */
    WB_AUDIO_OPEN,              /* wb_audio_stream: capture, rate, channels, format, buffer_frames -> handle, backend */
    WB_AUDIO_WRITE,             /* wb_audio_io: data, bytes (blocks until taken) */
    WB_AUDIO_READ,              /* wb_audio_io: data, bytes (blocks until filled) */
    WB_AUDIO_DELAY,             /* wb_audio_io: -> usec still queued before the speaker (or since the microphone) */
    WB_AUDIO_DRAIN,             /* wb_audio_io: waits until everything written was played */
    WB_AUDIO_FLUSH,             /* wb_audio_io: drops what was written and not played */
    WB_AUDIO_CLOSE,             /* wb_audio_io */
};

enum { WB_AUDIO_NULL = 0, WB_AUDIO_PULSE = 1 };

/* sample formats; byte order is always little endian */
enum { WB_AFMT_U8 = 0, WB_AFMT_S16, WB_AFMT_S24, WB_AFMT_S32, WB_AFMT_F32 };

typedef struct {
    uint32_t backend;           /* WB_AUDIO_NULL or WB_AUDIO_PULSE */
    uint32_t out_rate;          /* the server's default output: what a mixer would run at */
    uint32_t out_channels;
    uint32_t in_rate;
    uint32_t in_channels;
    char     out_name[64];      /* UTF-8 description of the default sink / source */
    char     in_name[64];
} wb_audio_probe;

typedef struct {
    uint64_t handle;
    uint32_t capture;           /* 0 = playback, 1 = capture */
    uint32_t rate;
    uint32_t channels;
    uint32_t format;            /* WB_AFMT_* */
    uint32_t buffer_frames;     /* how much the device may hold queued */
    uint32_t backend;           /* out: WB_AUDIO_* actually used */
} wb_audio_stream;

typedef struct {
    uint64_t handle;
    void    *data;
    uint32_t bytes;
    uint32_t pad;
    uint64_t usec;              /* DELAY */
} wb_audio_io;

#endif

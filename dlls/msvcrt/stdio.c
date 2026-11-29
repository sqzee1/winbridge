/* stdio.c - streams on top of low-level file descriptors.
 *
 * Text mode is the msvcrt default: "\n" is written as "\r\n" and "\r\n"
 * reads back as "\n", unless the fd is switched with _setmode(_O_BINARY)
 * or _fmode says binary. stdout is line buffered, stderr unbuffered.
 *
 * Phase 4 covers the standard streams; fopen and friends need file
 * creation in the NT layer (phase 5).
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "crt.h"

#define O_TEXT   0x4000
#define O_BINARY 0x8000
#define BUFSZ    4096
#define MAX_FD   64

extern int _fmode;

FILE _iob[CRT_NSTREAM];
CRT FILE *__iob_func(void) { return _iob; }

/* ---------------- file descriptors ---------------- */

static struct { HANDLE h; int open; int text; } fds[MAX_FD];
static int fds_ready;

static void fds_init(void)
{
    if (fds_ready) return;
    static const DWORD std[3] = { STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE };
    for (int i = 0; i < 3; i++) {
        fds[i].h = GetStdHandle(std[i]);
        fds[i].open = 1;
        fds[i].text = !(_fmode & O_BINARY);
    }
    fds_ready = 1;
}

HANDLE crt_fd_handle(int fd)
{
    fds_init();
    return (fd >= 0 && fd < MAX_FD && fds[fd].open) ? fds[fd].h : INVALID_HANDLE_VALUE;
}

CRT intptr_t _get_osfhandle(int fd)
{
    HANDLE h = crt_fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE) crt_set_errno(EBADF);
    return (intptr_t)h;
}

CRT int _open_osfhandle(intptr_t h, int flags)
{
    fds_init();
    for (int i = 3; i < MAX_FD; i++) {
        if (!fds[i].open) {
            fds[i].h = (HANDLE)h;
            fds[i].open = 1;
            fds[i].text = (flags & O_BINARY) ? 0 : (flags & O_TEXT) ? 1 : !(_fmode & O_BINARY);
            return i;
        }
    }
    crt_set_errno(EMFILE);
    return -1;
}

CRT int _setmode(int fd, int mode)
{
    if (crt_fd_handle(fd) == INVALID_HANDLE_VALUE) { crt_set_errno(EBADF); return -1; }
    int old = fds[fd].text ? O_TEXT : O_BINARY;
    if (mode & O_BINARY) fds[fd].text = 0;
    else if (mode & O_TEXT) fds[fd].text = 1;
    return old;
}

CRT int _isatty(int fd)
{
    /* no console object yet: report std streams as character devices */
    return crt_fd_handle(fd) != INVALID_HANDLE_VALUE && fd < 3;
}

static int raw_write(HANDLE h, const char *p, size_t n)
{
    while (n) {
        DWORD chunk = n > 0x40000000 ? 0x40000000 : (DWORD)n, w = 0;
        if (!WriteFile(h, p, chunk, &w, NULL)) return -1;
        p += w;
        n -= w;
    }
    return 0;
}

CRT int _write(int fd, const void *buf, unsigned n)
{
    HANDLE h = crt_fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE) { crt_set_errno(EBADF); return -1; }
    const char *p = buf;
    if (!fds[fd].text) return raw_write(h, p, n) ? (crt_set_errno(ENOSPC), -1) : (int)n;

    char tmp[1024];                                  /* LF -> CRLF */
    size_t t = 0;
    for (unsigned i = 0; i < n; i++) {
        if (p[i] == '\n') tmp[t++] = '\r';
        tmp[t++] = p[i];
        if (t >= sizeof tmp - 2) { if (raw_write(h, tmp, t)) return -1; t = 0; }
    }
    if (t && raw_write(h, tmp, t)) return -1;
    return (int)n;
}

CRT int _read(int fd, void *buf, unsigned n)
{
    HANDLE h = crt_fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE) { crt_set_errno(EBADF); return -1; }
    DWORD got = 0;
    if (!ReadFile(h, buf, n, &got, NULL)) return -1;
    if (!fds[fd].text) return (int)got;
    char *p = buf;                                   /* CRLF -> LF */
    DWORD o = 0;
    for (DWORD i = 0; i < got; i++) {
        if (p[i] == '\r' && i + 1 < got && p[i + 1] == '\n') continue;
        p[o++] = p[i];
    }
    return (int)o;
}

CRT int _close(int fd)
{
    HANDLE h = crt_fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE) { crt_set_errno(EBADF); return -1; }
    fds[fd].open = 0;
    if (fd > 2) CloseHandle(h);
    return 0;
}

/* ---------------- streams ---------------- */

static struct { char buf[BUFSZ]; size_t len; int ungot; } sbuf[CRT_NSTREAM];
static int streams_ready;

static void streams_init(void)
{
    if (streams_ready) return;
    fds_init();
    _iob[0]._file = 0; _iob[0]._flag = _IOREAD;
    _iob[1]._file = 1; _iob[1]._flag = _IOWRT;
    _iob[2]._file = 2; _iob[2]._flag = _IOWRT;
    for (int i = 0; i < CRT_NSTREAM; i++) sbuf[i].ungot = -1;
    streams_ready = 1;
}

static int idx(FILE *f) { return (int)(f - _iob); }
static int valid(FILE *f) { streams_init(); return f >= _iob && f < _iob + CRT_NSTREAM && f->_flag; }

static int flush_locked(FILE *f)
{
    int i = idx(f);
    if (!sbuf[i].len) return 0;
    int r = _write(f->_file, sbuf[i].buf, (unsigned)sbuf[i].len);
    sbuf[i].len = 0;
    if (r < 0) { f->_flag |= _IOERR; return EOF; }
    return 0;
}

CRT int fflush(FILE *f)
{
    if (!f) { crt_flush_all(); return 0; }
    if (!valid(f)) return EOF;
    crt_lock(LOCK_STREAMS);
    int r = flush_locked(f);
    crt_unlock(LOCK_STREAMS);
    return r;
}

void crt_flush_all(void)
{
    if (!streams_ready) return;
    crt_lock(LOCK_STREAMS);
    for (int i = 0; i < CRT_NSTREAM; i++) if (_iob[i]._flag & _IOWRT) flush_locked(&_iob[i]);
    crt_unlock(LOCK_STREAMS);
}

CRT int _flushall(void) { crt_flush_all(); return CRT_NSTREAM; }

CRT size_t fwrite(const void *p, size_t sz, size_t n, FILE *f)
{
    if (!valid(f) || !(f->_flag & (_IOWRT | _IORW))) { crt_set_errno(EBADF); return 0; }
    size_t total = sz * n;
    if (!total) return 0;
    const char *s = p;
    int i = idx(f);
    crt_lock(LOCK_STREAMS);
    for (size_t k = 0; k < total; k++) {
        sbuf[i].buf[sbuf[i].len++] = s[k];
        if (sbuf[i].len == BUFSZ || (s[k] == '\n' && f == &_iob[1])) flush_locked(f);
    }
    if (f == &_iob[2]) flush_locked(f);              /* stderr: unbuffered */
    crt_unlock(LOCK_STREAMS);
    return (f->_flag & _IOERR) ? 0 : n;
}

CRT int fputc(int c, FILE *f)
{
    char ch = (char)c;
    return fwrite(&ch, 1, 1, f) == 1 ? (unsigned char)c : EOF;
}

CRT int putc(int c, FILE *f) { return fputc(c, f); }
CRT int putchar(int c)       { return fputc(c, &_iob[1]); }
CRT int _fputchar(int c)     { return putchar(c); }

CRT int fputs(const char *s, FILE *f)
{
    size_t n = strlen(s);
    return fwrite(s, 1, n, f) == n ? 0 : EOF;
}

CRT int puts(const char *s)
{
    if (fputs(s, &_iob[1]) == EOF) return EOF;
    return fputc('\n', &_iob[1]) == EOF ? EOF : 0;
}

CRT int fgetc(FILE *f)
{
    if (!valid(f) || !(f->_flag & (_IOREAD | _IORW))) return EOF;
    int i = idx(f);
    if (sbuf[i].ungot >= 0) { int c = sbuf[i].ungot; sbuf[i].ungot = -1; return c; }
    if (f == &_iob[0]) fflush(&_iob[1]);             /* prompts appear before reading */
    unsigned char c;
    int r = _read(f->_file, &c, 1);
    if (r <= 0) { f->_flag |= r == 0 ? _IOEOF : _IOERR; return EOF; }
    return c;
}

CRT int getc(FILE *f)  { return fgetc(f); }
CRT int getchar(void)  { return fgetc(&_iob[0]); }

CRT int ungetc(int c, FILE *f)
{
    if (c == EOF || !valid(f)) return EOF;
    sbuf[idx(f)].ungot = (unsigned char)c;
    f->_flag &= ~_IOEOF;
    return (unsigned char)c;
}

CRT char *fgets(char *s, int n, FILE *f)
{
    int i = 0;
    while (i < n - 1) {
        int c = fgetc(f);
        if (c == EOF) break;
        s[i++] = (char)c;
        if (c == '\n') break;
    }
    if (!i) return NULL;
    s[i] = 0;
    return s;
}

CRT size_t fread(void *p, size_t sz, size_t n, FILE *f)
{
    size_t total = sz * n, got = 0;
    char *d = p;
    while (got < total) {
        int c = fgetc(f);
        if (c == EOF) break;
        d[got++] = (char)c;
    }
    return sz ? got / sz : 0;
}

CRT int feof(FILE *f)      { return valid(f) && (f->_flag & _IOEOF); }
CRT int ferror(FILE *f)    { return valid(f) && (f->_flag & _IOERR); }
CRT void clearerr(FILE *f) { if (valid(f)) f->_flag &= ~(_IOEOF | _IOERR); }
CRT int _fileno(FILE *f)   { return valid(f) ? f->_file : -1; }
CRT int setvbuf(FILE *f, char *buf, int mode, size_t size) { (void)f; (void)buf; (void)mode; (void)size; return 0; }

CRT int fclose(FILE *f)
{
    if (!valid(f)) return EOF;
    fflush(f);
    if (idx(f) > 2) { _close(f->_file); f->_flag = 0; }
    return 0;
}

CRT FILE *fopen(const char *name, const char *mode)
{
    (void)name; (void)mode;
    crt_set_errno(ENOENT);                           /* files by path: phase 5 */
    return NULL;
}

/* ---------------- errors ---------------- */

static const char *const errlist[] = {
    "No error", "Operation not permitted", "No such file or directory", "No such process",
    "Interrupted function call", "Input/output error", "No such device or address",
    "Arg list too long", "Exec format error", "Bad file descriptor", "No child processes",
    "Resource temporarily unavailable", "Not enough space", "Permission denied", "Bad address",
    "Unknown error", "Resource device", "File exists", "Improper link", "No such device",
    "Not a directory", "Is a directory", "Invalid argument", "Too many open files in system",
    "Too many open files", "Inappropriate I/O control operation", "Unknown error", "File too large",
    "No space left on device", "Invalid seek", "Read-only file system", "Too many links",
    "Broken pipe", "Domain error", "Result too large", "Unknown error", "Resource deadlock avoided",
    "Unknown error", "Filename too long", "No locks available", "Function not implemented",
    "Directory not empty", "Illegal byte sequence",
};

CRT char *strerror(int e)
{
    if (e < 0 || e >= (int)(sizeof errlist / sizeof *errlist)) return (char *)"Unknown error";
    return (char *)errlist[e];
}

CRT void perror(const char *s)
{
    fflush(&_iob[1]);
    if (s && *s) { fputs(s, &_iob[2]); fputs(": ", &_iob[2]); }
    fputs(strerror(crt_td()->err), &_iob[2]);
    fputc('\n', &_iob[2]);
}

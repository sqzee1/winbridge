/* stdio.c - low-level I/O (file descriptors) and buffered streams.
 *
 * Text mode is the msvcrt default: "\n" is written as "\r\n" and "\r\n"
 * reads back as "\n", unless the fd is opened/switched to binary or
 * _fmode says binary. stdout is line buffered, stderr unbuffered, files
 * fully buffered (4 KiB).
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "crt.h"

#define O_RDONLY 0x0000
#define O_WRONLY 0x0001
#define O_RDWR   0x0002
#define O_APPEND 0x0008
#define O_CREAT  0x0100
#define O_TRUNC  0x0200
#define O_EXCL   0x0400
#define O_TEXT   0x4000
#define O_BINARY 0x8000
#define BUFSZ    4096
#define MAX_FD   64

extern int _fmode;

FILE _iob[CRT_NSTREAM];
CRT FILE *__iob_func(void) { return _iob; }

/* ---------------- errors ---------------- */

int crt_dosmaperr(DWORD err)
{
    int e;
    switch (err) {
    case 2: case 3: case 15: case 18: case 53: case 67: case 123: case 161: case 267: e = ENOENT; break;
    case 4:   e = EMFILE; break;
    case 5: case 19: case 32: case 33: case 145: e = EACCES; break;
    case 6:   e = EBADF; break;
    case 8: case 14: e = ENOMEM; break;
    case 17:  e = 18 /* EXDEV */; break;
    case 80: case 183: e = 17 /* EEXIST */; break;
    case 112: e = ENOSPC; break;
    case 109: e = 32 /* EPIPE */; break;
    default:  e = EINVAL; break;
    }
    crt_set_errno(e);
    crt_td()->doserr = err;
    return -1;
}

/* ---------------- file descriptors ---------------- */

static struct { HANDLE h; int open, text, append; } fds[MAX_FD];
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

static int alloc_fd(HANDLE h, int flags)
{
    fds_init();
    crt_lock(LOCK_STREAMS);
    for (int i = 3; i < MAX_FD; i++) {
        if (!fds[i].open) {
            fds[i].h = h;
            fds[i].open = 1;
            fds[i].text = (flags & O_BINARY) ? 0 : (flags & O_TEXT) ? 1 : !(_fmode & O_BINARY);
            fds[i].append = (flags & O_APPEND) != 0;
            crt_unlock(LOCK_STREAMS);
            return i;
        }
    }
    crt_unlock(LOCK_STREAMS);
    crt_set_errno(EMFILE);
    return -1;
}

CRT intptr_t _get_osfhandle(int fd)
{
    HANDLE h = crt_fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE) crt_set_errno(EBADF);
    return (intptr_t)h;
}

CRT int _open_osfhandle(intptr_t h, int flags) { return alloc_fd((HANDLE)h, flags); }

CRT int _open(const char *path, int flags, ...)
{
    DWORD access = (flags & O_RDWR) ? (GENERIC_READ | GENERIC_WRITE) : (flags & O_WRONLY) ? GENERIC_WRITE : GENERIC_READ;
    DWORD disp;
    if ((flags & O_CREAT) && (flags & O_EXCL)) disp = 1;          /* CREATE_NEW */
    else if ((flags & O_CREAT) && (flags & O_TRUNC)) disp = 2;    /* CREATE_ALWAYS */
    else if (flags & O_CREAT) disp = 4;                           /* OPEN_ALWAYS */
    else if (flags & O_TRUNC) disp = 5;                           /* TRUNCATE_EXISTING */
    else disp = 3;                                                /* OPEN_EXISTING */
    HANDLE h = CreateFileA(path, access, 3, NULL, disp, 0x80, NULL);
    if (h == INVALID_HANDLE_VALUE) return crt_dosmaperr(GetLastError());
    int fd = alloc_fd(h, flags);
    if (fd < 0) CloseHandle(h);
    return fd;
}

CRT int _creat(const char *path, int mode) { (void)mode; return _open(path, O_CREAT | O_TRUNC | O_RDWR); }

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
    HANDLE h = crt_fd_handle(fd);
    return h != INVALID_HANDLE_VALUE && GetFileType(h) == 2;     /* FILE_TYPE_CHAR */
}

CRT int64_t _lseeki64(int fd, int64_t off, int whence)
{
    HANDLE h = crt_fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE) { crt_set_errno(EBADF); return -1; }
    LARGE_INTEGER d, n;
    d.QuadPart = off;
    if (!SetFilePointerEx(h, d, &n, (DWORD)whence)) return crt_dosmaperr(GetLastError());
    return n.QuadPart;
}

CRT long _lseek(int fd, long off, int whence)
{
    int64_t r = _lseeki64(fd, off, whence);
    if (r > 0x7FFFFFFF) { crt_set_errno(EINVAL); return -1; }
    return (long)r;
}

CRT long    _tell(int fd)    { return _lseek(fd, 0, 1); }
CRT int64_t _telli64(int fd) { return _lseeki64(fd, 0, 1); }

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
    if (fds[fd].append) _lseeki64(fd, 0, 2);
    const char *p = buf;
    if (!fds[fd].text) return raw_write(h, p, n) ? crt_dosmaperr(GetLastError()) : (int)n;

    char tmp[1024];                                  /* LF -> CRLF */
    size_t t = 0;
    for (unsigned i = 0; i < n; i++) {
        if (p[i] == '\n') tmp[t++] = '\r';
        tmp[t++] = p[i];
        if (t >= sizeof tmp - 2) { if (raw_write(h, tmp, t)) return crt_dosmaperr(GetLastError()); t = 0; }
    }
    if (t && raw_write(h, tmp, t)) return crt_dosmaperr(GetLastError());
    return (int)n;
}

CRT int _read(int fd, void *buf, unsigned n)
{
    HANDLE h = crt_fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE) { crt_set_errno(EBADF); return -1; }
    DWORD got = 0;
    if (!ReadFile(h, buf, n, &got, NULL)) {
        DWORD e = GetLastError();
        if (e == 109) return 0;                       /* ERROR_BROKEN_PIPE = end of pipe input */
        return crt_dosmaperr(e);
    }
    if (!fds[fd].text) return (int)got;
    char *p = buf;                                   /* CRLF -> LF, ^Z ends text input */
    DWORD o = 0;
    for (DWORD i = 0; i < got; i++) {
        if (p[i] == '\r' && i + 1 < got && p[i + 1] == '\n') continue;
        if (p[i] == 0x1A) break;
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

CRT int _commit(int fd) { (void)fd; return 0; }

/* ---------------- streams ---------------- */

typedef struct {
    char   buf[BUFSZ];
    size_t wlen;              /* buffered output */
    size_t rpos, rlen;        /* buffered input */
    int    ungot;
} sbuf_t;

static sbuf_t sbuf[CRT_NSTREAM];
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
    sbuf_t *b = &sbuf[idx(f)];
    if (b->rlen) {                                   /* drop read-ahead: put the file pointer back */
        if (b->rlen > b->rpos) _lseeki64(f->_file, -(int64_t)(b->rlen - b->rpos), 1);
        b->rpos = b->rlen = 0;
    }
    if (!b->wlen) return 0;
    int r = _write(f->_file, b->buf, (unsigned)b->wlen);
    b->wlen = 0;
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
    for (int i = 0; i < CRT_NSTREAM; i++) if (_iob[i]._flag && sbuf[i].wlen) flush_locked(&_iob[i]);
    crt_unlock(LOCK_STREAMS);
}

CRT int _flushall(void) { crt_flush_all(); return CRT_NSTREAM; }

CRT size_t fwrite(const void *p, size_t sz, size_t n, FILE *f)
{
    if (!valid(f) || !(f->_flag & (_IOWRT | _IORW))) { crt_set_errno(EBADF); return 0; }
    size_t total = sz * n;
    if (!total) return 0;
    const char *s = p;
    sbuf_t *b = &sbuf[idx(f)];
    crt_lock(LOCK_STREAMS);
    if (b->rlen) flush_locked(f);                    /* switching from reading to writing */
    for (size_t k = 0; k < total; k++) {
        b->buf[b->wlen++] = s[k];
        if (b->wlen == BUFSZ || (s[k] == '\n' && f == &_iob[1])) flush_locked(f);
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
    sbuf_t *b = &sbuf[idx(f)];
    if (b->ungot >= 0) { int c = b->ungot; b->ungot = -1; return c; }
    if (b->rpos < b->rlen) return (unsigned char)b->buf[b->rpos++];
    if (f == &_iob[0]) fflush(&_iob[1]);             /* prompts appear before reading */
    crt_lock(LOCK_STREAMS);
    if (b->wlen) flush_locked(f);
    crt_unlock(LOCK_STREAMS);
    int r = _read(f->_file, b->buf, f == &_iob[0] ? 1 : BUFSZ);   /* stdin: no read-ahead past the line */
    if (r <= 0) { f->_flag |= r == 0 ? _IOEOF : _IOERR; return EOF; }
    b->rlen = (size_t)r;
    b->rpos = 1;
    return (unsigned char)b->buf[0];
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
CRT void setbuf(FILE *f, char *buf) { (void)f; (void)buf; }

CRT int _fseeki64(FILE *f, int64_t off, int whence)
{
    if (!valid(f)) { crt_set_errno(EINVAL); return -1; }
    crt_lock(LOCK_STREAMS);
    flush_locked(f);
    sbuf[idx(f)].ungot = -1;
    crt_unlock(LOCK_STREAMS);
    f->_flag &= ~_IOEOF;
    return _lseeki64(f->_file, off, whence) < 0 ? -1 : 0;
}

CRT int fseek(FILE *f, long off, int whence) { return _fseeki64(f, off, whence); }

CRT int64_t _ftelli64(FILE *f)
{
    if (!valid(f)) { crt_set_errno(EINVAL); return -1; }
    sbuf_t *b = &sbuf[idx(f)];
    int64_t pos = _lseeki64(f->_file, 0, 1);
    if (pos < 0) return -1;
    return pos - (int64_t)(b->rlen - b->rpos) + (int64_t)b->wlen - (b->ungot >= 0);
}

CRT long ftell(FILE *f)            { return (long)_ftelli64(f); }
CRT void rewind(FILE *f)           { _fseeki64(f, 0, 0); clearerr(f); }
CRT int fgetpos(FILE *f, int64_t *pos) { *pos = _ftelli64(f); return *pos < 0 ? -1 : 0; }
CRT int fsetpos(FILE *f, const int64_t *pos) { return _fseeki64(f, *pos, 0); }

CRT FILE *_fdopen(int fd, const char *mode)
{
    streams_init();
    if (crt_fd_handle(fd) == INVALID_HANDLE_VALUE) { crt_set_errno(EBADF); return NULL; }
    crt_lock(LOCK_STREAMS);
    for (int i = 3; i < CRT_NSTREAM; i++) {
        if (!_iob[i]._flag) {
            FILE *f = &_iob[i];
            memset(f, 0, sizeof *f);
            f->_file = fd;
            f->_flag = strchr(mode, '+') ? _IORW : (mode[0] == 'r' ? _IOREAD : _IOWRT);
            sbuf[i].wlen = sbuf[i].rpos = sbuf[i].rlen = 0;
            sbuf[i].ungot = -1;
            crt_unlock(LOCK_STREAMS);
            return f;
        }
    }
    crt_unlock(LOCK_STREAMS);
    crt_set_errno(EMFILE);
    return NULL;
}

CRT FILE *fopen(const char *name, const char *mode)
{
    int flags;
    switch (mode[0]) {
    case 'r': flags = O_RDONLY; break;
    case 'w': flags = O_WRONLY | O_CREAT | O_TRUNC; break;
    case 'a': flags = O_WRONLY | O_CREAT | O_APPEND; break;
    default:  crt_set_errno(EINVAL); return NULL;
    }
    for (const char *m = mode + 1; *m; m++) {
        if (*m == '+') flags = (flags & ~(O_WRONLY | O_RDONLY)) | O_RDWR;
        else if (*m == 'b') flags |= O_BINARY;
        else if (*m == 't') flags |= O_TEXT;
        else if (*m == 'x') flags |= O_EXCL;
    }
    int fd = _open(name, flags);
    if (fd < 0) return NULL;
    FILE *f = _fdopen(fd, mode);
    if (!f) _close(fd);
    return f;
}

CRT int fclose(FILE *f)
{
    if (!valid(f)) return EOF;
    int r = fflush(f);
    if (idx(f) > 2) {
        _close(f->_file);
        f->_flag = 0;
    }
    return r;
}

CRT FILE *freopen(const char *name, const char *mode, FILE *f)
{
    if (!valid(f)) return NULL;
    fflush(f);
    int fd = f->_file;
    if (fd > 2) _close(fd);
    FILE *n = fopen(name, mode);
    if (!n) return NULL;
    if (n != f) {                                    /* move the new stream into the old slot */
        f->_file = n->_file;
        f->_flag = n->_flag;
        n->_flag = 0;
        if (fd <= 2) {                               /* redirecting a std stream: keep its fd number */
            fds[fd] = fds[f->_file];
            fds[f->_file].open = 0;
            f->_file = fd;
        }
    }
    return f;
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

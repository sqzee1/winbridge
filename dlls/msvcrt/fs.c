/* fs.c - file system routines: stat family, access, remove/rename,
 * directories, _findfirst family.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "crt.h"

#define S_IFDIR  0x4000
#define S_IFCHR  0x2000
#define S_IFIFO  0x1000
#define S_IFREG  0x8000
#define S_IREAD  0x0100
#define S_IWRITE 0x0080
#define S_IEXEC  0x0040

typedef struct { DWORD lo, hi; } ft_t;
typedef struct {
    DWORD attrs;
    ft_t  create, access, write;
    DWORD size_hi, size_lo;
} attr_data;

static int64_t ft_to_time(const ft_t *f)
{
    int64_t t = (int64_t)(((uint64_t)f->hi << 32) | f->lo);
    return t ? (t - 116444736000000000LL) / 10000000 : 0;
}

typedef struct {
    unsigned dev, mode, nlink;
    int64_t size, atime, mtime, ctime;
} stat_info;

static int ends_with_i(const char *s, const char *ext)
{
    size_t n = strlen(s), m = strlen(ext);
    if (n < m) return 0;
    for (size_t i = 0; i < m; i++) {
        char a = s[n - m + i], b = ext[i];
        if (a >= 'A' && a <= 'Z') a += 32;
        if (a != b) return 0;
    }
    return 1;
}

static unsigned mode_from(DWORD attrs, const char *name)
{
    unsigned m = (attrs & 0x10) ? (S_IFDIR | S_IEXEC) : S_IFREG;
    m |= S_IREAD;
    if (!(attrs & 0x1)) m |= S_IWRITE;
    if (name && !(attrs & 0x10) && (ends_with_i(name, ".exe") || ends_with_i(name, ".bat") ||
                                    ends_with_i(name, ".cmd") || ends_with_i(name, ".com")))
        m |= S_IEXEC;
    return m | ((m & 0700) >> 3) | ((m & 0700) >> 6);    /* replicate to group/other, like msvcrt */
}

static int stat_path(const char *path, stat_info *si)
{
    attr_data d;
    if (!GetFileAttributesExA(path, 0, &d)) return crt_dosmaperr(GetLastError());
    memset(si, 0, sizeof *si);
    char drive = path[0] && path[1] == ':' ? path[0] : 'C';
    if (drive >= 'a' && drive <= 'z') drive -= 32;
    si->dev = (unsigned)(drive - 'A');
    si->mode = mode_from(d.attrs, path);
    si->nlink = 1;
    si->size = (int64_t)(((uint64_t)d.size_hi << 32) | d.size_lo);
    si->atime = ft_to_time(&d.access);
    si->mtime = ft_to_time(&d.write);
    si->ctime = ft_to_time(&d.create);
    if (!si->atime) si->atime = si->mtime;
    return 0;
}

typedef struct {
    DWORD attrs;
    ft_t  create, access, write;
    DWORD serial, size_hi, size_lo, links, idx_hi, idx_lo;
} handle_info;

static int stat_fd(int fd, stat_info *si)
{
    HANDLE h = crt_fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE) { crt_set_errno(EBADF); return -1; }
    memset(si, 0, sizeof *si);
    DWORD type = GetFileType(h);
    if (type == 2 || type == 3) {                    /* char device / pipe */
        si->mode = (type == 2 ? S_IFCHR : S_IFIFO) | S_IREAD | S_IWRITE;
        si->nlink = 1;
        si->dev = (unsigned)fd;
        return 0;
    }
    handle_info hi;
    if (!GetFileInformationByHandle(h, &hi)) return crt_dosmaperr(GetLastError());
    si->mode = mode_from(hi.attrs, NULL);
    si->nlink = hi.links;
    si->size = (int64_t)(((uint64_t)hi.size_hi << 32) | hi.size_lo);
    si->atime = ft_to_time(&hi.access);
    si->mtime = ft_to_time(&hi.write);
    si->ctime = ft_to_time(&hi.create);
    return 0;
}

/* msvcrt layouts */
struct crt_stat32  { uint32_t dev; uint16_t ino, mode; int16_t nlink, uid, gid; uint32_t rdev; int32_t size; int32_t atime, mtime, ctime; };
struct crt_stati64 { uint32_t dev; uint16_t ino, mode; int16_t nlink, uid, gid; uint32_t rdev; int64_t size; int32_t atime, mtime, ctime; };
struct crt_stat64  { uint32_t dev; uint16_t ino, mode; int16_t nlink, uid, gid; uint32_t rdev; int64_t size; int64_t atime, mtime, ctime; };
_Static_assert(sizeof(struct crt_stat32) == 36, "_stat32");
_Static_assert(sizeof(struct crt_stati64) == 48, "_stati64");
_Static_assert(sizeof(struct crt_stat64) == 56, "_stat64");

#define FILL(st, si) do { memset(st, 0, sizeof *(st)); (st)->dev = (st)->rdev = (si).dev; (st)->mode = (uint16_t)(si).mode; \
    (st)->nlink = (int16_t)(si).nlink; (st)->size = (si).size; (st)->atime = (si).atime; (st)->mtime = (si).mtime; (st)->ctime = (si).ctime; } while (0)

CRT int _stat(const char *p, struct crt_stat32 *st)    { stat_info si; if (stat_path(p, &si)) return -1; FILL(st, si); return 0; }
CRT int _stati64(const char *p, struct crt_stati64 *st){ stat_info si; if (stat_path(p, &si)) return -1; FILL(st, si); return 0; }
CRT int _stat64(const char *p, struct crt_stat64 *st)  { stat_info si; if (stat_path(p, &si)) return -1; FILL(st, si); return 0; }
CRT int _fstat(int fd, struct crt_stat32 *st)          { stat_info si; if (stat_fd(fd, &si)) return -1; FILL(st, si); return 0; }
CRT int _fstati64(int fd, struct crt_stati64 *st)      { stat_info si; if (stat_fd(fd, &si)) return -1; FILL(st, si); return 0; }
CRT int _fstat64(int fd, struct crt_stat64 *st)        { stat_info si; if (stat_fd(fd, &si)) return -1; FILL(st, si); return 0; }

static char *w_to_a_tmp(const WCHAR *w)
{
    int n = WideCharToMultiByte(65001, 0, w, -1, NULL, 0, NULL, NULL);
    char *a = malloc(n > 0 ? (size_t)n : 1);
    if (a) WideCharToMultiByte(65001, 0, w, -1, a, n, NULL, NULL);
    return a;
}

CRT int _wstat64(const WCHAR *p, struct crt_stat64 *st)
{
    char *a = w_to_a_tmp(p);
    int r = a ? _stat64(a, st) : -1;
    free(a);
    return r;
}

CRT int _access(const char *path, int mode)
{
    DWORD a = GetFileAttributesA(path);
    if (a == 0xFFFFFFFFu) return crt_dosmaperr(GetLastError());
    if ((mode & 2) && (a & 0x1) && !(a & 0x10)) { crt_set_errno(EACCES); return -1; }
    return 0;
}

CRT int remove(const char *path) { return DeleteFileA(path) ? 0 : crt_dosmaperr(GetLastError()); }
CRT int _unlink(const char *path) { return remove(path); }
CRT int rename(const char *from, const char *to) { return MoveFileExA(from, to, 2 /* COPY_ALLOWED */) ? 0 : crt_dosmaperr(GetLastError()); }
CRT int _mkdir(const char *path) { return CreateDirectoryA(path, NULL) ? 0 : crt_dosmaperr(GetLastError()); }
CRT int _rmdir(const char *path) { return RemoveDirectoryA(path) ? 0 : crt_dosmaperr(GetLastError()); }
CRT int _chdir(const char *path) { return SetCurrentDirectoryA(path) ? 0 : crt_dosmaperr(GetLastError()); }

CRT char *_getcwd(char *buf, int size)
{
    char tmp[1024];
    DWORD n = GetCurrentDirectoryA(sizeof tmp, tmp);
    if (!n || n >= sizeof tmp) { crt_set_errno(ERANGE); return NULL; }
    if (!buf) {
        size_t cap = size > (int)n ? (size_t)size : n + 1;
        buf = malloc(cap);
        if (!buf) return NULL;
    } else if ((int)n + 1 > size) {
        crt_set_errno(ERANGE);
        return NULL;
    }
    memcpy(buf, tmp, n + 1);
    return buf;
}

CRT WCHAR *_wgetcwd(WCHAR *buf, int size)
{
    char tmp[1024];
    if (!_getcwd(tmp, sizeof tmp)) return NULL;
    int n = MultiByteToWideChar(65001, 0, tmp, -1, NULL, 0);
    if (!buf) { buf = malloc((size_t)(n > size ? n : size) * 2); if (!buf) return NULL; }
    else if (n > size) { crt_set_errno(ERANGE); return NULL; }
    MultiByteToWideChar(65001, 0, tmp, -1, buf, n);
    return buf;
}

/* ---------------- _findfirst ---------------- */

typedef struct {
    DWORD attrs;
    ft_t  create, access, write;
    DWORD size_hi, size_lo, r0, r1;
    char  name[260];
    char  alt[14];
} find_data_a;

/* On x64, time_t is 64 bits in msvcrt.dll too: _findfirst takes what the
 * headers call _finddata64i32_t (mingw-w64 14 links _findfirst64i32 straight
 * to it) and _findfirsti64 takes __finddata64_t, the same as _findfirst64. */
struct crt_finddata64i32 { uint32_t attrib; int64_t time_create, time_access, time_write; uint32_t size; char name[260]; };
struct crt_finddata64    { uint32_t attrib; int64_t time_create, time_access, time_write; int64_t size; char name[260]; };

#define FILL_FIND(fd, d) do { (fd)->attrib = (d).attrs; (fd)->time_create = ft_to_time(&(d).create); \
    (fd)->time_access = ft_to_time(&(d).access); (fd)->time_write = ft_to_time(&(d).write); \
    (fd)->size = (int64_t)(((uint64_t)(d).size_hi << 32) | (d).size_lo); memcpy((fd)->name, (d).name, 260); } while (0)

static intptr_t find_first(const char *spec, find_data_a *d)
{
    HANDLE h = FindFirstFileA(spec, d);
    if (h == INVALID_HANDLE_VALUE) { crt_dosmaperr(GetLastError()); return -1; }
    return (intptr_t)h;
}

static int find_next(intptr_t h, find_data_a *d)
{
    if (!FindNextFileA((HANDLE)h, d)) { crt_dosmaperr(GetLastError()); return -1; }
    return 0;
}

CRT intptr_t _findfirst(const char *s, struct crt_finddata64i32 *fd) { find_data_a d; intptr_t h = find_first(s, &d); if (h != -1) FILL_FIND(fd, d); return h; }
CRT int      _findnext(intptr_t h, struct crt_finddata64i32 *fd)     { find_data_a d; if (find_next(h, &d)) return -1; FILL_FIND(fd, d); return 0; }
CRT intptr_t _findfirst64(const char *s, struct crt_finddata64 *fd)  { find_data_a d; intptr_t h = find_first(s, &d); if (h != -1) FILL_FIND(fd, d); return h; }
CRT int      _findnext64(intptr_t h, struct crt_finddata64 *fd)      { find_data_a d; if (find_next(h, &d)) return -1; FILL_FIND(fd, d); return 0; }
CRT intptr_t _findfirsti64(const char *s, struct crt_finddata64 *fd){ find_data_a d; intptr_t h = find_first(s, &d); if (h != -1) FILL_FIND(fd, d); return h; }
CRT int      _findnexti64(intptr_t h, struct crt_finddata64 *fd)    { find_data_a d; if (find_next(h, &d)) return -1; FILL_FIND(fd, d); return 0; }
CRT int      _findclose(intptr_t h) { return FindClose((HANDLE)h) ? 0 : -1; }

CRT int _getpid(void) { return (int)GetCurrentProcessId(); }

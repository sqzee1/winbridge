/* server_client.c - connection of a WinBridge process to its wbserver.
 *
 * The connection is opened lazily, on the first named object. If nobody
 * listens yet, the client starts "winbridge --server" itself: fork, setsid,
 * fork again (so the server is nobody's child), close every inherited fd,
 * exec. Two clients racing to start it are fine: the loser of bind() exits.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "server.h"
#include "wbcore.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static pthread_mutex_t conn_lock = PTHREAD_MUTEX_INITIALIZER;
static int sock = -1;
static uint32_t *gens;

int wbs_address(struct sockaddr_un *addr, unsigned *len)
{
    /* FNV-1a over uid + prefix: one server per user and prefix */
    uint64_t h = 0xcbf29ce484222325ULL;
    char key[PATH_MAX + 32];
    int n = snprintf(key, sizeof key, "%u:%s", (unsigned)getuid(), wb_prefix_dir());
    for (int i = 0; i < n; i++) { h ^= (uint8_t)key[i]; h *= 0x100000001b3ULL; }

    memset(addr, 0, sizeof *addr);
    addr->sun_family = AF_UNIX;
    int l = snprintf(addr->sun_path + 1, sizeof addr->sun_path - 1, "winbridge-%016llx", (unsigned long long)h);
    *len = (unsigned)(offsetof(struct sockaddr_un, sun_path) + 1 + l);   /* abstract: leading NUL, no trailing */
    return 0;
}

static void spawn_server(void)
{
    char self[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n <= 0) return;
    self[n] = 0;
    char *argv[] = { self, (char *)"--server", NULL };

    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        /* only async-signal-safe calls from here on */
        setsid();
        if (fork() != 0) _exit(0);
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); }
        /* the status/startup pipes of a child process must not stay open
         * in the server, or the parent would never see this process exit */
        if (syscall(SYS_close_range, 3, ~0U, 0) != 0)
            for (int fd = 3; fd < 1024; fd++) close(fd);
        execv(self, argv);
        _exit(127);
    }
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
}

/* ---- messages: fixed header + optional payload + optional fd ----
 * Shared by client and server. A payload above WBS_INLINE_MAX goes in a
 * memfd attached to the message (then no other fd can travel with it). */

int wbs_msg_send(int s, void *hdr, size_t hlen, uint32_t *hflags, uint32_t *hplen,
                 const void *payload, uint32_t plen, int fd)
{
    int memfd = -1;
    *hplen = plen;
    *hflags &= ~WBS_F_PAYLOAD_FD;
    struct iovec iov[2] = { { hdr, hlen }, { (void *)payload, plen } };
    int niov = plen ? 2 : 1;
    if (plen > WBS_INLINE_MAX) {
        if (fd >= 0 || plen > WBS_PAYLOAD_MAX) return -1;
        memfd = memfd_create("wbmsg", MFD_CLOEXEC);
        if (memfd < 0) return -1;
        for (uint32_t done = 0; done < plen;) {
            ssize_t w = write(memfd, (const char *)payload + done, plen - done);
            if (w <= 0) { if (w < 0 && errno == EINTR) continue; close(memfd); return -1; }
            done += (uint32_t)w;
        }
        *hflags |= WBS_F_PAYLOAD_FD;
        niov = 1;
        fd = memfd;
    }

    union { char buf[CMSG_SPACE(sizeof(int))]; struct cmsghdr align; } ctl;
    struct msghdr m = { .msg_iov = iov, .msg_iovlen = (size_t)niov };
    if (fd >= 0) {
        memset(&ctl, 0, sizeof ctl);
        m.msg_control = ctl.buf;
        m.msg_controllen = sizeof ctl.buf;
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        h->cmsg_level = SOL_SOCKET;
        h->cmsg_type = SCM_RIGHTS;
        h->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(h), &fd, sizeof fd);
    }
    size_t want = hlen + (niov == 2 ? plen : 0);
    ssize_t r;
    while ((r = sendmsg(s, &m, MSG_NOSIGNAL)) < 0 && errno == EINTR) {}
    if (memfd >= 0) close(memfd);
    return r == (ssize_t)want ? 0 : -1;
}

/* *payload: malloc'ed (free it), NULL when empty; *fd: received fd or -1 */
int wbs_msg_recv(int s, void *hdr, size_t hlen, const uint32_t *hflags, const uint32_t *hplen,
                 void **payload, int *fd)
{
    *payload = NULL;
    *fd = -1;
    char *buf = malloc(hlen + WBS_INLINE_MAX);
    if (!buf) return -1;
    union { char buf[CMSG_SPACE(sizeof(int))]; struct cmsghdr align; } ctl;
    struct iovec iov = { buf, hlen + WBS_INLINE_MAX };
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = ctl.buf, .msg_controllen = sizeof ctl.buf };
    ssize_t r;
    while ((r = recvmsg(s, &m, MSG_CMSG_CLOEXEC)) < 0 && errno == EINTR) {}
    if (r > 0)
        for (struct cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h))
            if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS)
                memcpy(fd, CMSG_DATA(h), sizeof *fd);
    if (r < (ssize_t)hlen || (m.msg_flags & MSG_TRUNC)) goto fail;
    memcpy(hdr, buf, hlen);       /* hflags / hplen point into hdr: valid from here */
    uint32_t plen = *hplen;

    if (*hflags & WBS_F_PAYLOAD_FD) {
        if (*fd < 0 || plen > WBS_PAYLOAD_MAX || r != (ssize_t)hlen) goto fail;
        char *p = realloc(buf, plen ? plen : 1);
        if (!p) goto fail;
        buf = p;
        for (uint32_t done = 0; done < plen;) {
            ssize_t g = pread(*fd, buf + done, plen - done, done);
            if (g <= 0) { if (g < 0 && errno == EINTR) continue; goto fail; }
            done += (uint32_t)g;
        }
        close(*fd);
        *fd = -1;
    } else {
        if (r != (ssize_t)(hlen + plen)) goto fail;
        memmove(buf, buf + hlen, plen);
    }
    if (plen) *payload = buf;
    else free(buf);
    return 0;
fail:
    free(buf);
    if (*fd >= 0) close(*fd);
    *fd = -1;
    return -1;
}

static int roundtrip_ex(int s, wbs_req *rq, const void *payload, int fd_in, wbs_rsp *rs,
                        void *out, uint32_t out_cap, int *fd_out)
{
    if (wbs_msg_send(s, rq, sizeof *rq, &rq->flags, &rq->payload_len, payload, payload ? rq->payload_len : 0, fd_in) < 0)
        return -1;
    void *reply;
    int got;
    if (wbs_msg_recv(s, rs, sizeof *rs, &rs->flags, &rs->payload_len, &reply, &got) < 0) return -1;
    if (reply) {
        if (out) memcpy(out, reply, rs->payload_len < out_cap ? rs->payload_len : out_cap);
        free(reply);
    }
    if (fd_out) *fd_out = got;
    else if (got >= 0) close(got);
    return 0;
}

static int roundtrip(int s, const wbs_req *rq, int fd_in, wbs_rsp *rs, int *fd_out)
{
    wbs_req copy = *rq;
    copy.payload_len = 0;
    return roundtrip_ex(s, &copy, NULL, fd_in, rs, NULL, 0, fd_out);
}

/* connect + HELLO; conn_lock held */
static int try_connect(void)
{
    struct sockaddr_un addr;
    unsigned alen;
    wbs_address(&addr, &alen);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (connect(fd, (struct sockaddr *)&addr, alen) < 0) { close(fd); return -1; }

    wbs_req rq;
    wbs_rsp rs;
    memset(&rq, 0, sizeof rq);
    rq.op = WBS_HELLO;
    rq.a = WBS_VERSION;
    int gfd = -1;
    /* EOF here: the server was exiting on idle as we connected */
    if (roundtrip(fd, &rq, -1, &rs, &gfd) < 0 || !NT_SUCCESS(rs.status) || gfd < 0) {
        if (gfd >= 0) close(gfd);
        close(fd);
        return -1;
    }
    uint32_t *g = mmap(NULL, WBS_MAX_OBJECTS * sizeof(uint32_t), PROT_READ, MAP_SHARED, gfd, 0);
    close(gfd);
    if (g == MAP_FAILED) { close(fd); return -1; }
    if (gens) munmap(gens, WBS_MAX_OBJECTS * sizeof(uint32_t));
    gens = g;
    sock = fd;
    return 0;
}

static int ensure_connected(void)
{
    if (sock >= 0) return 0;
    for (int attempt = 0; attempt < 150; attempt++) {     /* ~3 s */
        if (try_connect() == 0) return 0;
        if (attempt % 50 == 0) spawn_server();
        struct timespec ts = { 0, 20 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    return -1;
}

NTSTATUS wbs_call(const wbs_req *req, int fd_in, wbs_rsp *rsp, int *fd_out)
{
    wbs_req copy = *req;
    copy.payload_len = 0;
    return wbs_call_ex(&copy, NULL, fd_in, rsp, NULL, 0, fd_out);
}

NTSTATUS wbs_call_ex(wbs_req *req, const void *payload, int fd_in, wbs_rsp *rsp, void *out, uint32_t out_cap, int *fd_out)
{
    if (fd_out) *fd_out = -1;
    pthread_mutex_lock(&conn_lock);
    if (ensure_connected() < 0) {
        pthread_mutex_unlock(&conn_lock);
        fprintf(stderr, "winbridge: cannot reach the wbserver\n");
        return STATUS_UNSUCCESSFUL;
    }
    int r = roundtrip_ex(sock, req, payload, fd_in, rsp, out, out_cap, fd_out);
    if (r < 0) {
        /* server died: its objects are gone; a later call starts a new one */
        close(sock);
        sock = -1;
    }
    pthread_mutex_unlock(&conn_lock);
    return r < 0 ? STATUS_UNSUCCESSFUL : rsp->status;
}

volatile uint32_t *wbs_gen(int id)
{
    static uint32_t dummy;
    return gens && id > 0 && id < WBS_MAX_OBJECTS ? &gens[id] : &dummy;
}

static void close_op(uint32_t op, int id)
{
    wbs_req rq;
    wbs_rsp rs;
    memset(&rq, 0, sizeof rq);
    rq.op = op;
    rq.ids[0] = id;
    rq.a = id;
    pthread_mutex_lock(&conn_lock);
    if (sock >= 0 && roundtrip(sock, &rq, -1, &rs, NULL) < 0) { close(sock); sock = -1; }
    pthread_mutex_unlock(&conn_lock);
}

void wbs_close(int id)     { close_op(WBS_CLOSE, id); }
void wbs_reg_close(int key) { close_op(WBS_REG_CLOSE, key); }

static int prefix_ci(const WCHAR *s, uint32_t n, const char *p)
{
    uint32_t i = 0;
    for (; p[i]; i++) {
        if (i >= n) return 0;
        WCHAR c = s[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        char d = p[i];
        if (d >= 'a' && d <= 'z') d -= 32;
        if (c != (WCHAR)d) return 0;
    }
    return (int)i;
}


NTSTATUS wbs_name_from_oa(const OBJECT_ATTRIBUTES *oa, WCHAR *out, uint32_t *len)
{
    const WCHAR *s = oa->ObjectName->Buffer;
    uint32_t n = oa->ObjectName->Length / sizeof(WCHAR), k;

    /* \Sessions\<n>\BaseNamedObjects\ or \BaseNamedObjects\ (one session here) */
    if ((k = prefix_ci(s, n, "\\Sessions\\"))) {
        s += k; n -= k;
        while (n && *s >= '0' && *s <= '9') { s++; n--; }
        if (n && *s == '\\') { s++; n--; }
    }
    if ((k = prefix_ci(s, n, "\\BaseNamedObjects\\")) || (k = prefix_ci(s, n, "BaseNamedObjects\\"))) { s += k; n -= k; }
    if ((k = prefix_ci(s, n, "Global\\")) || (k = prefix_ci(s, n, "Local\\"))) { s += k; n -= k; }

    if (n == 0 || n > WBS_NAME_MAX) return STATUS_OBJECT_NAME_INVALID;
    for (uint32_t i = 0; i < n; i++)
        if (s[i] == '\\') return STATUS_OBJECT_PATH_NOT_FOUND;   /* no object directories */
    memcpy(out, s, n * sizeof(WCHAR));
    *len = n;
    return STATUS_SUCCESS;
}

/*
 * Nexus Android Emulator - Minimal QMP (QEMU Machine Protocol) client
 * Copyright (c) 2026 Nexus Android Team - MIT License
 *
 * Pure-socket, line-oriented QMP client over TCP on 127.0.0.1.
 * Cross-platform: Winsock2 (Windows/MinGW) + BSD sockets (Linux/POSIX).
 * No system()/popen, no JSON library: we emit fixed-shape command lines
 * and parse responses with anchored substring matching on our unique
 * quoted request ids ("nxs-<seq>").
 *
 * Protocol sequence (all lines '\n'-terminated):
 *   S->C  {"QMP":{"version":...,"capabilities":[...]}}      (greeting)
 *   C->S  {"execute":"qmp_capabilities"}
 *   S->C  {"return":{}}
 *   C->S  {"execute":"<cmd>","arguments":{...},"id":"nxs-N"}
 *   S->C  {"return":...,"id":"nxs-N"}  or  {"error":{...},"id":"nxs-N"}
 *   S->C  {"timestamp":...,"event":"..."}                   (async, skipped)
 *
 * The socket stays non-blocking for its whole lifetime; every send/recv
 * is paced by select() against a millisecond deadline. Each call keeps
 * its line buffer on the stack (the public NxQmp struct is fixed), so
 * multiple connections are fully independent. The only global is the
 * Windows WSAStartup guard; WSACleanup is never called (process-lifetime
 * Winsock state, shared by all connections).
 */

#include "qmp_client.h"
#include "util.h"              /* nx_time_ms() */

#include <stdio.h>
#include <string.h>
#include <errno.h>

#ifdef _WIN32
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <windows.h>
#else
  #include <sys/types.h>
  #include <sys/socket.h>
  #include <sys/select.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  #include <fcntl.h>
#endif

/* ------------------------------------------------------------------ */
/* Constants                                                           */
/* ------------------------------------------------------------------ */

#define QMP_LINE_MAX         8192   /* max QMP line (greeting/resp)      */
#define QMP_DEFAULT_TIMEOUT  5000   /* ms, used when timeout_ms <= 0    */

/* ------------------------------------------------------------------ */
/* Socket handle shims (struct NxQmp stores an int)                    */
/* ------------------------------------------------------------------ */

#ifdef _WIN32
typedef SOCKET q_sock;

static int q_sock_to_int(q_sock s) { return (int)s; }
static q_sock q_sock_from_int(int fd) { return (SOCKET)fd; }
#else
typedef int q_sock;

static int q_sock_to_int(q_sock s) { return s; }
static q_sock q_sock_from_int(int fd) { return fd; }
#endif

/* ------------------------------------------------------------------ */
/* Winsock startup guard (the ONLY global in this file)                */
/* ------------------------------------------------------------------ */

#ifdef _WIN32
/* 0 = uninitialized, 1 = initialization in progress, 2 = ready.
 * We never call WSACleanup(): Winsock is process-lifetime state shared
 * by every connection; tearing it down per-connect would break others. */
static LONG volatile g_wsa_state = 0;

static int q_wsa_init_once(void)
{
    if (g_wsa_state == 2)
        return 0;                                   /* fast path */

    LONG prev = InterlockedCompareExchange(&g_wsa_state, 1, 0);
    if (prev == 0) {
        /* We own initialization. */
        WSADATA wd;
        if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) {
            InterlockedExchange(&g_wsa_state, 0);   /* allow later retry */
            return -1;
        }
        InterlockedExchange(&g_wsa_state, 2);
        return 0;
    }
    if (prev == 2)
        return 0;                                   /* raced, already done */

    /* Another thread is initializing: wait for the outcome. */
    while (g_wsa_state == 1)
        Sleep(1);
    return (g_wsa_state == 2) ? 0 : -1;
}
#endif /* _WIN32 */

/* ------------------------------------------------------------------ */
/* Small socket helpers                                                */
/* ------------------------------------------------------------------ */

/* Per-send SIGPIPE suppression where the flag exists (Linux/Android).
 * macOS/BSD (no MSG_NOSIGNAL) get SO_NOSIGPIPE set at socket creation
 * in nx_qmp_connect instead. Without one of these, send() on a socket
 * whose peer (QEMU) died raises SIGPIPE and KILLS the manager process.
 * Windows has no SIGPIPE. */
#ifdef MSG_NOSIGNAL
  #define Q_SEND_FLAGS MSG_NOSIGNAL
#else
  #define Q_SEND_FLAGS 0
#endif

static void q_sock_close(q_sock s)
{
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}

/* True when the last socket error means "retry / would block". */
static int q_errno_retry(void)
{
#ifdef _WIN32
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS || e == WSAEINTR;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#endif
}

/* True when connect() on a non-blocking socket is still in flight. */
static int q_connect_in_progress(void)
{
#ifdef _WIN32
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
#else
    return errno == EINPROGRESS;
#endif
}

static int q_set_nonblocking(q_sock s)
{
#ifdef _WIN32
    u_long mode = 1;
    return ioctlsocket(s, FIONBIO, &mode) == 0 ? 0 : -1;
#else
    int fl = fcntl(s, F_GETFL, 0);
    if (fl < 0)
        return -1;
    if (fl & O_NONBLOCK)
        return 0;
    return fcntl(s, F_SETFL, fl | O_NONBLOCK) == 0 ? 0 : -1;
#endif
}

/* Milliseconds left until deadline (never negative). 0 = expired. */
static int q_ms_left(uint64_t deadline)
{
    uint64_t now = nx_time_ms();
    if (now >= deadline)
        return 0;
    uint64_t rem = deadline - now;
    if (rem > 2147483647u)
        return 2147483647;
    return (int)rem;
}

/* select() wait. Returns 1 = ready, 0 = timeout, -1 = error. */
static int q_wait(q_sock s, bool for_write, int timeout_ms)
{
    if (timeout_ms < 0)
        timeout_ms = 0;
#ifndef _WIN32
    if (s < 0 || s >= FD_SETSIZE)
        return -1;                    /* keep FD_SET() within bounds */
#endif
    fd_set fds;
    struct timeval tv;
    FD_ZERO(&fds);
    FD_SET(s, &fds);
    tv.tv_sec  = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
#ifdef _WIN32
    return select(0,
                  for_write ? NULL : &fds,
                  for_write ? &fds : NULL,
                  NULL, &tv);
#else
    return select(s + 1,
                  for_write ? NULL : &fds,
                  for_write ? &fds : NULL,
                  NULL, &tv);
#endif
}

/* Send exactly len bytes, retrying on would-block against deadline. */
static int q_send_all(q_sock s, const char *buf, size_t len, uint64_t deadline)
{
    size_t off = 0;
    while (off < len) {
        int n = (int)send(s, buf + off, (int)(len - off), Q_SEND_FLAGS);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n == 0)
            return -1;                /* should not happen on TCP */
        if (q_errno_retry()) {
            int left = q_ms_left(deadline);
            if (left <= 0)
                return -1;            /* budget exhausted */
            if (q_wait(s, true, left) <= 0)
                return -1;            /* timeout or select error */
            continue;
        }
        return -1;                    /* hard transport error */
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Line reader (buffer lives on the caller's stack)                    */
/* ------------------------------------------------------------------ */

typedef struct {
    char   buf[QMP_LINE_MAX];   /* accumulation buffer (partial lines)  */
    size_t len;                 /* valid bytes in buf                   */
} QLineBuf;

/* Read one '\n'-terminated line; strips trailing CR/LF. A line with no
 * '\n' that fills the 8KB accumulation buffer aborts with -1 (a real
 * QMP greeting/response/event never exceeds 8KB).
 * Returns 1 = line read, 0 = timeout, -1 = transport error / overflow. */
static int q_read_line(q_sock s, QLineBuf *b, char *line, int line_sz,
                       uint64_t deadline)
{
    if (!b || !line || line_sz <= 0)
        return -1;

    for (;;) {
        char *nl = (char *)memchr(b->buf, '\n', b->len);
        if (nl) {
            size_t idx  = (size_t)(nl - b->buf);
            size_t copy = idx;
            if (copy > (size_t)(line_sz - 1))
                copy = (size_t)(line_sz - 1);
            memcpy(line, b->buf, copy);
            line[copy] = '\0';
            if (copy > 0 && line[copy - 1] == '\r')
                line[copy - 1] = '\0';
            /* consume the whole line, keep the partial tail */
            b->len -= idx + 1;
            memmove(b->buf, nl + 1, b->len);
            return 1;
        }
        if (b->len >= sizeof(b->buf))
            return -1;                /* line longer than 8KB: bail */

        int left = q_ms_left(deadline);
        if (left <= 0)
            return 0;                 /* out of time */

        int rdy = q_wait(s, false, left);
        if (rdy < 0) {
            if (q_errno_retry())
                continue;
            return -1;
        }
        if (rdy == 0)
            return 0;                 /* timeout */

        int n = (int)recv(s, b->buf + b->len,
                          (int)(sizeof(b->buf) - b->len), 0);
        if (n > 0) {
            b->len += (size_t)n;
            continue;
        }
        if (n == 0)
            return -1;                /* peer closed */
        if (q_errno_retry())
            continue;                 /* spurious wakeup */
        return -1;
    }
}

/* ------------------------------------------------------------------ */
/* JSON helpers (local, tiny, fixed-purpose)                           */
/* ------------------------------------------------------------------ */

/* Escape a string for a JSON string literal (quotes, backslash,
 * control chars -> \uXXXX; UTF-8 bytes pass through). Windows paths
 * get their backslashes doubled. Returns 0 ok, -1 overflow/invalid. */
static int q_json_escape(const char *in, char *out, int out_max)
{
    if (!in || !out || out_max <= 0)
        return -1;
    int o = 0;
    const unsigned char *p = (const unsigned char *)in;
    for (; *p; p++) {
        const char *rep = NULL;
        char hex[8];
        switch (*p) {
        case '"':  rep = "\\\""; break;
        case '\\': rep = "\\\\"; break;
        case '\b': rep = "\\b";  break;
        case '\f': rep = "\\f";  break;
        case '\n': rep = "\\n";  break;
        case '\r': rep = "\\r";  break;
        case '\t': rep = "\\t";  break;
        default:
            if (*p < 0x20) {
                snprintf(hex, sizeof hex, "\\u%04x", (unsigned)*p);
                rep = hex;
            }
            break;
        }
        if (rep) {
            int rl = (int)strlen(rep);
            for (int k = 0; k < rl; k++) {
                if (o + 1 >= out_max)
                    return -1;
                out[o++] = rep[k];
            }
        } else {
            if (o + 1 >= out_max)
                return -1;
            out[o++] = (char)*p;
        }
    }
    out[o] = '\0';
    return 0;
}

/* Read lines, skipping blank lines and async "event" notifications,
 * until a real message arrives. Returns 1 = got a message (in line),
 * 0 = timeout, -1 = transport error. Used during the handshake where
 * no request id exists yet (events cannot legitimately precede the
 * capabilities response, but we tolerate servers that push anyway). */
static int q_read_msg(q_sock s, QLineBuf *b, char *line, int line_sz,
                      uint64_t deadline)
{
    for (;;) {
        int r = q_read_line(s, b, line, line_sz, deadline);
        if (r != 1)
            return r;
        if (line[0] == '\0')
            continue;                 /* blank line */
        if (strstr(line, "\"event\""))
            continue;                 /* async event: skip */
        return 1;
    }
}

/* Truncating copy of a response line into the caller's buffer. */
static void q_copy_resp(char *resp, int resp_len, const char *line)
{
    if (!resp || resp_len <= 0)
        return;
    size_t n = strlen(line);
    if (n >= (size_t)resp_len)
        n = (size_t)resp_len - 1;
    memcpy(resp, line, n);
    resp[n] = '\0';
}

/* ------------------------------------------------------------------ */
/* Public API: connect / exec                                          */
/* ------------------------------------------------------------------ */

int nx_qmp_connect(int port, int timeout_ms, NxQmp *q)
{
    if (q) {
        q->sock       = -1;
        q->handshaked = false;
        q->seq        = 0;           /* fresh connection, fresh id space */
    }
    if (!q || port <= 0 || port > 65535)
        return -1;
    if (timeout_ms <= 0)
        timeout_ms = QMP_DEFAULT_TIMEOUT;

#ifdef _WIN32
    if (q_wsa_init_once() != 0)
        return -1;
#endif

    q_sock s;
#ifdef _WIN32
    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
        return -1;
#else
    s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0)
        return -1;
#endif
    /* macOS/BSD: per-socket SIGPIPE suppression (Linux uses MSG_NOSIGNAL
     * per send in q_send_all; see Q_SEND_FLAGS). Best effort. */
#if !defined(_WIN32) && defined(SO_NOSIGPIPE)
    {
        int nosig = 1;
        (void)setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &nosig, sizeof nosig);
    }
#endif

    if (q_set_nonblocking(s) != 0)
        goto fail;

    /* Loopback only - by design (see nexus_core.h). */
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family      = AF_INET;
    sa.sin_port        = htons((unsigned short)port);
    sa.sin_addr.s_addr = htonl(0x7F000001u);       /* 127.0.0.1 */

    /* Request/response latency matters for keep-alive: disable Nagle. */
    {
#ifdef _WIN32
        BOOL nd = 1;
        (void)setsockopt(s, IPPROTO_TCP, TCP_NODELAY,
                         (const char *)&nd, (int)sizeof nd);
#else
        int nd = 1;
        (void)setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &nd, sizeof nd);
#endif
    }

    /* -- phase 1: non-blocking connect + select() timeout ------------- */
    uint64_t deadline = nx_time_ms() + (uint64_t)timeout_ms;
    if (connect(s, (struct sockaddr *)&sa, (socklen_t)sizeof sa) != 0) {
        if (!q_connect_in_progress())
            goto fail;                /* refused / unreachable at once */
        if (q_wait(s, true, q_ms_left(deadline)) <= 0)
            goto fail;                /* timeout or select error */
        int soerr = 0;
        socklen_t slen = (socklen_t)sizeof soerr;
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&soerr, &slen) != 0 ||
            soerr != 0)
            goto fail;                /* connect failed (e.g. refused) */
    }

    /* -- phase 2: greeting must contain "QMP" -------------------------- */
    deadline = nx_time_ms() + (uint64_t)timeout_ms;
    QLineBuf lb;
    lb.len = 0;
    char line[QMP_LINE_MAX];

    if (q_read_msg(s, &lb, line, (int)sizeof line, deadline) != 1)
        goto fail;                    /* timeout / transport error */
    if (strstr(line, "\"QMP\"") == NULL)
        goto fail;                    /* not a QMP server */

    /* -- phase 3: capabilities negotiation ------------------------------ */
    deadline = nx_time_ms() + (uint64_t)timeout_ms;
    const char caps_cmd[] = "{\"execute\":\"qmp_capabilities\"}\n";
    if (q_send_all(s, caps_cmd, sizeof caps_cmd - 1, deadline) != 0)
        goto fail;
    if (q_read_msg(s, &lb, line, (int)sizeof line, deadline) != 1)
        goto fail;
    if (strstr(line, "\"return\"") == NULL)
        goto fail;                    /* negotiation rejected */

    q->sock       = q_sock_to_int(s);
    q->handshaked = true;
    return 0;

fail:
    q_sock_close(s);
    return -1;
}

int nx_qmp_exec(NxQmp *q, const char *execute, const char *args_json,
                char *resp, int resp_len, int timeout_ms)
{
    if (resp && resp_len > 0)
        resp[0] = '\0';
    if (!q || q->sock < 0 || !q->handshaked)
        return -1;
    if (!execute || !execute[0])
        return -1;
    /* Defense: the command name must not be able to break the JSON line. */
    if (strchr(execute, '"') || strchr(execute, '\\') ||
        strchr(execute, '\n') || strchr(execute, '\r'))
        return -1;
    if (args_json && (strchr(args_json, '\n') || strchr(args_json, '\r')))
        return -1;                    /* single-line object body only */
    if (timeout_ms <= 0)
        timeout_ms = QMP_DEFAULT_TIMEOUT;

    q_sock s = q_sock_from_int(q->sock);

    /* Unique id; quoted needle so "nxs-1" never matches "nxs-10". */
    uint32_t id = ++q->seq;
    char id_needle[32];
    {
        int n = snprintf(id_needle, sizeof id_needle, "\"nxs-%u\"", (unsigned)id);
        if (n < 0 || (size_t)n >= sizeof id_needle)
            return -1;
    }

    /* Build the request line (arguments omitted when empty). */
    char req[QMP_LINE_MAX];
    int rn;
    if (args_json && args_json[0])
        rn = snprintf(req, sizeof req,
                      "{\"execute\":\"%s\",\"arguments\":{%s},\"id\":\"nxs-%u\"}",
                      execute, args_json, (unsigned)id);
    else
        rn = snprintf(req, sizeof req,
                      "{\"execute\":\"%s\",\"id\":\"nxs-%u\"}",
                      execute, (unsigned)id);
    if (rn < 0 || (size_t)rn + 1 >= sizeof req)
        return -1;
    req[rn]     = '\n';
    req[rn + 1] = '\0';

    /* Total budget (send + read) for this command. */
    uint64_t deadline = nx_time_ms() + (uint64_t)timeout_ms;
    if (q_send_all(s, req, (size_t)rn + 1, deadline) != 0)
        return -1;

    QLineBuf lb;
    lb.len = 0;
    char line[QMP_LINE_MAX];

    for (;;) {
        int r = q_read_line(s, &lb, line, (int)sizeof line, deadline);
        if (r != 1)
            return -1;                /* 0 = timeout, -1 = transport */

        if (line[0] == '\0')
            continue;                 /* blank keep-alive line */

        bool mine = strstr(line, id_needle) != NULL;

        /* Async events ({"event":"..."}) are skipped unless they carry
         * our id (they never do in practice). */
        if (!mine && strstr(line, "\"event\""))
            continue;

        if (mine) {
            q_copy_resp(resp, resp_len, line);
            if (strstr(line, "\"return\""))
                return 0;             /* success */
            if (strstr(line, "\"error\""))
                return -2;            /* QMP error */
            return -2;                /* id echoed but malformed */
        }
        if (strstr(line, "\"error\"")) {
            /* Some errors arrive without id echo: any non-event line
             * carrying "error" is treated as a command failure. */
            q_copy_resp(resp, resp_len, line);
            return -2;
        }
        /* Anything else: async noise -> skip. */
    }
}

/* ------------------------------------------------------------------ */
/* Typed helpers                                                       */
/* ------------------------------------------------------------------ */

int nx_qmp_query_status(NxQmp *q, char *status, int len)
{
    if (!status || len <= 0)
        return -1;
    status[0] = '\0';

    char resp[QMP_LINE_MAX];
    int rc = nx_qmp_exec(q, "query-status", "", resp, (int)sizeof resp,
                         QMP_DEFAULT_TIMEOUT);
    if (rc != 0)
        return rc;                    /* -1 transport / -2 QMP error */

    /* Parse "status":"XXX" (simple identifier, never escaped). */
    const char *key = strstr(resp, "\"status\"");
    if (!key)
        return -2;
    const char *colon = strchr(key, ':');
    if (!colon)
        return -2;
    const char *vstart = strchr(colon, '"');
    if (!vstart)
        return -2;
    vstart++;
    const char *vend = strchr(vstart, '"');
    if (!vend)
        return -2;

    size_t n = (size_t)(vend - vstart);
    if (n >= (size_t)len)
        n = (size_t)len - 1;
    memcpy(status, vstart, n);
    status[n] = '\0';
    return 0;
}

int nx_qmp_stop(NxQmp *q)
{
    return nx_qmp_exec(q, "stop", "", NULL, 0, QMP_DEFAULT_TIMEOUT);
}

int nx_qmp_cont(NxQmp *q)
{
    return nx_qmp_exec(q, "cont", "", NULL, 0, QMP_DEFAULT_TIMEOUT);
}

int nx_qmp_powerdown(NxQmp *q)
{
    return nx_qmp_exec(q, "system_powerdown", "", NULL, 0, QMP_DEFAULT_TIMEOUT);
}

int nx_qmp_quit(NxQmp *q)
{
    return nx_qmp_exec(q, "quit", "", NULL, 0, QMP_DEFAULT_TIMEOUT);
}

int nx_qmp_screendump(NxQmp *q, const char *file_path, bool png)
{
    if (!file_path || !file_path[0])
        return -1;

    /* Escape the path for JSON (Windows '\' -> '\\'). */
    char esc[NEXUS_MAX_PATH * 6 + 8];
    if (q_json_escape(file_path, esc, (int)sizeof esc) != 0)
        return -1;

    char args[NEXUS_MAX_PATH * 6 + 64];
    int n = png
        ? snprintf(args, sizeof args, "\"filename\":\"%s\",\"format\":\"png\"", esc)
        : snprintf(args, sizeof args, "\"filename\":\"%s\"", esc);
    if (n < 0 || (size_t)n >= sizeof args)
        return -1;

    /* Screendump can hit the disk; give it a bit more headroom. */
    return nx_qmp_exec(q, "screendump", args, NULL, 0, 10000);
}

/* int -> qcode mapping (fallback keep-alive key set).
 * 0=spc 1=ret 2=esc 3=tab 4=up 5=down 6=left 7=right
 * 8=ctrl 9=alt 10=shift; anything else defaults to space. */
static const char *q_keycode_to_qcode(int key)
{
    switch (key) {
    case 0:  return "spc";
    case 1:  return "ret";
    case 2:  return "esc";
    case 3:  return "tab";
    case 4:  return "up";
    case 5:  return "down";
    case 6:  return "left";
    case 7:  return "right";
    case 8:  return "ctrl";
    case 9:  return "alt";
    case 10: return "shift";
    default: return "spc";
    }
}

int nx_qmp_send_key(NxQmp *q, int qemu_keycode)
{
    char args[96];
    int n = snprintf(args, sizeof args,
                     "\"keys\":[{\"type\":\"qcode\",\"data\":\"%s\"}],"
                     "\"hold-time\":10",
                     q_keycode_to_qcode(qemu_keycode));
    if (n < 0 || (size_t)n >= sizeof args)
        return -1;
    return nx_qmp_exec(q, "send-key", args, NULL, 0, QMP_DEFAULT_TIMEOUT);
}

/* ------------------------------------------------------------------ */
/* Close                                                               */
/* ------------------------------------------------------------------ */

void nx_qmp_close(NxQmp *q)
{
    if (!q)
        return;
    /* sock==0 is a VALID fd on POSIX (daemon with closed stdin can get
     * socket()==0), but a ZERO-INITIALIZED struct also reads sock==0 with
     * handshaked==false -- close(0) would close stdin! Only close fd 0
     * when connect() actually put a live socket there (handshaked==true);
     * a never-connected struct (zeroed or failed connect, sock==-1) is a
     * safe no-op. */
    if (q->sock > 0 || (q->sock == 0 && q->handshaked)) {
        q_sock s = q_sock_from_int(q->sock);
        q_sock_close(s);
    }
    q->sock       = -1;
    q->handshaked = false;
}

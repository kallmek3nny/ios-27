/* A/AAAA lookups for the simulator's libsystem_dnssd. The Android resolver
 * applies the host app's network selection and private DNS configuration.
 * Wire format: mDNSResponder/mDNSShared/dnssd_ipc.h (IPC version 1).
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

enum { CONNECTION = 1, QUERY = 8, PROPERTY = 13, ADDRINFO = 15, DELEGATE = 19,
       CANCEL = 63, QUERY_REPLY = 68, ADDRINFO_REPLY = 72 };
enum { NO_REPLY = 1, NO_ERROR_SOCKET = 4, MORE_COMING = 1, ADD = 2 };
enum { NO_NAME = -65538, BAD_PARAM = -65540, UNSUPPORTED = -65544,
       NO_RECORD = -65554, TIMEOUT = -65568 };
enum { TYPE_A = 1, TYPE_AAAA = 28, HEADER_SIZE = 28, MAX_CLIENTS = 64 };
static atomic_uint clients;
static atomic_uint accepted, requests, lookups, successes;

static uint32_t get32(const unsigned char *p) {
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return ntohl(value);
}

static void put32(unsigned char *p, uint32_t value) {
    value = htonl(value);
    memcpy(p, &value, sizeof(value));
}

static int send_all(int fd, const unsigned char *p, size_t size) {
    while (size) {
        ssize_t n = send(fd, p, size, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        p += n;
        size -= (size_t)n;
    }
    return 0;
}

/* Shared DNSServiceRef requests pass the status socket with the final byte.
 * Keep it separate from the main stream of asynchronous records. */
static int read_exact(int fd, unsigned char *p, size_t size, int *status_fd) {
    while (size) {
        union { struct cmsghdr align; unsigned char bytes[CMSG_SPACE(sizeof(int))]; } control;
        struct iovec vec = { p, size };
        struct msghdr msg = { .msg_iov = &vec, .msg_iovlen = 1,
            .msg_control = control.bytes, .msg_controllen = sizeof(control.bytes) };
        ssize_t n = recvmsg(fd, &msg, MSG_CMSG_CLOEXEC);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        int invalid = msg.msg_flags & MSG_CTRUNC;
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
            if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
            size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            const int *fds = (const int *)CMSG_DATA(c);
            for (size_t i = 0; i < count; ++i) {
                if (*status_fd < 0) *status_fd = fds[i];
                else { close(fds[i]); invalid = 1; }
            }
        }
        if (invalid) return -1;
        p += n;
        size -= (size_t)n;
    }
    return 0;
}

static int reply(int fd, const unsigned char *header, const char *host, uint32_t iface,
                 int type, const void *address, int error, int more) {
    unsigned char msg[HEADER_SIZE + 12 + 256 + 6 + 16 + 4] = {0};
    size_t length = strlen(host);
    size_t bytes = address ? (type == TYPE_A ? 4 : 16) : 0;
    put32(msg, 1);
    put32(msg + 12, get32(header + 12) == QUERY ? QUERY_REPLY : ADDRINFO_REPLY);
    memcpy(msg + 16, header + 16, 8); /* opaque client context */
    put32(msg + HEADER_SIZE, (address ? ADD : 0) | (more ? MORE_COMING : 0));
    put32(msg + HEADER_SIZE + 4, iface);
    put32(msg + HEADER_SIZE + 8, error);
    unsigned char *p = msg + HEADER_SIZE + 12;
    memcpy(p, host, length);
    p += length;
    if (host[length - 1] != '.') *p++ = '.';
    *p++ = 0;
    *p++ = (unsigned char)((type >> 8) & 0xff);
    *p++ = (unsigned char)(type & 0xff);
    *p++ = 0; *p++ = 1; /* IN */
    *p++ = 0; *p++ = (unsigned char)bytes;
    if (address) memcpy(p, address, bytes);
    p += bytes;
    /* getaddrinfo doesn't expose DNS TTLs. Limit guest-side caching. */
    put32(p, address ? 30 : 0);
    size_t size = (size_t)(p + 4 - msg);
    put32(msg + 4, size - HEADER_SIZE);
    return send_all(fd, msg, size);
}

static int lookup(int fd, const unsigned char *header, const char *host, uint32_t iface, int protocols) {
    struct addrinfo hints = { .ai_socktype = SOCK_STREAM,
        .ai_family = protocols == 1 ? AF_INET : protocols == 2 ? AF_INET6 : AF_UNSPEC };
    struct addrinfo *list = NULL;
    int rc = getaddrinfo(host, NULL, &hints, &list);
#ifdef DNS_TRACE
    fprintf(stderr, "resolver family=%d rc=%d errno=%d (%s)\n", hints.ai_family, rc, errno, gai_strerror(rc));
#endif
    atomic_fetch_add(&lookups, 1);
    if (rc == 0) atomic_fetch_add(&successes, 1);
    int result = 0;
    for (int bit = 1; bit <= 2 && !result; bit <<= 1) {
        if (!(protocols & bit)) continue;
        int family = bit == 1 ? AF_INET : AF_INET6;
        int type = bit == 1 ? TYPE_A : TYPE_AAAA;
        const void *address = NULL;
        for (const struct addrinfo *p = list; p; p = p->ai_next) {
            if (p->ai_family != family) continue;
            if (address && (result = reply(fd, header, host, iface, type, address, 0, 1))) break;
            if (family == AF_INET) address = &((struct sockaddr_in *)p->ai_addr)->sin_addr;
            else address = &((struct sockaddr_in6 *)p->ai_addr)->sin6_addr;
        }
        int error = address ? 0 : rc == EAI_AGAIN ? TIMEOUT : rc == EAI_NONAME ? NO_NAME : NO_RECORD;
        if (!result) result = reply(fd, header, host, iface, type, address, error, bit == 1 && (protocols & 2));
    }
    if (list) freeaddrinfo(list);
    return result;
}

static int request(int fd, int *shared) {
    unsigned char header[HEADER_SIZE], data[8192];
    int status_fd = -1;
    int failed = read_exact(fd, header, sizeof(header), &status_fd);
    uint32_t length = failed ? 0 : get32(header + 4);
    if (failed || get32(header) != 1 || length > sizeof(data) || read_exact(fd, data, length, &status_fd)) {
        if (status_fd >= 0) close(status_fd);
        return -1;
    }
    uint32_t op = get32(header + 12), flags = get32(header + 8);
    atomic_fetch_add(&requests, 1);
#ifdef DNS_TRACE
    fprintf(stderr, "op=%u flags=%u length=%u shared=%d status=%d\n", op, flags, length, *shared, status_fd >= 0);
#endif
    int error = 0, protocols = 0, neg_qtype = 0;
    uint32_t iface = 0;
    const char *host = NULL;
    if (op == CANCEL) {
        /* All callbacks for this context are written before the next request. */
        if (status_fd >= 0) close(status_fd);
        return 0;
    } else if (op == CONNECTION || op == DELEGATE) {
        *shared = 1;
    } else if (op == PROPERTY) {
        if (length != sizeof("DaemonVersion") || memcmp(data, "DaemonVersion", length)) error = UNSUPPORTED;
    } else if (op == ADDRINFO || op == QUERY) {
        size_t offset = *shared || status_fd >= 0 ? 1 : 0;
        size_t start = offset + (op == QUERY ? 8 : 12);
        const unsigned char *end = length > start ? memchr(data + start, 0, length - start) : NULL;
        if (!end || (offset && data[0]) || end == data + start || end - (data + start) > 254) {
            error = BAD_PARAM;
        } else {
            host = (const char *)data + start;
            iface = get32(data + offset + 4);
            if (op == QUERY) {
                if (data + length - end < 5) error = BAD_PARAM;
                else {
                    uint32_t question = get32(end + 1);
                    uint16_t qtype = (uint16_t)(question >> 16);
                    uint16_t qclass = (uint16_t)(question & 0xffff);
                    if (qclass != 1) error = UNSUPPORTED;
                    else if (qtype == TYPE_A) protocols = 1;
                    else if (qtype == TYPE_AAAA) protocols = 2;
                    else neg_qtype = qtype;
                }
            } else {
                protocols = get32(data + offset + 8) & 3;
                if (!protocols) protocols = 3;
            }
        }
    } else error = UNSUPPORTED;
    unsigned char status[4];
    put32(status, error);
    if (!(flags & NO_ERROR_SOCKET)) failed = send_all(status_fd >= 0 ? status_fd : fd, status, 4);
    if (status_fd >= 0) close(status_fd);
    if (failed || error || (flags & NO_REPLY)) return failed;
    if (op == PROPERTY) {
        unsigned char response[8];
        put32(response, 4);
        put32(response + 4, 1);
        return send_all(fd, response, sizeof(response));
    }
    if (neg_qtype && host) return reply(fd, header, host, iface, neg_qtype, NULL, NO_RECORD, 0);
    return host ? lookup(fd, header, host, iface, protocols) : 0;
}

static void *client(void *arg) {
    int fd = (int)(intptr_t)arg, shared = 0;
    while (request(fd, &shared) == 0) {}
    close(fd);
    atomic_fetch_sub(&clients, 1);
    return NULL;
}

int main(int argc, char **argv) {
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    if (argc != 2 || strlen(argv[1]) >= sizeof(addr.sun_path)) return 2;
    strcpy(addr.sun_path, argv[1]);
    umask(0077);
    signal(SIGPIPE, SIG_IGN);
    int server = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (server < 0 || bind(server, (struct sockaddr *)&addr, sizeof(addr))) {
        perror("simulator DNS bind");
        return 1;
    }
    if (listen(server, 32)) { perror("listen"); unlink(argv[1]); return 1; }
    puts("IOS27_DNS_READY");
    fflush(stdout);
    /* The boot controller owns stdin. An unplug or EOF ends the service. */
    struct pollfd fds[] = { { STDIN_FILENO, POLLIN, 0 }, { server, POLLIN, 0 } };
    for (;;) {
        int n = poll(fds, 2, -1);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 || fds[0].revents || !(fds[1].revents & POLLIN)) break;
        int fd = accept4(server, NULL, NULL, SOCK_CLOEXEC);
        if (fd < 0) { if (errno == EINTR) continue; break; }
        atomic_fetch_add(&accepted, 1);
        pthread_t thread;
        if (atomic_fetch_add(&clients, 1) >= MAX_CLIENTS ||
                pthread_create(&thread, NULL, client, (void *)(intptr_t)fd)) {
            atomic_fetch_sub(&clients, 1);
            close(fd);
        } else pthread_detach(thread);
    }
    close(server);
    unlink(argv[1]);
    printf("IOS27_DNS connections=%u requests=%u lookups=%u resolved=%u\n",
           atomic_load(&accepted), atomic_load(&requests), atomic_load(&lookups), atomic_load(&successes));
    return 0;
}

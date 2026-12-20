/* A/AAAA lookups for the simulator's libsystem_dnssd. The Android resolver
 * applies the host app's network selection and private DNS configuration, and
 * falls back to direct RFC 1035 UDP DNS (IOS27_DNS_SERVERS / 1.1.1.1 / 8.8.8.8)
 * when Android's system_server / dnsproxyd is paused in OneOS fullscreen mode.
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
#include <stdlib.h>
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
static atomic_uint udp_txid = 1;

static uint32_t get32(const unsigned char *p) {
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return ntohl(value);
}

static void put32(unsigned char *p, uint32_t value) {
    value = htonl(value);
    memcpy(p, &value, sizeof(value));
}

static uint16_t get16(const unsigned char *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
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

/* Direct RFC 1035 UDP DNS fallback used when Android's system_server / dnsproxyd is paused. */
static size_t dns_skip_name(const unsigned char *pkt, size_t len, size_t off) {
    int hops = 0;
    while (off < len && hops++ < 64) {
        unsigned char c = pkt[off];
        if (c == 0) return off + 1;
        if ((c & 0xc0) == 0xc0) return (off + 2 <= len) ? (off + 2) : len;
        if (c > 63) return len;
        off += (size_t)c + 1;
    }
    return len;
}

static int udp_query_server(const char *server_ip, const char *host, int qtype,
                            unsigned char out_addrs[][16], int max_addrs, int *out_rcode) {
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(53);
    if (inet_pton(AF_INET, server_ip, &sa.sin_addr) != 1) return -1;

    unsigned char pkt[512];
    memset(pkt, 0, sizeof(pkt));
    uint16_t txid = (uint16_t)(atomic_fetch_add(&udp_txid, 1) ^ (unsigned)(uintptr_t)&pkt);
    pkt[0] = (unsigned char)(txid >> 8);
    pkt[1] = (unsigned char)(txid & 0xff);
    pkt[2] = 0x01; /* RD=1 */
    pkt[5] = 0x01; /* QDCOUNT=1 */
    size_t off = 12;
    const char *p = host;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t lab = dot ? (size_t)(dot - p) : strlen(p);
        if (lab == 0) { if (dot) { p = dot + 1; continue; } break; }
        if (lab > 63 || off + 1 + lab + 5 > sizeof(pkt)) return -1;
        pkt[off++] = (unsigned char)lab;
        memcpy(pkt + off, p, lab);
        off += lab;
        p = dot ? (dot + 1) : (p + lab);
    }
    if (off + 5 > sizeof(pkt)) return -1;
    pkt[off++] = 0;
    pkt[off++] = (unsigned char)((qtype >> 8) & 0xff);
    pkt[off++] = (unsigned char)(qtype & 0xff);
    pkt[off++] = 0;
    pkt[off++] = 1; /* IN */

    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) != 0 || send(s, pkt, off, 0) != (ssize_t)off) {
        close(s);
        return -1;
    }
    struct pollfd pfd = { .fd = s, .events = POLLIN };
    int prc = poll(&pfd, 1, 1500);
    if (prc <= 0 || !(pfd.revents & POLLIN)) {
        close(s);
        return -1;
    }
    unsigned char resp[1024];
    ssize_t rlen = recv(s, resp, sizeof(resp), 0);
    close(s);
    if (rlen < 12) return -1;
    if (get16(resp) != txid || (resp[2] & 0x80) == 0) return -1;

    int rcode = resp[3] & 0x0f;
    if (out_rcode) *out_rcode = rcode;
    uint16_t qdcount = get16(resp + 4);
    uint16_t ancount = get16(resp + 6);
    size_t pos = 12;
    for (uint16_t i = 0; i < qdcount && pos < (size_t)rlen; i++) {
        pos = dns_skip_name(resp, (size_t)rlen, pos);
        if (pos + 4 > (size_t)rlen) return 0;
        pos += 4;
    }
    int found = 0;
    size_t want_len = (qtype == TYPE_A) ? 4 : 16;
    for (uint16_t i = 0; i < ancount && pos < (size_t)rlen && found < max_addrs; i++) {
        pos = dns_skip_name(resp, (size_t)rlen, pos);
        if (pos + 10 > (size_t)rlen) break;
        uint16_t rtype = get16(resp + pos);
        uint16_t rclass = get16(resp + pos + 2);
        uint16_t rdlen = get16(resp + pos + 8);
        pos += 10;
        if (pos + rdlen > (size_t)rlen) break;
        if (rclass == 1 && rtype == (uint16_t)qtype && rdlen == want_len) {
            memcpy(out_addrs[found], resp + pos, want_len);
            found++;
        }
        pos += rdlen;
    }
    return found;
}

static int udp_resolve_type(const char *host, int qtype, unsigned char out_addrs[][16],
                            int max_addrs, int *out_rcode) {
    /* Try literal IP first */
    if (qtype == TYPE_A && inet_pton(AF_INET, host, out_addrs[0]) == 1) {
        if (out_rcode) *out_rcode = 0;
        return 1;
    }
    if (qtype == TYPE_AAAA && inet_pton(AF_INET6, host, out_addrs[0]) == 1) {
        if (out_rcode) *out_rcode = 0;
        return 1;
    }
    const char *env_servers = getenv("IOS27_DNS_SERVERS");
    char buf[256];
    const char *list[8];
    int nlist = 0;
    if (env_servers && *env_servers) {
        snprintf(buf, sizeof(buf), "%s", env_servers);
        char *save = NULL;
        for (char *tok = strtok_r(buf, ", ;", &save); tok && nlist < 6; tok = strtok_r(NULL, ", ;", &save)) {
            if (*tok) list[nlist++] = tok;
        }
    }
    list[nlist++] = "1.1.1.1";
    list[nlist++] = "8.8.8.8";

    int best_rcode = -1;
    for (int i = 0; i < nlist; i++) {
        int rcode = -1;
        int n = udp_query_server(list[i], host, qtype, out_addrs, max_addrs, &rcode);
        if (n > 0) {
            if (out_rcode) *out_rcode = 0;
            return n;
        }
        if (n == 0 && rcode >= 0) {
            best_rcode = rcode;
            if (rcode == 3) break; /* NXDOMAIN authoritative */
        }
    }
    if (out_rcode) *out_rcode = best_rcode;
    return 0;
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
    if (rc == 0) {
        atomic_fetch_add(&successes, 1);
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
            int error = address ? 0 : NO_RECORD;
            if (!result) result = reply(fd, header, host, iface, type, address, error, bit == 1 && (protocols & 2));
        }
        freeaddrinfo(list);
        return result;
    }
    if (list) freeaddrinfo(list);

    /* Fallback: direct RFC 1035 UDP DNS (works in OneOS fullscreen mode while system_server is paused). */
    int any_ok = 0;
    int result = 0;
    for (int bit = 1; bit <= 2 && !result; bit <<= 1) {
        if (!(protocols & bit)) continue;
        int type = bit == 1 ? TYPE_A : TYPE_AAAA;
        unsigned char addrs[8][16];
        int rcode = -1;
        int count = udp_resolve_type(host, type, addrs, 8, &rcode);
        if (count > 0) {
            any_ok = 1;
            for (int k = 0; k < count && !result; k++) {
                int more = (k + 1 < count) || (bit == 1 && (protocols & 2));
                result = reply(fd, header, host, iface, type, addrs[k], 0, more);
            }
        } else {
            int error = (rcode == 3) ? NO_NAME : (rcode == 0) ? NO_RECORD : TIMEOUT;
            result = reply(fd, header, host, iface, type, NULL, error, bit == 1 && (protocols & 2));
        }
    }
    if (any_ok) atomic_fetch_add(&successes, 1);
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

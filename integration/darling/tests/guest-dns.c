/* Verify the public resolver and a read-only HTTP request through the simulator. */
#include <errno.h>
#include <netdb.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    alarm(22);
    const struct addrinfo hints = { .ai_socktype = SOCK_STREAM, .ai_family = AF_UNSPEC };
    struct addrinfo *list = NULL;
    int status = getaddrinfo("example.com", "80", &hints, &list);
    if (status || !list) {
        fprintf(stderr, "example.com getaddrinfo=%d errno=%d\n", status, errno);
        return 1;
    }
    int v4 = 0, v6 = 0, fd = -1;
    for (const struct addrinfo *p = list; p; p = p->ai_next) {
        v4 += p->ai_family == AF_INET;
        v6 += p->ai_family == AF_INET6;
    }
    printf("DARWIN_DNS_OK IPv4=%d IPv6=%d\n", v4, v6);
    for (const struct addrinfo *p = list; p; p = p->ai_next) {
        fd = socket(p->ai_family, SOCK_STREAM, 0);
        if (fd < 0) continue;
        const struct timeval timeout = { .tv_sec = 4 };
        if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0 &&
                setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0 &&
                connect(fd, p->ai_addr, p->ai_addrlen) == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(list);
    if (fd < 0) { perror("example.com connect"); return 2; }
    static const char request[] = "GET / HTTP/1.0\r\nHost: example.com\r\nConnection: close\r\n\r\n";
    size_t offset = 0;
    while (offset < sizeof(request) - 1) {
        ssize_t n = write(fd, request + offset, sizeof(request) - 1 - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 3;
        offset += n;
    }
    char response[8192];
    offset = 0;
    while (offset < sizeof(response) - 1) {
        ssize_t n = read(fd, response + offset, sizeof(response) - 1 - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        offset += n;
    }
    close(fd);
    response[offset] = 0;
    int code = 0;
    const char *body = strstr(response, "\r\n\r\n");
    if (!body || sscanf(response, "HTTP/1.%*d %d", &code) != 1) return 4;
    printf("HTTP status=%d bytes=%zu\n", code, offset);
    if (code != 200 || !strstr(body, "Example Domain")) return 5;
    puts("DARWIN_PUBLIC_HTTP_OK");
    return 0;
}

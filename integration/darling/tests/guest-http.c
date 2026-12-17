/* One fixed HTTP request to the local development fixture over adb reverse. */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

int main(void) {
    const char *expected = getenv("IOS27_HTTP_MARKER");
    if (!expected || strlen(expected) != 32) return 1;
    struct sockaddr_in endpoint = { .sin_family = AF_INET, .sin_port = htons(42827),
                                    .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    endpoint.sin_len = sizeof(endpoint);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 2; }
    struct timeval timeout = { .tv_sec = 6 };
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
            connect(fd, (struct sockaddr *)&endpoint, sizeof(endpoint))) {
        perror("HTTP connection"); return 3;
    }
    const char request[] = "GET /ios27 HTTP/1.0\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    size_t pos = 0;
    while (pos < sizeof(request) - 1) {
        ssize_t n = write(fd, request + pos, sizeof(request) - 1 - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { perror("HTTP write"); return 4; }
        pos += n;
    }
    char response[4096];
    pos = 0;
    while (pos < sizeof(response) - 1) {
        ssize_t n = read(fd, response + pos, sizeof(response) - 1 - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { perror("HTTP read"); return 5; }
        if (!n) break;
        pos += n;
    }
    close(fd);
    response[pos] = 0;
    char *body = strstr(response, "\r\n\r\n");
    if (!body || strncmp(response, "HTTP/1.0 200 ", 13) ||
            pos != (size_t)(body + 4 - response) + 32 || memcmp(body + 4, expected, 32)) return 6;
    puts("DARWIN_HTTP_OK status=200 bytes=32");
    return 0;
}

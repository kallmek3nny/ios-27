/* Receive the simulator's local syslog datagrams during a bounded boot. */
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	if (argc != 2 || strlen(argv[1]) >= sizeof(address.sun_path))
		return 2;
	strcpy(address.sun_path, argv[1]);
	int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0 || bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0) {
		perror("simulator syslog socket");
		return 1;
	}
	fputs("ios27 syslog ready\n", stderr);
	for (;;) {
		char data[2048];
		ssize_t received = recv(fd, data, sizeof(data), 0);
		if (received < 0 && errno == EINTR)
			continue;
		if (received < 0) {
			perror("simulator syslog receive");
			return 1;
		}
		/* The simple log payload begins with a 104-byte binary header. */
		if (received > 104) {
			const char *text = data + 104;
			fprintf(stderr, "%.*s\n", (int)received - 104, text);
		}
	}
}

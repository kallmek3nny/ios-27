/* Probe libSystem's ABI and verify that a rejected open cannot change a file. */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef int (*authenticated_open_t)(int, const char *, int, int);

int main(void)
{
	authenticated_open_t authenticated = (authenticated_open_t)dlsym(RTLD_DEFAULT, "openat_authenticated_np");
	if (!authenticated) {
		fprintf(stderr, "openat_authenticated_np is missing\n");
		return 1;
	}
	char name[] = "/tmp/ios27-auth-open-XXXXXX";
	int fd = mkstemp(name);
	if (fd < 0) return 2;
	int result = 3;
	if (write(fd, "data", 4) != 4) goto done;
	struct { int flags, authfd, error; } cases[] = {
		{O_CREAT | O_RDONLY, -1, EINVAL}, {O_RDONLY, -2, EBADF},
		{O_WRONLY, -1, EINVAL}, {O_RDWR, fd, EINVAL}, {O_TRUNC, -1, EINVAL},
		{O_RDONLY, -1, ENOTSUP}, {O_RDONLY, fd, ENOTSUP},
	};
	unsigned count = sizeof(cases) / sizeof(cases[0]);
	for (unsigned i = 0; i < count; ++i) {
		errno = 0;
		int rc = authenticated(AT_FDCWD, name, cases[i].flags, cases[i].authfd);
		if (rc != -1 || errno != cases[i].error) {
			fprintf(stderr, "case %u returned %d errno=%d\n", i, rc, errno);
			if (rc >= 0) close(rc);
			goto done;
		}
	}
	char buf[5];
	if (pread(fd, buf, sizeof(buf), 0) != 4 || memcmp(buf, "data", 4)) goto done;
	printf("DARWIN_AUTH_OPEN_OK errors=%u contents=unchanged\n", count);
	result = 0;
done:
	close(fd);
	unlink(name);
	return result;
}

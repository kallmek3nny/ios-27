/* Exercise Apple's simulator stubs and the Darwin adapter against a private file. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <unistd.h>

extern int guarded_open_np(const char*, const uint64_t*, unsigned, int, ...);
extern int guarded_close_np(int, const uint64_t*);
extern int change_fdguard_np(int, const uint64_t*, unsigned, const uint64_t*, unsigned, int*);
extern ssize_t guarded_write_np(int, const uint64_t*, const void*, size_t);
extern ssize_t guarded_pwrite_np(int, const uint64_t*, const void*, size_t, off_t);
extern ssize_t guarded_writev_np(int, const uint64_t*, const struct iovec*, int);

#define CHECK(expr) do { ++checks; if (!(expr)) { \
	fprintf(stderr, "guarded I/O failed at line %d: %s, errno=%d\n", __LINE__, #expr, errno); \
	return 1; } } while (0)

int main(void)
{
	char path[] = "/tmp/ios27-guard-XXXXXX";
	int checks = 0, saved = 0;
	uint64_t id = UINT64_C(0xfa00123456789abc), other = id ^ (UINT64_C(1) << 45);
	const unsigned flags = 1 | 2 | 16; /* GUARD_CLOSE | GUARD_DUP | GUARD_WRITE */
	int plain = mkstemp(path);
	CHECK(plain >= 0);
	int fd = guarded_open_np(path, &id, flags, O_RDWR);
	CHECK(unlink(path) == 0);
	CHECK(fd >= 0);
	CHECK(fcntl(fd, F_GETFD) == FD_CLOEXEC);
	CHECK(guarded_write_np(fd, &id, "abcd", 4) == 4);
	CHECK(guarded_pwrite_np(fd, &other, "X", 1, 0) == -1 && errno == EPERM);
	CHECK(guarded_close_np(fd, &other) == -1 && errno == EPERM);
	CHECK(guarded_pwrite_np(fd, &id, "12", 2, 1) == 2);
	CHECK(lseek(fd, 0, SEEK_CUR) == 4);
	struct iovec vec[] = { { (void*)"e", 1 }, { (void*)"f", 1 } };
	CHECK(guarded_writev_np(fd, &id, vec, 2) == 2);
	char buf[8] = {0};
	CHECK(pread(plain, buf, sizeof(buf), 0) == 6 && !memcmp(buf, "a12def", 6));
	CHECK(change_fdguard_np(fd, &id, flags, &other, 2, NULL) == 0);
	CHECK(guarded_write_np(fd, &id, "?", 1) == -1 && errno == EPERM);
	CHECK(guarded_close_np(fd, &other) == 0);
	CHECK(dup2(plain, fd) == fd);
	CHECK(guarded_pwrite_np(fd, &other, "?", 1, 0) == -1 && errno == EINVAL);
	CHECK(change_fdguard_np(fd, NULL, 0, &id, flags, &saved) == 0 && saved == 0);
	CHECK(change_fdguard_np(fd, &id, flags, NULL, 0, &saved) == 0);
	CHECK(fcntl(fd, F_GETFD) == 0);
	CHECK(close(fd) == 0 && close(plain) == 0);
	printf("DARWIN_GUARDED_IO_OK checks=%d\n", checks);
	return 0;
}

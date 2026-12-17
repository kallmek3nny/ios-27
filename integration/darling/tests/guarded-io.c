#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

typedef pthread_mutex_t libsimple_lock_t;
#define LIBSIMPLE_LOCK_INITIALIZER PTHREAD_MUTEX_INITIALIZER
#define libsimple_lock_lock pthread_mutex_lock
#define libsimple_lock_unlock pthread_mutex_unlock
#define libsimple_lock_init(lock) pthread_mutex_init(lock, NULL)
#define CANCELATION_POINT() ((void)0)
#define LINUX_F_GETFD F_GETFD
#define LINUX_F_SETFD F_SETFD
#define LL_ARG(x) (x)
#define LINUX_SYSCALL(n, ...) ({ long rc_ = syscall(n, __VA_ARGS__); rc_ < 0 ? -errno : rc_; })
#define LINUX_SYSCALL1 LINUX_SYSCALL
#define LINUX_SYSCALL2 LINUX_SYSCALL
#define LINUX_SYSCALL3 LINUX_SYSCALL
#define errno_linux_to_bsd(err) (err)
#define __simple_kprintf(...) ((void)0)
#define __simple_abort abort
#define nofile_limit_check_new(fd) (fd)
#define nofile_limit_exceeded(fd) 0
#define bpf_device_close(fd) ((void)0)
#define bpf_device_dup(a, b) ((void)0)
#define bpf_device_fd_count 0
#define bpf_device_write(fd, mem, len, ret) 0
typedef struct { int (*kqueue_close)(int); void (*kqueue_closed_fd)(int); } *_libkernel_functions_t;
_libkernel_functions_t _libkernel_functions;
long sys_close_nocancel(int);
long close_internal(int);
long close_with_guard(int, const uint64_t*);
long sys_write_nocancel(int, const void*, int);
long sys_pwrite_nocancel(int, const void*, int, long long);
long sys_writev_nocancel(int, struct iovec*, unsigned);
long sys_pwritev_nocancel(int, struct iovec*, unsigned, long long);
static long sys_open_nocancel(const char* path, int flags, unsigned mode) {
	int fd = open(path, flags, mode);
	return fd < 0 ? -errno : fd;
}
static long sys_kqueue(void) { return open("/dev/null", O_RDWR); }
#include "adapter.inc"

static int checks;
#define CHECK(expr) do { ++checks; if (!(expr)) { \
	fprintf(stderr, "guarded I/O check failed at %d: %s\n", __LINE__, #expr); exit(1); } } while (0)

int main(void) {
	const uint64_t id = UINT64_C(0x123456789abcdef0), other = id ^ (UINT64_C(1) << 53), zero = 0;
	const unsigned flags = 1 | 2 | 16;
	char bytes[16] = {0};
	struct iovec vec[] = { { (void*)"e", 1 }, { (void*)"f", 1 } };
	CHECK(sys_guarded_open_np("file", NULL, 0, O_RDWR, 0) == -EINVAL);
	CHECK(sys_guarded_open_np("file", NULL, flags, O_RDWR, 0) == -EFAULT);
	CHECK(sys_guarded_open_np("file", &zero, flags, O_RDWR, 0) == -EINVAL);
	CHECK(sys_guarded_open_np("file", &id, flags, O_RDWR, 0) == -ENOENT);
	int fd = sys_guarded_open_np("file", &id, flags, O_CREAT | O_RDWR, 0600);
	CHECK(fd >= 0 && fcntl(fd, F_GETFD) == FD_CLOEXEC);
	CHECK(sys_close(fd) == -EPERM && sys_dup(fd) == -EPERM);
	CHECK(sys_dup2(STDOUT_FILENO, fd) == -EPERM);
	CHECK(sys_write(fd, "!", 1) == -EPERM && sys_pwrite(fd, "!", 1, 0) == -EPERM);
	CHECK(sys_writev(fd, vec, 2) == -EPERM && sys_pwritev(fd, vec, 2, 0) == -EPERM);
	CHECK(sys_guarded_write_np(fd, &id, "abcd", 4) == 4);
	CHECK(sys_guarded_write_np(fd, &other, "!", 1) == -EPERM);
	CHECK(sys_guarded_pwrite_np(fd, &other, "!", 1, 0) == -EPERM);
	CHECK(sys_guarded_close_np(fd, &other) == -EPERM);
	CHECK(sys_guarded_pwrite_np(fd, &id, "12", 2, 1) == 2 && lseek(fd, 0, SEEK_CUR) == 4);
	CHECK(sys_guarded_pwrite_np(fd, &id, "!", 1, -1) == -EINVAL);
	CHECK(sys_guarded_pwrite_np(fd, &id, "!", (size_t)INT_MAX + 1, 0) == -EINVAL);
	CHECK(sys_guarded_writev_np(fd, &id, vec, 0) == -EINVAL);
	CHECK(sys_guarded_writev_np(fd, &id, vec, 2) == 2);
	CHECK(pread(fd, bytes, sizeof(bytes), 0) == 6 && !memcmp(bytes, "a12def", 6));
	const off_t high = (1LL << 32) + 91;
	CHECK(sys_guarded_pwrite_np(fd, &id, "z", 1, high) == 1);
	CHECK(pread(fd, bytes, 1, high) == 1 && bytes[0] == 'z' && lseek(fd, 0, SEEK_CUR) == 6);
	CHECK(sys_change_fdguard_np(fd, &id, 2, &other, 2, NULL) == -EPERM);
	CHECK(sys_change_fdguard_np(fd, &other, flags, NULL, 0, NULL) == -EPERM);
	CHECK(sys_change_fdguard_np(fd, &id, flags, &other, 2, NULL) == 0);
	CHECK(sys_guarded_write_np(fd, &id, "!", 1) == -EPERM);
	CHECK(sys_write(fd, "g", 1) == 1);
	CHECK(sys_dup2(-1, fd) == -EBADF);
	CHECK(sys_guarded_close_np(fd, &other) == 0);
	CHECK(sys_guarded_close_np(fd, &other) == -EBADF);
	CHECK(sys_guarded_close_np(-1, &id) == -EBADF);
	int reused = open("file", O_RDWR);
	CHECK(reused == fd && sys_guarded_pwrite_np(reused, &other, "!", 1, 0) == -EINVAL);
	int saved = 0;
	CHECK(sys_change_fdguard_np(fd, NULL, 0, &id, flags, &saved) == 0 && saved == 0);
	CHECK(sys_change_fdguard_np(fd, &id, flags, NULL, 0, &saved) == 0 && fcntl(fd, F_GETFD) == 0);
	CHECK(sys_change_fdguard_np(fd, NULL, 0, &id, 2, NULL) == 0 && sys_close(fd) == 0);
	fd = sys_guarded_open_np("file", &id, 2, O_RDONLY, 0);
	CHECK(sys_guarded_pwrite_np(fd, &id, "z", 1, 0) == -EBADF);
	CHECK(sys_dup2(STDIN_FILENO, fd) == fd && sys_guarded_close_np(fd, &id) == -EINVAL);
	CHECK(sys_close(fd) == 0);
	int queue = sys_guarded_kqueue_np(&id, flags);
	CHECK(queue >= 0 && sys_guarded_close_np(queue, &other) == -EPERM);
	pid_t child = fork();
	CHECK(child >= 0);
	if (!child) {
		guard_table_postfork_child();
		_exit(fcntl(queue, F_GETFD) == -1 && errno == EBADF ? 0 : 1);
	}
	int status;
	CHECK(waitpid(child, &status, 0) == child && status == 0);
	CHECK(sys_guarded_close_np(queue, &id) == 0);
	long page = sysconf(_SC_PAGESIZE);
	char* area = mmap(NULL, page * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(area != MAP_FAILED && mprotect(area + page, page, PROT_NONE) == 0);
	CHECK(sys_guarded_open_np("file", (void*)(area + page - 3), flags, O_RDWR, 0) == -EFAULT);
	memcpy(area + 1, &id, sizeof(id));
	fd = sys_guarded_open_np("file", (void*)(area + 1), flags, O_RDWR, 0);
	CHECK(fd >= 0 && munmap(area, page * 2) == 0 && sys_guarded_close_np(fd, &id) == 0);
	CHECK(unlink("file") == 0);
	printf("GUARDED_IO_OK checks=%d\n", checks);
	return 0;
}

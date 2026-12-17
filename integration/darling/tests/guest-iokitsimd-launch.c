/* Simulator-side launcher for Apple's macOS iokitsimd service. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
	const char *runtime_root = getenv("DYLD_ROOT_PATH");
	if (runtime_root == NULL || runtime_root[0] == '\0') {
		fputs("ios27-iokitsimd-launch: DYLD_ROOT_PATH is required\n", stderr);
		return 2;
	}

	size_t length = strlen(runtime_root) + sizeof("/usr/sbin/iokitsimd");
	char *program = malloc(length);
	if (program == NULL) {
		perror("ios27-iokitsimd-launch: malloc");
		return 3;
	}
	if (snprintf(program, length, "%s/usr/sbin/iokitsimd", runtime_root) < 0) {
		fputs("ios27-iokitsimd-launch: could not format the daemon path\n", stderr);
		return 4;
	}

	if (unsetenv("DYLD_ROOT_PATH") != 0) {
		perror("ios27-iokitsimd-launch: unsetenv");
		return 5;
	}

	char *const arguments[] = { program, NULL };
	fprintf(stderr, "ios27-iokitsimd-launch: executing %s with host dyld\n", program);
	execv(program, arguments);
	int error = errno;
	fprintf(stderr, "ios27-iokitsimd-launch: execv(%s): %s\n", program, strerror(error));
	return error > 0 && error < 126 ? error : 126;
}

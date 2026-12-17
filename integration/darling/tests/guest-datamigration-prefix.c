/* Expose the simulator's DataMigration bundle to host-side XPC resolution. */
#include <errno.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	const char *directory = "/System/Library/PrivateFrameworks";
	const char *link = "/System/Library/PrivateFrameworks/DataMigration.framework";
	if (argc < 3)
		return 2;
	if (mkdir(directory, 0755) < 0 && errno != EEXIST) {
		perror(directory);
		return 1;
	}
	if (symlink(argv[1], link) < 0) {
		perror(link);
		return 1;
	}
	execv(argv[2], argv + 2);
	perror(argv[2]);
	return 1;
}

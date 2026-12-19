/* Verify Darwin BSD syscall 284 (access_extended / accessx_np) on ARM64 iOS Simulator. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

extern int accessx_np(const struct accessx_descriptor *descs, size_t size, int *results, uid_t uid);

#define CHECK(expr) do { \
	++checks; \
	if (!(expr)) { \
		fprintf(stderr, "access_extended probe failed at line %d: %s (errno=%d)\n", __LINE__, #expr, errno); \
		rc = 1; \
		goto cleanup; \
	} \
} while (0)

int main(void)
{
	int checks = 0;
	int rc = 0;
	char rw_path[] = "/tmp/ios27-accx-rw-XXXXXX";
	char ro_path[] = "/tmp/ios27-accx-ro-XXXXXX";
	const char *missing_path = "/tmp/ios27-accx-does-not-exist-999999";

	int rw_fd = mkstemp(rw_path);
	int ro_fd = mkstemp(ro_path);
	if (rw_fd < 0 || ro_fd < 0) {
		fprintf(stderr, "mkstemp failed errno=%d\n", errno);
		return 2;
	}
	close(rw_fd);
	close(ro_fd);
	CHECK(chmod(rw_path, 0600) == 0);
	CHECK(chmod(ro_path, 0400) == 0);
	unlink(missing_path);

	/* 1. Multi-entry table with chained ad_name_offset==0 descriptors + extended flags */
	unsigned char buf[1024];
	memset(buf, 0, sizeof(buf));
	struct accessx_descriptor *d = (struct accessx_descriptor *)buf;
	const size_t n_descs = 6;
	size_t off = n_descs * sizeof(struct accessx_descriptor);

	size_t off_rw = off;
	memcpy(buf + off, rw_path, strlen(rw_path) + 1);
	off += strlen(rw_path) + 1;

	size_t off_ro = off;
	memcpy(buf + off, ro_path, strlen(ro_path) + 1);
	off += strlen(ro_path) + 1;

	size_t off_missing = off;
	memcpy(buf + off, missing_path, strlen(missing_path) + 1);
	off += strlen(missing_path) + 1;

	/* Entry 0: rw_path _READ_OK | _WRITE_OK -> 0 */
	d[0].ad_name_offset = (unsigned int)off_rw;
	d[0].ad_flags = _READ_OK | _WRITE_OK;
	/* Entry 1: chained (offset 0) rw_path _DELETE_OK -> 0 */
	d[1].ad_name_offset = 0;
	d[1].ad_flags = _DELETE_OK;
	/* Entry 2: ro_path _READ_OK -> 0 */
	d[2].ad_name_offset = (unsigned int)off_ro;
	d[2].ad_flags = _READ_OK;
	/* Entry 3: chained (offset 0) ro_path _WRITE_OK -> EACCES */
	d[3].ad_name_offset = 0;
	d[3].ad_flags = _WRITE_OK;
	/* Entry 4: chained (offset 0) ro_path _RATTR_OK -> 0 */
	d[4].ad_name_offset = 0;
	d[4].ad_flags = _RATTR_OK;
	/* Entry 5: missing_path R_OK -> ENOENT */
	d[5].ad_name_offset = (unsigned int)off_missing;
	d[5].ad_flags = R_OK;

	int results[6];
	for (int i = 0; i < 6; i++) results[i] = -1;

	errno = 0;
	CHECK(accessx_np(d, off, results, (uid_t)-1) == 0);
	CHECK(results[0] == 0);
	CHECK(results[1] == 0);
	CHECK(results[2] == 0);
	CHECK(results[3] == EACCES);
	CHECK(results[4] == 0);
	CHECK(results[5] == ENOENT);

	/* 2. Parameter boundary checks matching XNU */
	errno = 0;
	CHECK(accessx_np(d, sizeof(struct accessx_descriptor), results, (uid_t)-1) == -1 && errno == EINVAL);

	errno = 0;
	CHECK(accessx_np(d, ACCESSX_MAX_TABLESIZE + 1, results, (uid_t)-1) == -1 && errno == ENOMEM);

	/* First entry with offset 0 must fail with EINVAL */
	struct accessx_descriptor bad_first[2];
	memset(bad_first, 0, sizeof(bad_first));
	bad_first[0].ad_name_offset = 0;
	bad_first[0].ad_flags = F_OK;
	errno = 0;
	CHECK(accessx_np(bad_first, sizeof(bad_first), results, (uid_t)-1) == -1 && errno == EINVAL);

	printf("DARWIN_ACCESS_EXTENDED_OK checks=%d\n", checks);

cleanup:
	chmod(ro_path, 0600);
	unlink(rw_path);
	unlink(ro_path);
	return rc;
}

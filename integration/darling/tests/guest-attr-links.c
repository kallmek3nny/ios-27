/* The unmasked record format used by Foundation's atomic writes on 24A434. */
#include <fcntl.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <unistd.h>

#define REQUIRE(condition) do { if (!(condition)) { \
    fprintf(stderr, "attribute check line %d failed for %s (fd=%d errno=%d)\n", \
            __LINE__, name, descriptor, errno); return 0; } } while (0)

struct record {
    uint32_t length, type, mode;
    attrreference_t path;
    uint32_t links;
    char text[1024];
};

static int verify(const char *name, int descriptor, int directory, uint32_t links) {
    struct attrlist query = { .bitmapcount = ATTR_BIT_MAP_COUNT,
        .commonattr = ATTR_CMN_OBJTYPE | ATTR_CMN_ACCESSMASK | ATTR_CMN_FULLPATH,
        .dirattr = directory ? ATTR_DIR_LINKCOUNT : 0, .fileattr = directory ? 0 : ATTR_FILE_LINKCOUNT };
    struct record r = {0};
    struct stat st;
    REQUIRE(stat(name, &st) == 0);
    REQUIRE((descriptor < 0 ? getattrlist(name, &query, &r, sizeof(r), FSOPT_NOFOLLOW) :
            fgetattrlist(descriptor, &query, &r, sizeof(r), 0)) == 0);
    size_t n = r.path.attr_length;
    REQUIRE(r.type == (directory ? 2u : 1u));
    REQUIRE(r.links == links && (directory || r.links == st.st_nlink));
    REQUIRE((r.mode & 07777) == (st.st_mode & 07777));
    REQUIRE(r.path.attr_dataoffset == (int32_t)(sizeof(r.path) + sizeof(r.links)));
    REQUIRE(n > 0 && n <= sizeof(r.text) && !r.text[n-1]);
    REQUIRE(r.length == 24 + ((n + 3) & ~(size_t)3));
    struct stat resolved;
    REQUIRE(stat(r.text, &resolved) == 0 && st.st_dev == resolved.st_dev && st.st_ino == resolved.st_ino);
    uint32_t partial[2] = {0, 0x12345678};
    REQUIRE(!getattrlist(name, &query, partial, 4, FSOPT_REPORT_FULLSIZE));
    REQUIRE(partial[0] == r.length && partial[1] == 0x12345678);
    return 1;
}

int main(void) {
    char name[] = "/tmp/ios27-attr-XXXXXX";
    int fd = mkstemp(name);
    if (fd < 0) return 2;
    char alias[sizeof(name) + 8];
    snprintf(alias, sizeof(alias), "%s.link", name);
    int ok = verify(name, -1, 0, 1) && verify(name, fd, 0, 1);
    unsigned expected = 0;
    if (!link(name, alias)) {
        // Darling's linkat can copy on Android when the filesystem rejects
        // hard links. Check the metadata of the objects actually created.
        struct stat original, second;
        if (!stat(name, &original) && !stat(alias, &second)) {
            expected = original.st_dev == second.st_dev && original.st_ino == second.st_ino ? 2 : 1;
            ok = ok && verify(alias, -1, 0, expected) && verify(name, fd, 0, expected);
        } else ok = 0;
        unlink(alias);
    } else { perror("link"); ok = 0; }
    close(fd);
    unlink(name);
    char directory[] = "/tmp/ios27-dir-XXXXXX";
    if (!mkdtemp(directory)) return 3;
    int dir_ok = verify(directory, -1, 1, 1);
    if (rmdir(directory) || !ok || !dir_ok) return 4;
    printf("DARWIN_ATTR_LINKS_OK second=%s links=%u dir=1 path=verified partial=bounded\n",
           expected == 2 ? "hardlink" : "copy", expected);
    return 0;
}

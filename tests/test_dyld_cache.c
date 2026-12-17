/* Phase 27b: dyld shared cache reader and slide-info v2/v3/v5 rebaser.
 *
 * Fixtures are synthetic caches built here from the documented dyld
 * cache_format.h structures (no Apple bytes). A separate CTest cross-checks
 * the same fixture against tools/apple-cache-audit.py and `ios27 cache-info`.
 *
 * usage: test_dyld_cache            run all tests
 *        test_dyld_cache --emit DIR write the arm64 simulator fixture pair
 */
#include "ios27/dyld_cache.h"
#include "ios27/platform_memory.h"
#include "ios27/dyld_paths.h"
#include "ios27/inventory.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__)
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define REGION UINT64_C(0x180000000)
#define REGION_SIZE UINT64_C(0x100000)
#define MAX_SLIDE UINT64_C(0x10000000)
#define SUB_VM UINT64_C(0x40000)
#define MAIN_SIZE 0x10000u
#define SUB_SIZE 0x4000u
#define DATA_OFF 0x4000u
#define DATA_SIZE 0x8000u
#define DATA_ADDR (REGION + DATA_OFF)
#define SLIDE_OFF 0xc100u
#define PAGE 0x4000u
#define PATCH_OFF 0x1000u
#define PATCH_ADDR (REGION + SUB_VM + PATCH_OFF)
#define PATCH_SIZE 0x400u
#define SUB_IMAGE_OFF 0x2000u

typedef struct {
    uint8_t *main;
    uint8_t *sub;
    unsigned version;
} fixture;

typedef struct {
    uint32_t off;        /* offset within DATA mapping */
    unsigned kind;       /* 0 plain, 1 null, 2 auth */
    uint64_t target;     /* unslid target (plain/auth) */
    uint64_t high;       /* high byte tag already positioned at 56..63 */
    unsigned key, addr_div;
    uint16_t div;
} expect;

static void w16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8u); }
static void w32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0u; i < 4u; ++i) p[i] = (uint8_t)(v >> (8u * i));
}
static void w64(uint8_t *p, uint64_t v) {
    w32(p, (uint32_t)v);
    w32(p + 4u, (uint32_t)(v >> 32u));
}
static uint32_t r32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}
static uint64_t r64(const uint8_t *p) {
    return (uint64_t)r32(p) | ((uint64_t)r32(p + 4u) << 32u);
}

static void header(uint8_t *p, unsigned arm64e, const uint8_t uuid[16],
                   uint32_t platform, unsigned simulator, uint32_t nmap) {
    memcpy(p, arm64e ? "dyld_v1  arm64e" : "dyld_v1   arm64", 16u);
    w32(p + 0x10u, 0x200u);
    w32(p + 0x14u, nmap);
    memcpy(p + 0x58u, uuid, 16u);
    w32(p + 0xd8u, platform);
    w32(p + 0xdcu, simulator ? (1u << 9u) : 0u);
    w64(p + 0xe0u, REGION);
    w64(p + 0xe8u, REGION_SIZE);
    w64(p + 0xf0u, MAX_SLIDE);
}

static void mapping(uint8_t *row, uint64_t addr, uint64_t size, uint64_t off,
                    uint32_t maxp, uint32_t initp) {
    w64(row, addr); w64(row + 8u, size); w64(row + 16u, off);
    w32(row + 24u, maxp); w32(row + 28u, initp);
}

static void slide_row(uint8_t *row, uint64_t addr, uint64_t size, uint64_t off,
                      uint64_t slide_off, uint64_t slide_size, uint64_t flags,
                      uint32_t maxp, uint32_t initp) {
    w64(row, addr); w64(row + 8u, size); w64(row + 16u, off);
    w64(row + 24u, slide_off); w64(row + 32u, slide_size); w64(row + 40u, flags);
    w32(row + 48u, maxp); w32(row + 52u, initp);
}

static const char *const PATHS[3] = {
    "/usr/lib/libfixture.dylib",
    "/System/Library/Frameworks/Fixture.framework/Fixture",
    "/usr/lib/system/libsub.dylib",
};
static const uint64_t IMAGE_ADDR[3] = {
    REGION + 0x1000u, REGION + 0x2000u, REGION + SUB_VM + SUB_IMAGE_OFF,
};

static void image_segment(uint8_t *p, const char *name, uint64_t address,
                          uint64_t file_offset, uint32_t prot) {
    w32(p, 0x19u); /* LC_SEGMENT_64 */
    w32(p + 4u, 72u);
    memcpy(p + 8u, name, strlen(name));
    w64(p + 24u, address);
    w64(p + 32u, 0x400u);
    w64(p + 40u, file_offset);
    w64(p + 48u, 0x400u);
    w32(p + 56u, prot);
    w32(p + 60u, prot);
}

static void image_header(uint8_t *p, uint64_t address, uint64_t file_offset,
                         uint32_t platform, unsigned arm64e, unsigned split_data) {
    uint8_t *command = p + 32u;
    w32(p, 0xfeedfacfu);
    w32(p + 4u, 0x0100000cu);
    w32(p + 8u, arm64e ? 2u : 0u);
    w32(p + 12u, 6u); /* MH_DYLIB */
    w32(p + 16u, 2u + split_data);
    w32(p + 20u, 96u + split_data * 72u);
    image_segment(command, "__TEXT", address, file_offset, 5u);
    command += 72u;
    if (split_data) {
        image_segment(command, "__DATA", REGION + 0x8000u, 0x8000u, 3u);
        command += 72u;
    }
    w32(command, 0x32u); /* LC_BUILD_VERSION */
    w32(command + 4u, 24u);
    w32(command + 8u, platform);
}

static void image_dependency(uint8_t *header, uint32_t kind, const char *name) {
    uint32_t commands_size = r32(header + 20u);
    size_t length = strlen(name) + 1u;
    uint32_t command_size = (uint32_t)((24u + length + 7u) & ~(size_t)7u);
    uint8_t *command = header + 32u + commands_size;
    w32(command, kind);
    w32(command + 4u, command_size);
    w32(command + 8u, 24u);
    memcpy(command + 24u, name, length);
    w32(header + 16u, r32(header + 16u) + 1u);
    w32(header + 20u, commands_size + command_size);
}

/* v2 raw: value | (delta / 4) << 40 under delta_mask 0x00ffff0000000000. */
static uint64_t v2(uint64_t value, uint32_t delta) {
    return value | ((uint64_t)(delta / 4u) << 40u);
}
static uint64_t v3_plain(uint64_t target, uint8_t tag, uint32_t next) {
    return (target & UINT64_C(0x7ffffffffff)) | ((uint64_t)tag << 43u) |
           ((uint64_t)(next / 8u) << 51u);
}
static uint64_t v3_auth(uint32_t off, uint16_t div, unsigned ad, unsigned key,
                        uint32_t next) {
    return off | ((uint64_t)div << 32u) | ((uint64_t)ad << 48u) |
           ((uint64_t)key << 49u) | ((uint64_t)(next / 8u) << 51u) |
           (UINT64_C(1) << 63u);
}
static uint64_t v5_reg(uint64_t runtime, uint8_t high8, uint32_t next) {
    return runtime | ((uint64_t)high8 << 34u) | ((uint64_t)(next / 8u) << 52u);
}
static uint64_t v5_auth(uint64_t runtime, uint16_t div, unsigned ad,
                        unsigned data_key, uint32_t next) {
    return runtime | ((uint64_t)div << 34u) | ((uint64_t)ad << 50u) |
           ((uint64_t)data_key << 51u) | ((uint64_t)(next / 8u) << 52u) |
           (UINT64_C(1) << 63u);
}

static size_t expected_for(unsigned version, expect *e) {
    if (version == 2u) {
        expect list[] = {
            {0x10u, 0u, REGION + 0x1000u, 0u, 0u, 0u, 0u},
            {0x18u, 1u, 0u, 0u, 0u, 0u, 0u},
            {0x40u, 0u, REGION + 0xc020u, 0u, 0u, 0u, 0u},
            {PAGE + 0x20u, 0u, REGION + 0x2000u, 0u, 0u, 0u, 0u},
            {PAGE + 0x100u, 0u, REGION + SUB_VM + 0x10u, 0u, 0u, 0u, 0u},
            {PAGE + 0x108u, 0u, REGION, 0u, 0u, 0u, 0u},
        };
        memcpy(e, list, sizeof(list));
        return sizeof(list) / sizeof(list[0]);
    } else {
        expect list[] = {
            {0x10u, 0u, REGION + 0x1000u, UINT64_C(0x5a) << 56u, 0u, 0u, 0u},
            {0x18u, 2u, REGION + 0x2000u, 0u, IOS27_ARM64E_KEY_IA, 1u, 0x1234u},
            {0x40u, 2u, REGION + 0xc020u, 0u, IOS27_ARM64E_KEY_DA, 0u, 0x0077u},
            {PAGE + 0x100u, 0u, REGION + SUB_VM + 0x10u, 0u, 0u, 0u, 0u},
        };
        memcpy(e, list, sizeof(list));
        return sizeof(list) / sizeof(list[0]);
    }
}

static fixture build(unsigned version, uint32_t platform, unsigned simulator) {
    static const uint8_t main_uuid[16] = {0x27, 0xb0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14};
    static const uint8_t sub_uuid[16] = {0x27, 0xb1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 15};
    fixture f = {calloc(1u, MAIN_SIZE), calloc(1u, SUB_SIZE), version};
    unsigned arm64e = version != 2u;
    uint8_t *m = f.main, *data, *si;
    uint32_t path_at = 0x3b0u, slide_size;
    assert(f.main && f.sub);
    header(m, arm64e, main_uuid, platform, simulator, 3u);
    mapping(m + 0x200u, REGION, 0x4000u, 0u, 5u, 5u);
    mapping(m + 0x220u, DATA_ADDR, DATA_SIZE, DATA_OFF, 3u, 3u);
    mapping(m + 0x240u, REGION + 0xc000u, 0x4000u, 0xc000u, 1u, 1u);
    /* mapping_and_slide table */
    slide_size = version == 2u ? 48u : 32u;
    w32(m + 0x138u, 0x260u);
    w32(m + 0x13cu, 3u);
    slide_row(m + 0x260u, REGION, 0x4000u, 0u, 0u, 0u, 0u, 5u, 5u);
    slide_row(m + 0x298u, DATA_ADDR, DATA_SIZE, DATA_OFF, SLIDE_OFF, slide_size,
              arm64e ? 1u : 2u, 3u, 3u);
    slide_row(m + 0x2d0u, REGION + 0xc000u, 0x4000u, 0xc000u, 0u, 0u, 0u, 1u, 1u);
    /* subcache table: one 56-byte suffixed entry */
    w32(m + 0x188u, 0x310u);
    w32(m + 0x18cu, 1u);
    memcpy(m + 0x310u, sub_uuid, 16u);
    w64(m + 0x320u, SUB_VM);
    memcpy(m + 0x328u, ".01", 4u);
    /* images */
    w32(m + 0x1c0u, 0x350u);
    w32(m + 0x1c4u, 3u);
    for (unsigned i = 0u; i < 3u; ++i) {
        uint8_t *row = m + 0x350u + i * 32u;
        size_t n = strlen(PATHS[i]) + 1u;
        w64(row, IMAGE_ADDR[i]);
        w32(row + 24u, path_at);
        memcpy(m + path_at, PATHS[i], n);
        path_at += (uint32_t)n;
    }
    /* DATA chains and slide info */
    data = m + DATA_OFF;
    si = m + SLIDE_OFF;
    w32(si, version);
    w32(si + 4u, PAGE);
    if (version == 2u) {
        w64(data + 0x10u, v2(REGION + 0x1000u, 8u));
        w64(data + 0x18u, v2(0u, 0x28u));
        w64(data + 0x40u, v2(REGION + 0xc020u, 0u));
        w64(data + PAGE + 0x20u, v2(REGION + 0x2000u, 0u));
        w64(data + PAGE + 0x100u, v2(REGION + SUB_VM + 0x10u, 8u));
        w64(data + PAGE + 0x108u, v2(REGION, 0u));
        w32(si + 8u, 40u);   /* page_starts_offset */
        w32(si + 12u, 2u);   /* page_starts_count */
        w32(si + 16u, 44u);  /* page_extras_offset */
        w32(si + 20u, 2u);   /* page_extras_count */
        w64(si + 24u, UINT64_C(0x00ffff0000000000));
        w64(si + 32u, 0u);
        w16(si + 40u, 0x10u / 4u);
        w16(si + 42u, 0x8000u | 0u);
        w16(si + 44u, 0x20u / 4u);
        w16(si + 46u, 0x8000u | (0x100u / 4u));
    } else {
        w32(si + 8u, 2u);
        w64(si + 16u, REGION);
        w16(si + 24u, 0x10u);
        w16(si + 26u, 0x100u);
        if (version == 3u) {
            w64(data + 0x10u, v3_plain(REGION + 0x1000u, 0x5au, 8u));
            w64(data + 0x18u, v3_auth(0x2000u, 0x1234u, 1u, IOS27_ARM64E_KEY_IA, 0x28u));
            w64(data + 0x40u, v3_auth(0xc020u, 0x0077u, 0u, IOS27_ARM64E_KEY_DA, 0u));
            w64(data + PAGE + 0x100u, v3_plain(REGION + SUB_VM + 0x10u, 0u, 0u));
        } else {
            w64(data + 0x10u, v5_reg(0x1000u, 0x5au, 8u));
            w64(data + 0x18u, v5_auth(0x2000u, 0x1234u, 1u, 0u, 0x28u));
            w64(data + 0x40u, v5_auth(0xc020u, 0x0077u, 0u, 1u, 0u));
            w64(data + PAGE + 0x100u, v5_reg(SUB_VM + 0x10u, 0u, 0u));
        }
    }
    /* subcache .01 */
    header(f.sub, arm64e, sub_uuid, platform, simulator, 1u);
    mapping(f.sub + 0x200u, REGION + SUB_VM, SUB_SIZE, 0u, 5u, 5u);
    image_header(f.main + 0x1000u, IMAGE_ADDR[0], 0x1000u, platform, arm64e, 0u);
    image_header(f.main + 0x2000u, IMAGE_ADDR[1], 0x2000u, platform, arm64e, 0u);
    image_header(f.sub + SUB_IMAGE_OFF, IMAGE_ADDR[2], SUB_IMAGE_OFF, platform, arm64e, 1u);
    image_dependency(f.sub + SUB_IMAGE_OFF, IOS27_DYLD_LC_LOAD_DYLIB, PATHS[0]);
    image_dependency(f.sub + SUB_IMAGE_OFF, IOS27_DYLD_LC_LOAD_WEAK_DYLIB, "/usr/lib/liboptional.dylib");
    image_dependency(f.sub + SUB_IMAGE_OFF, IOS27_DYLD_LC_REEXPORT_DYLIB, PATHS[1]);
    image_dependency(f.sub + SUB_IMAGE_OFF, IOS27_DYLD_LC_LOAD_UPWARD_DYLIB, "/usr/lib/libupward.dylib");
    image_dependency(f.sub + SUB_IMAGE_OFF, IOS27_DYLD_LC_LAZY_LOAD_DYLIB, "@rpath/liblate.dylib");
    return f;
}

static uint8_t *add_patch_table(fixture *f) {
    static const uint32_t offsets[] = {0xa0u, 0xd0u, 0xd8u, 0xe4u, 0xf0u,
                                      0xf8u, 0x100u, 0x118u, 0x128u};
    static const uint32_t counts[] = {3u, 1u, 1u, 1u, 1u, 8u, 3u, 1u, 1u};
    uint8_t *patch = f->sub + PATCH_OFF;
    w64(f->main + 0x98u, PATCH_ADDR);
    w64(f->main + 0xa0u, PATCH_SIZE);
    w32(patch, 4u);
    for (size_t i = 0u; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        w64(patch + 8u + i * 16u, PATCH_ADDR + offsets[i]);
        w64(patch + 16u + i * 16u, counts[i]);
    }
    w32(patch + 0xa4u, 1u);  /* image 0 has one client */
    w32(patch + 0xacu, 1u);  /* and one export */
    w32(patch + 0xd0u, 0x20u);
    w32(patch + 0xd8u, 1u);  /* client is image 1 */
    w32(patch + 0xe0u, 1u);
    w32(patch + 0xecu, 1u);
    w32(patch + 0xf0u, 0x2000u);
    memcpy(patch + 0xf8u, "_sample", 8u);
    w32(patch + 0x104u, 1u);
    w32(patch + 0x120u, 1u);
    w64(patch + 0x128u, 0x4010u);
    return patch;
}

/* ---- phase 27e: export tries in the shared LINKEDIT ---------------------- */

#define LINKEDIT_ADDR (REGION + 0xc000u)
#define LINKEDIT_OFF 0xc000u
#define LINKEDIT_SIZE 0x4000u
#define TRIE_LIB 0xd000u   /* image 0: /usr/lib/libfixture.dylib */
#define TRIE_FW 0xd400u    /* image 1: Fixture.framework */
#define TRIE_SUB 0xd800u   /* image 2: /usr/lib/system/libsub.dylib */
#define TRIE_ROOM 0x400u

typedef struct {
    const char *name;
    uint8_t terminal[48];
    size_t terminal_size;
} trie_entry;

static size_t put_uleb(uint8_t *p, uint64_t v) {
    size_t n = 0u;
    do {
        uint8_t b = (uint8_t)(v & 0x7fu);
        v >>= 7u;
        p[n++] = (uint8_t)(b | (v ? 0x80u : 0u));
    } while (v);
    return n;
}

/* Terminal payloads in dyld's encoding. */
static trie_entry t_regular(const char *name, uint64_t flags, uint64_t value) {
    trie_entry e = {name, {0}, 0u};
    e.terminal_size = put_uleb(e.terminal, flags);
    e.terminal_size += put_uleb(e.terminal + e.terminal_size, value);
    return e;
}
static trie_entry t_resolver(const char *name, uint64_t stub, uint64_t resolver) {
    trie_entry e = t_regular(name, 0x10u, stub);
    e.terminal_size += put_uleb(e.terminal + e.terminal_size, resolver);
    return e;
}
static trie_entry t_reexport(const char *name, uint64_t ordinal, const char *imported) {
    trie_entry e = t_regular(name, 0x08u, ordinal);
    size_t n = strlen(imported) + 1u;
    assert(e.terminal_size + n <= sizeof(e.terminal));
    memcpy(e.terminal + e.terminal_size, imported, n);
    e.terminal_size += n;
    return e;
}

/* Radix trie writer: shared prefixes become one edge, child offsets use a
 * padded three-byte ULEB so each node can be written before its children. */
static size_t trie_node(uint8_t *out, size_t at, size_t cap, const trie_entry *e,
                        size_t count, size_t depth) {
    const trie_entry *terminal = NULL;
    size_t pos = at, children = 0u, patches[16], starts[16], lengths[16];
    for (size_t i = 0u; i < count; ++i)
        if (strlen(e[i].name) == depth) terminal = &e[i];
    if (terminal) {
        pos += put_uleb(out + pos, terminal->terminal_size);
        memcpy(out + pos, terminal->terminal, terminal->terminal_size);
        pos += terminal->terminal_size;
    } else {
        out[pos++] = 0u;
    }
    /* Group by next character; entries are sorted by the caller. */
    for (size_t i = 0u; i < count;) {
        size_t j = i, common;
        if (strlen(e[i].name) == depth) { ++i; continue; }
        while (j < count && strlen(e[j].name) > depth && e[j].name[depth] == e[i].name[depth]) ++j;
        common = strlen(e[i].name) - depth;
        for (size_t k = i + 1u; k < j; ++k) {
            size_t m = 0u;
            while (m < common && e[k].name[depth + m] == e[i].name[depth + m]) ++m;
            common = m;
        }
        assert(children < 16u);
        starts[children] = i;
        lengths[children] = j - i;
        patches[children++] = common;
        i = j;
    }
    out[pos++] = (uint8_t)children;
    {
        size_t slots[16];
        for (size_t c = 0u; c < children; ++c) {
            const trie_entry *first = &e[starts[c]];
            memcpy(out + pos, first->name + depth, patches[c]);
            pos += patches[c];
            out[pos++] = 0u;
            slots[c] = pos;
            pos += 3u;
        }
        for (size_t c = 0u; c < children; ++c) {
            out[slots[c]] = (uint8_t)(0x80u | (pos & 0x7fu));
            out[slots[c] + 1u] = (uint8_t)(0x80u | ((pos >> 7u) & 0x7fu));
            out[slots[c] + 2u] = (uint8_t)((pos >> 14u) & 0x7fu);
            pos = trie_node(out, pos, cap, &e[starts[c]], lengths[c], depth + patches[c]);
        }
    }
    assert(pos <= cap);
    return pos;
}

static int cmp_entry(const void *a, const void *b) {
    return strcmp(((const trie_entry *)a)->name, ((const trie_entry *)b)->name);
}

static size_t write_trie(uint8_t *out, size_t cap, trie_entry *e, size_t count) {
    qsort(e, count, sizeof(*e), cmp_entry);
    memset(out, 0, cap);
    return trie_node(out, 0u, cap, e, count, 0u);
}

static void append_command(uint8_t *header, const uint8_t *command, uint32_t size) {
    uint32_t used = r32(header + 20u);
    memcpy(header + 32u + used, command, size);
    w32(header + 16u, r32(header + 16u) + 1u);
    w32(header + 20u, used + size);
}

/* Every image shares the cache LINKEDIT, as cache builders arrange it. */
static void image_exports(uint8_t *header, uint32_t trie_off, uint32_t trie_size) {
    uint8_t seg[72] = {0}, cmd[16] = {0};
    w32(seg, 0x19u);
    w32(seg + 4u, 72u);
    memcpy(seg + 8u, "__LINKEDIT", 10u);
    w64(seg + 24u, LINKEDIT_ADDR);
    w64(seg + 32u, LINKEDIT_SIZE);
    w64(seg + 40u, LINKEDIT_OFF);
    w64(seg + 48u, LINKEDIT_SIZE);
    w32(seg + 56u, 1u);
    w32(seg + 60u, 1u);
    append_command(header, seg, 72u);
    w32(cmd, 0x80000033u); /* LC_DYLD_EXPORTS_TRIE */
    w32(cmd + 4u, 16u);
    w32(cmd + 8u, trie_off);
    w32(cmd + 12u, trie_size);
    append_command(header, cmd, 16u);
}

/*
 * libfixture: _fixture_value (0x100), _fixture_tls (TLV descriptor in __thread_vars),
 *   _fixture_abs (absolute 0x1234), _fixture_resolved (stub 0x120,
 *   resolver 0x140), _fixture_wild (offset outside every segment).
 * Fixture.framework reexports libfixture and libsub (a cycle with libsub,
 *   which reexports the framework) and defines _framework_entry (0x80).
 * libsub: _sub_local (0x40); _sub_alias -> ordinal 1 as _fixture_value;
 *   _sub_same -> ordinal 1 under the same name (libfixture's 0x180);
 *   _sub_optional -> ordinal 2 (liboptional, not in the cache);
 *   _sub_broken -> ordinal 1 as a name libfixture does not export;
 *   _sub_bad_ordinal -> ordinal 9 (libsub has five dependencies).
 */
/* libfixture's __DATA,__thread_vars: one 24-byte TLV descriptor in the
 * cache DATA mapping at an offset no slide chain uses. */
#define TLV_ADDR (DATA_ADDR + 0x300u)
#define TLV_SECTION_OFF 0x84u /* section type byte offset from the segment command */
static void add_tlv_segment(uint8_t *header) {
    uint8_t seg[72 + 80] = {0};
    w32(seg, 0x19u);
    w32(seg + 4u, 72u + 80u);
    memcpy(seg + 8u, "__DATA", 6u);
    w64(seg + 24u, DATA_ADDR);
    w64(seg + 32u, 0x400u);
    w64(seg + 40u, DATA_OFF);
    w64(seg + 48u, 0x400u);
    w32(seg + 56u, 3u);
    w32(seg + 60u, 3u);
    w32(seg + 64u, 1u);
    memcpy(seg + 72u, "__thread_vars", 13u);
    memcpy(seg + 88u, "__DATA", 6u);
    w64(seg + 104u, TLV_ADDR);
    w64(seg + 112u, 24u);
    w32(seg + 120u, DATA_OFF + 0x300u);
    w32(seg + 124u, 3u);
    w32(seg + 136u, 0x13u); /* S_THREAD_LOCAL_VARIABLES */
    append_command(header, seg, (uint32_t)sizeof(seg));
}

static void add_exports(fixture *f) {
    trie_entry lib[] = {
        t_regular("_fixture_value", 0u, 0x100u),
        t_regular("_fixture_tls", 1u, TLV_ADDR - IMAGE_ADDR[0]),
        t_regular("_fixture_abs", 2u, 0x1234u),
        t_resolver("_fixture_resolved", 0x120u, 0x140u),
        t_regular("_fixture_wild", 0u, 0x100000u),
        t_regular("_sub_same", 0u, 0x180u),
    };
    trie_entry fw[] = {
        t_regular("_framework_entry", 0u, 0x80u),
    };
    trie_entry sub[] = {
        t_regular("_sub_local", 0u, 0x40u),
        t_reexport("_sub_alias", 1u, "_fixture_value"),
        t_reexport("_sub_same", 1u, ""),
        t_reexport("_sub_optional", 2u, "_optional_value"),
        t_reexport("_sub_broken", 1u, "_fixture_absent"),
        t_reexport("_sub_bad_ordinal", 9u, ""),
    };
    size_t n;
    uint8_t *fw_header = f->main + 0x2000u;
    n = write_trie(f->main + TRIE_LIB, TRIE_ROOM, lib, sizeof(lib) / sizeof(lib[0]));
    image_exports(f->main + 0x1000u, TRIE_LIB, (uint32_t)n);
    add_tlv_segment(f->main + 0x1000u);
    w64(f->main + DATA_OFF + 0x310u, 0x40u); /* descriptor {thunk 0, key 0, offset 0x40} */
    n = write_trie(f->main + TRIE_FW, TRIE_ROOM, fw, sizeof(fw) / sizeof(fw[0]));
    image_exports(fw_header, TRIE_FW, (uint32_t)n);
    image_dependency(fw_header, IOS27_DYLD_LC_REEXPORT_DYLIB, PATHS[0]);
    image_dependency(fw_header, IOS27_DYLD_LC_REEXPORT_DYLIB, PATHS[2]);
    n = write_trie(f->main + TRIE_SUB, TRIE_ROOM, sub, sizeof(sub) / sizeof(sub[0]));
    image_exports(f->sub + SUB_IMAGE_OFF, TRIE_SUB, (uint32_t)n);
}

static void release(fixture *f) {
    free(f->main);
    free(f->sub);
}

static int parse(const fixture *f, ios27_cache_info *info) {
    ios27_cache_part_input parts[2] = {{f->main, MAIN_SIZE}, {f->sub, SUB_SIZE}};
    char error[192];
    return ios27_cache_parse(parts, 2u, info, error, sizeof(error));
}

static uint64_t fake_signer(uint64_t v, uint64_t mod, unsigned key, void *ctx) {
    if (ctx) ++*(unsigned *)ctx;
    return v ^ (mod * UINT64_C(0x9e3779b97f4a7c15)) ^ ((uint64_t)(key + 1u) << 60u);
}

static ios27_cache_info info_storage;

static size_t data_mapping_index(const ios27_cache_info *info) {
    size_t index;
    assert(ios27_cache_locate(info, DATA_ADDR, DATA_SIZE, &index, NULL) == 0);
    assert(info->mappings[index].slide_version);
    return index;
}

static int slide(const fixture *f, const ios27_cache_info *info, uint8_t *data,
                 uint64_t amount, ios27_arm64e_signer signer, size_t *rebased) {
    ios27_cache_part_input parts[2] = {{f->main, MAIN_SIZE}, {f->sub, SUB_SIZE}};
    char error[192];
    return ios27_cache_slide_mapping(info, parts, 2u, data_mapping_index(info),
                                     data, amount, signer, NULL, rebased,
                                     error, sizeof(error));
}

static uint64_t hw_signer(uint64_t v, uint64_t mod, unsigned key, void *ctx) {
    (void)ctx;
    return ios27_arm64e_hw_sign(v, mod, key);
}

/* With FEAT_PAuth, authenticated v3/v5 rebases are signed by the hardware
 * with this process's keys; each slot must equal an independent signature. */
static void hardware_slide_tests(void) {
    ios27_cache_info *info = &info_storage;
    const uint64_t amount = UINT64_C(0x4000000);
    if (!ios27_arm64e_pac_available()) {
        printf("hardware PAC slide check skipped: FEAT_PAuth not available\n");
        return;
    }
    for (unsigned version = 3u; version <= 5u; version += 2u) {
        fixture f = build(version, 2u, 0u);
        uint8_t *data = malloc(DATA_SIZE);
        expect e[8];
        size_t n = expected_for(version, e), rebased = 0u, auth = 0u;
        assert(data);
        assert(parse(&f, info) == 0);
        memcpy(data, f.main + DATA_OFF, DATA_SIZE);
        assert(slide(&f, info, data, amount, hw_signer, &rebased) == 0 && rebased == n);
        for (size_t i = 0u; i < n; ++i) {
            ios27_arm64e_auth_fields a = {(uint8_t)e[i].key, (uint8_t)e[i].addr_div,
                                          e[i].div, 0};
            uint64_t target = e[i].target + amount;
            if (e[i].kind != 2u) continue;
            assert(r64(data + e[i].off) ==
                   ios27_arm64e_hw_sign(target,
                                        ios27_arm64e_modifier(&a, DATA_ADDR + amount + e[i].off),
                                        e[i].key));
            ++auth;
        }
        printf("hardware PAC slide v%u: %zu authenticated rebases signed with process keys\n",
               version, auth);
        free(data);
        release(&f);
    }
}

static void structure_tests(void) {
    ios27_cache_info *info = &info_storage;
    for (unsigned version = 2u; version <= 5u; version += (version == 3u ? 2u : 1u)) {
        fixture f = build(version, version == 2u ? 7u : 2u, version == 2u);
        size_t index;
        uint64_t off, address;
        uint32_t image;
        const char *path;
        char error[192];
        assert(ios27_cache_parse_main(f.main, MAIN_SIZE, info, error, sizeof(error)) == 0);
        assert(info->part_count == 2u && info->mapping_count == 3u);
        assert(!strcmp(info->suffix[1], ".01") && info->part_vm_offset[1] == SUB_VM);
        assert(info->arm64e == (version != 2u));
        assert(parse(&f, info) == 0);
        assert(info->mapping_count == 4u && info->images_count == 3u);
        assert(info->platform == (version == 2u ? 7u : 2u));
        assert(info->simulator == (version == 2u));
        for (size_t i = 1u; i < info->mapping_count; ++i)
            assert(info->mappings[i - 1u].address < info->mappings[i].address);
        assert(info->mappings[3].part == 1u && info->mappings[3].address == REGION + SUB_VM);
        assert(ios27_cache_locate(info, REGION + SUB_VM + 0x20u, 8u, &index, &off) == 0);
        assert(index == 3u && off == 0x20u);
        assert(ios27_cache_locate(info, DATA_ADDR + 0x7ff8u, 8u, &index, &off) == 0);
        assert(off == DATA_OFF + 0x7ff8u);
        assert(ios27_cache_locate(info, DATA_ADDR + 0x7ffcu, 8u, NULL, NULL) != 0);
        assert(ios27_cache_locate(info, REGION + 0x20000u, 8u, NULL, NULL) != 0);
        assert(info->mappings[data_mapping_index(info)].slide_version == version);
        for (uint32_t i = 0u; i < 3u; ++i) {
            assert(ios27_cache_image(info, f.main, MAIN_SIZE, i, &address, &path,
                                     error, sizeof(error)) == 0);
            assert(address == IMAGE_ADDR[i] && !strcmp(path, PATHS[i]));
            assert(ios27_cache_find_image(info, f.main, MAIN_SIZE, PATHS[i], &image) == 0);
            assert(image == i);
        }
        assert(ios27_cache_find_image(info, f.main, MAIN_SIZE, "/usr/lib/none", NULL) != 0);
        assert(ios27_cache_image(info, f.main, MAIN_SIZE, 3u, NULL, NULL, error,
                                 sizeof(error)) != 0);
        release(&f);
    }
    printf("dyld cache structure: main + .01 subcache, 4 mappings, 3 images\n");
}

static void image_inspection_tests(void) {
    ios27_cache_info *info = &info_storage;
    ios27_cache_image_view image;
    ios27_macho_info standalone;
    ios27_inventory inventory;
    char error[192];
    for (unsigned version = 2u; version <= 5u; version += 3u) {
        uint32_t platform = version == 2u ? 7u : 2u;
        fixture f = build(version, platform, version == 2u);
        ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
        assert(ios27_cache_parse(parts, 2u, info, error, sizeof(error)) == 0);
        assert(ios27_cache_inspect_image(info, parts, 2u, 0u, &image,
                                         error, sizeof(error)) == 0);
        assert(image.part == 0u && image.file_offset == 0x1000u && image.address == IMAGE_ADDR[0]);
        assert(ios27_cache_inspect_image(info, parts, 2u, 2u, &image,
                                         error, sizeof(error)) == 0);
        assert(image.part == 1u && image.file_offset == SUB_IMAGE_OFF && image.address == IMAGE_ADDR[2]);
        assert(image.bytes == f.sub + SUB_IMAGE_OFF && image.load_commands == 8u);
        assert(image.size > 200u && image.size < 0x400u);
        assert(image.macho.cpusubtype == (version == 2u ? 0u : 2u));
        assert(image.macho.filetype == 6u && image.macho.platform == platform);
        assert(image.macho.segment_count == 2u && !strcmp(image.macho.segments[1].name, "__DATA"));
        assert(image.macho.segments[1].fileoff == 0x8000u);
        assert(ios27_macho_parse(image.bytes, image.size, &standalone, error, sizeof(error)) != 0);
        assert(strstr(error, "segment __TEXT bounds"));
        assert(ios27_inventory_parse(image.bytes, image.size, &inventory, error, sizeof(error)) != 0);
        assert(ios27_inventory_parse_commands(image.bytes, image.size, &inventory,
                                              error, sizeof(error)) == 0);
        assert(inventory.imports_count == 5u && inventory.is_arm64e == (version == 5u));
        assert(inventory.slice_size == image.size && inventory.slice_offset == 0u && !inventory.is_fat);
        assert(inventory.imports[0].command == IOS27_DYLD_LC_LOAD_DYLIB &&
               !strcmp(inventory.imports[0].path, PATHS[0]));
        assert(inventory.imports[1].command == IOS27_DYLD_LC_LOAD_WEAK_DYLIB);
        assert(inventory.imports[2].command == IOS27_DYLD_LC_REEXPORT_DYLIB &&
               !strcmp(inventory.imports[2].path, PATHS[1]));
        assert(inventory.imports[3].command == IOS27_DYLD_LC_LOAD_UPWARD_DYLIB);
        assert(inventory.imports[4].command == IOS27_DYLD_LC_LAZY_LOAD_DYLIB &&
               !strcmp(inventory.imports[4].path, "@rpath/liblate.dylib"));
        f.sub[SUB_IMAGE_OFF + 200u + 24u] = '\0'; /* first dependency name */
        assert(ios27_inventory_parse_commands(image.bytes, image.size, &inventory,
                                              error, sizeof(error)) != 0);
        assert(strstr(error, "dependency path empty"));
        release(&f);
    }
    {
        fixture f = build(2u, 7u, 1u);
        ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
        assert(ios27_cache_parse(parts, 2u, info, error, sizeof(error)) == 0);
        struct { uint8_t *field; uint32_t value; uint32_t index; const char *diagnostic; } invalid[] = {
            {f.main + 0x1000u + 20u, 0x3000u, 0u, "load commands are outside their mapping"},
            {f.sub + SUB_IMAGE_OFF, 0u, 2u, "not a little-endian 64-bit Mach-O"},
            {f.sub + SUB_IMAGE_OFF + 36u, 7u, 2u, "invalid size of load command"},
        };
        for (size_t i = 0u; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
            uint32_t saved = r32(invalid[i].field);
            w32(invalid[i].field, invalid[i].value);
            assert(ios27_cache_inspect_image(info, parts, 2u, invalid[i].index, &image,
                                             error, sizeof(error)) != 0);
            assert(strstr(error, invalid[i].diagnostic) && !image.bytes && !image.size);
            w32(invalid[i].field, saved);
        }
        w64(f.main + 0x350u + 2u * 32u, REGION + SUB_VM + SUB_SIZE - 16u);
        assert(ios27_cache_inspect_image(info, parts, 2u, 2u, &image,
                                         error, sizeof(error)) != 0);
        assert(strstr(error, "header is outside mapped data"));
        release(&f);
    }
    puts("dyld cache Mach-O images: split segments, header bounds and dependency order checked");
}

static uint32_t rng(void);

typedef struct {
    uint32_t from;
    const char *name;
    int result;
    uint32_t provider;
    uint64_t address;     /* unslid; absolute value for kind 2 */
    uint64_t resolver;
    uint32_t hops;
    const char *defined_as;
    const char *missing;
} resolve_case;

static void export_tests(void) {
    ios27_cache_info *info = &info_storage;
    for (unsigned version = 2u; version <= 5u; version += 3u) {
        fixture f = build(version, version == 2u ? 7u : 2u, version == 2u);
        ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
        ios27_cache_export e;
        ios27_cache_symbol sym;
        char error[192];
        const resolve_case cases[] = {
            {0u, "_fixture_value", 0, 0u, IMAGE_ADDR[0] + 0x100u, 0u, 0u, "_fixture_value", NULL},
            {0u, "_fixture_tls", 0, 0u, TLV_ADDR, 0u, 0u, "_fixture_tls", NULL},
            {0u, "_fixture_abs", 0, 0u, 0x1234u, 0u, 0u, "_fixture_abs", NULL},
            {0u, "_fixture_resolved", 0, 0u, IMAGE_ADDR[0] + 0x120u, IMAGE_ADDR[0] + 0x140u, 0u,
             "_fixture_resolved", NULL},
            {0u, "_fixture_valu", 1, 0u, 0u, 0u, 0u, NULL, NULL},
            {0u, "_fixture_value_", 1, 0u, 0u, 0u, 0u, NULL, NULL},
            {1u, "_framework_entry", 0, 1u, IMAGE_ADDR[1] + 0x80u, 0u, 0u, "_framework_entry", NULL},
            /* implicit: the framework reexports libfixture then libsub */
            {1u, "_fixture_value", 0, 0u, IMAGE_ADDR[0] + 0x100u, 0u, 1u, "_fixture_value", NULL},
            {1u, "_sub_local", 0, 2u, IMAGE_ADDR[2] + 0x40u, 0u, 1u, "_sub_local", NULL},
            /* explicit reexports, renamed and same-name, through two hops */
            {1u, "_sub_alias", 0, 0u, IMAGE_ADDR[0] + 0x100u, 0u, 2u, "_fixture_value", NULL},
            {2u, "_sub_alias", 0, 0u, IMAGE_ADDR[0] + 0x100u, 0u, 1u, "_fixture_value", NULL},
            /* libfixture is searched before libsub, so its own _sub_same wins */
            {1u, "_sub_same", 0, 0u, IMAGE_ADDR[0] + 0x180u, 0u, 1u, "_sub_same", NULL},
            {2u, "_sub_same", 0, 0u, IMAGE_ADDR[0] + 0x180u, 0u, 1u, "_sub_same", NULL},
            /* libsub reexports the framework back: the cycle terminates */
            {2u, "_framework_entry", 0, 1u, IMAGE_ADDR[1] + 0x80u, 0u, 1u, "_framework_entry", NULL},
            {1u, "_nowhere", 1, 0u, 0u, 0u, 0u, NULL, NULL},
            {2u, "_nowhere", 1, 0u, 0u, 0u, 0u, NULL, NULL},
            /* explicit target absent: no fallback, the missing image is named */
            {2u, "_sub_optional", 1, 0u, 0u, 0u, 0u, NULL, "/usr/lib/liboptional.dylib"},
            {2u, "_sub_broken", 1, 0u, 0u, 0u, 0u, NULL, NULL},
            {2u, "_sub_bad_ordinal", -1, 0u, 0u, 0u, 0u, NULL, NULL},
            {0u, "_fixture_wild", -1, 0u, 0u, 0u, 0u, NULL, NULL},
        };
        add_exports(&f);
        assert(ios27_cache_parse(parts, 2u, info, error, sizeof(error)) == 0);
        /* the image_inspection_tests geometry still holds with the new commands */
        {
            ios27_cache_image_view image;
            assert(ios27_cache_inspect_image(info, parts, 2u, 2u, &image, error, sizeof(error)) == 0);
            assert(image.load_commands == 10u && image.macho.segment_count == 3u);
        }
        assert(ios27_cache_lookup_export(info, parts, 2u, 0u, "_fixture_resolved", &e,
                                         error, sizeof(error)) == 0);
        assert(e.flags == 0x10u && e.value == 0x120u && e.resolver == 0x140u && !e.imported);
        assert(ios27_cache_lookup_export(info, parts, 2u, 2u, "_sub_alias", &e,
                                         error, sizeof(error)) == 0);
        assert(e.flags == 0x08u && e.value == 1u && !strcmp(e.imported, "_fixture_value"));
        assert((const uint8_t *)e.imported > f.main + TRIE_SUB &&
               (const uint8_t *)e.imported < f.main + TRIE_SUB + TRIE_ROOM);
        assert(ios27_cache_lookup_export(info, parts, 2u, 2u, "_sub_same", &e,
                                         error, sizeof(error)) == 0 && !*e.imported);
        assert(ios27_cache_lookup_export(info, parts, 2u, 1u, "_fixture_value", &e,
                                         error, sizeof(error)) == 1 && !e.flags);
        assert(ios27_cache_lookup_export(info, parts, 2u, 0u, "", &e, error, sizeof(error)) < 0);
        assert(ios27_cache_lookup_export(info, parts, 2u, 3u, "_x", &e, error, sizeof(error)) < 0);
        for (size_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            const resolve_case *c = &cases[i];
            int got = ios27_cache_resolve_symbol(info, parts, 2u, c->from, c->name, &sym,
                                                 error, sizeof(error));
            if (got != c->result) {
                fprintf(stderr, "resolve %u %s: %d (%s)\n", c->from, c->name, got, error);
                abort();
            }
            assert(sym.requested == c->from);
            if (got < 0) {
                assert(!sym.name && !sym.provider_path && error[0]);
                continue;
            }
            if (got == 1) {
                assert(!sym.name && !sym.address && !sym.provider_path);
                assert(c->missing ? sym.missing_image && !strcmp(sym.missing_image, c->missing)
                                  : !sym.missing_image);
                continue;
            }
            assert(sym.provider == c->provider && sym.address == c->address);
            assert(sym.resolver_address == c->resolver && sym.hops == c->hops);
            assert(!strcmp(sym.name, c->defined_as) && !strcmp(sym.provider_path, PATHS[c->provider]));
            assert(!sym.missing_image);
        }
        /* a trie offset outside the image's __LINKEDIT, then an oversized span */
        {
            uint8_t *cmd = f.main + 0x1000u + 32u;
            uint32_t off, size;
            while (r32(cmd) != 0x80000033u) cmd += r32(cmd + 4u);
            off = r32(cmd + 8u);
            size = r32(cmd + 12u);
            w32(cmd + 8u, LINKEDIT_OFF - 8u);
            assert(ios27_cache_lookup_export(info, parts, 2u, 0u, "_fixture_value", &e,
                                             error, sizeof(error)) < 0);
            assert(strstr(error, "outside the image's __LINKEDIT"));
            w32(cmd + 8u, off);
            w32(cmd + 12u, LINKEDIT_SIZE);
            assert(ios27_cache_lookup_export(info, parts, 2u, 0u, "_fixture_value", &e,
                                             error, sizeof(error)) < 0);
            w32(cmd + 12u, size);
            w32(cmd + 12u, 0u);
            assert(ios27_cache_lookup_export(info, parts, 2u, 0u, "_fixture_value", &e,
                                             error, sizeof(error)) == 1);
            w32(cmd + 12u, size);
        }
        /* a child offset that points back at the root cannot loop: each edge
         * consumes input, and the walk is bounded by the name length */
        {
            uint8_t *trie = f.main + TRIE_FW;
            uint8_t saved[3];
            /* root: 00 01 "_framework_entry" 00 <3-byte child> */
            size_t slot = 2u + strlen("_framework_entry") + 1u;
            memcpy(saved, trie + slot, 3u);
            trie[slot] = 0x80u; trie[slot + 1u] = 0x80u; trie[slot + 2u] = 0x00u;
            assert(ios27_cache_lookup_export(info, parts, 2u, 1u, "_framework_entry", &e,
                                             error, sizeof(error)) < 0);
            assert(strstr(error, "outside the trie"));
            memcpy(trie + slot, saved, 3u);
        }
        release(&f);
    }
    {   /* deterministic corruption of every trie byte: never crash or read out */
        size_t found = 0u, absent = 0u, refused = 0u;
        for (unsigned iter = 0u; iter < 3000u; ++iter) {
            fixture f = build(2u, 7u, 1u);
            ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
            ios27_cache_symbol sym;
            char error[192];
            static const char *const names[] = {"_sub_alias", "_fixture_resolved",
                                                "_framework_entry", "_nowhere"};
            add_exports(&f);
            for (unsigned k = 0u, flips = 1u + rng() % 3u; k < flips; ++k) {
                uint32_t base = (rng() % 3u) == 0u ? TRIE_LIB : (rng() % 2u ? TRIE_FW : TRIE_SUB);
                f.main[base + rng() % 0x100u] ^= (uint8_t)(1u << (rng() % 8u));
            }
            assert(ios27_cache_parse(parts, 2u, info, error, sizeof(error)) == 0);
            for (uint32_t from = 0u; from < 3u; ++from) {
                int r = ios27_cache_resolve_symbol(info, parts, 2u, from, names[iter % 4u], &sym,
                                                   error, sizeof(error));
                if (r == 0) {
                    ++found;
                    assert(sym.provider < 3u && sym.name && sym.provider_path);
                } else if (r == 1) {
                    ++absent;
                } else {
                    ++refused;
                }
            }
            release(&f);
        }
        printf("dyld cache exports mutation: 9000 lookups, %zu found, %zu absent, %zu refused\n",
               found, absent, refused);
    }
    puts("dyld cache exports: trie lookup in shared LINKEDIT, explicit and implicit reexports, cycles bounded");
}

/* ---- phase 27f: a standalone client bound against the cache ------------- */

#define CLIENT_SIZE 0x4000u
#define CLIENT_BASE UINT64_C(0x100000000)
#define CLIENT_DATA 0x1000u
#define CLIENT_FIXUPS 0x2000u
#define CLIENT_LOAD UINT64_C(0x7f0000000000)

typedef struct {
    const char *name;
    uint8_t ordinal;   /* two-level dependency ordinal, 0xff/0xfe/0xfd special */
    unsigned weak;
} client_import;

/* dependencies: 1 Fixture.framework, 2 libsub, 3 liboptional (not cached),
 * 4 libfixture */
static const client_import CLIENT_IMPORTS[] = {
    {"_sub_alias", 1u, 0u},        /* framework -> libsub -> libfixture, renamed */
    {"_fixture_resolved", 1u, 0u}, /* resolver export: the stub address is bound */
    {"_fixture_abs", 4u, 0u},      /* absolute: never slid */
    {"_framework_entry", 2u, 0u},  /* libsub reexports the framework back */
    {"_optional_value", 3u, 1u},   /* weak, dependency outside the cache */
    {"_sub_optional", 2u, 1u},     /* weak, explicit reexport target missing */
    {"_fixture_value", 4u, 0u},    /* declared but no bind site uses it */
};
#define CLIENT_IMPORT_COUNT (sizeof(CLIENT_IMPORTS) / sizeof(CLIENT_IMPORTS[0]))
/* bind sites: import index and 8-bit addend; then one internal rebase */
static const uint8_t CLIENT_SITES[][2] = {{0u, 0u}, {0u, 8u}, {1u, 0u}, {2u, 0u},
                                          {3u, 0u}, {4u, 0u}, {5u, 0u}};
#define CLIENT_SITE_COUNT (sizeof(CLIENT_SITES) / sizeof(CLIENT_SITES[0]))

static void client_segment(uint8_t *p, const char *name, uint64_t vm, uint64_t size,
                           uint64_t off, uint32_t prot) {
    w32(p, 0x19u);
    w32(p + 4u, 72u);
    memcpy(p + 8u, name, strlen(name));
    w64(p + 24u, vm);
    w64(p + 32u, size);
    w64(p + 40u, off);
    w64(p + 48u, size);
    w32(p + 56u, prot);
    w32(p + 60u, prot);
}

static uint8_t *build_client_ex(const client_import *imports, size_t count, unsigned arm64e);

static uint8_t *build_client(const client_import *imports, size_t count) {
    return build_client_ex(imports, count, 0u);
}

/* arm64e (DYLD_CHAINED_PTR_ARM64E_USERLAND) site encodings: auth binds on
 * sites 0, 2, 4 and 5 with these keys, address diversity and discriminators. */
static const struct { unsigned auth, key, ad; uint16_t div; } ARM64E_SITE[] = {
    {1u, IOS27_ARM64E_KEY_IA, 1u, 0x1234u}, {0u, 0u, 0u, 0u},
    {1u, IOS27_ARM64E_KEY_IB, 0u, 0u},      {0u, 0u, 0u, 0u},
    {1u, IOS27_ARM64E_KEY_DA, 1u, 0x0077u}, {1u, IOS27_ARM64E_KEY_DB, 0u, 0x5555u},
    {0u, 0u, 0u, 0u},
};

static uint8_t *build_client_ex(const client_import *imports, size_t count, unsigned arm64e) {
    static const char *const deps[4] = {
        "/System/Library/Frameworks/Fixture.framework/Fixture",
        "/usr/lib/system/libsub.dylib", "/usr/lib/liboptional.dylib",
        "/usr/lib/libfixture.dylib",
    };
    uint8_t *f = calloc(1u, CLIENT_SIZE), *cmd, *fx;
    uint32_t imports_off = 72u, symbols_off, name_at = 0u, size;
    assert(f);
    w32(f, 0xfeedfacfu);
    w32(f + 4u, 0x0100000cu);
    w32(f + 8u, arm64e ? 2u : 0u);
    w32(f + 12u, 6u); /* MH_DYLIB */
    cmd = f + 32u;
    client_segment(cmd, "__TEXT", CLIENT_BASE, 0x1000u, 0u, 5u); cmd += 72u;
    client_segment(cmd, "__DATA", CLIENT_BASE + 0x1000u, 0x1000u, CLIENT_DATA, 3u); cmd += 72u;
    client_segment(cmd, "__LINKEDIT", CLIENT_BASE + 0x2000u, 0x2000u, CLIENT_FIXUPS, 1u); cmd += 72u;
    for (unsigned i = 0u; i < 4u; ++i) {
        size_t n = strlen(deps[i]) + 1u;
        uint32_t cs = (uint32_t)((24u + n + 7u) & ~(size_t)7u);
        w32(cmd, i == 2u ? IOS27_DYLD_LC_LOAD_WEAK_DYLIB : IOS27_DYLD_LC_LOAD_DYLIB);
        w32(cmd + 4u, cs);
        w32(cmd + 8u, 24u);
        memcpy(cmd + 24u, deps[i], n);
        cmd += cs;
    }
    w32(cmd, 0x80000034u); /* LC_DYLD_CHAINED_FIXUPS */
    w32(cmd + 4u, 16u);
    w32(cmd + 8u, CLIENT_FIXUPS);
    cmd += 16u;
    w32(f + 16u, 3u + 4u + 1u);
    w32(f + 20u, (uint32_t)(cmd - (f + 32u)));
    fx = f + CLIENT_FIXUPS;
    symbols_off = imports_off + (uint32_t)count * 4u;
    w32(fx + 4u, 32u);              /* starts */
    w32(fx + 8u, imports_off);
    w32(fx + 12u, symbols_off);
    w32(fx + 16u, (uint32_t)count);
    w32(fx + 20u, 1u);              /* DYLD_CHAINED_IMPORT */
    w32(fx + 32u, 3u);              /* three segments */
    w32(fx + 40u, 16u);             /* __DATA starts, relative to the table */
    w32(fx + 48u, 24u);
    w16(fx + 52u, 0x1000u);
    w16(fx + 54u, arm64e ? 9u : 6u); /* ARM64E_USERLAND / PTR_64_OFFSET */
    w64(fx + 56u, 0x1000u);
    w16(fx + 68u, 1u);
    w16(fx + 70u, 0u);
    for (size_t i = 0u; i < count; ++i) {
        size_t n = strlen(imports[i].name) + 1u;
        w32(fx + imports_off + i * 4u,
            imports[i].ordinal | (imports[i].weak ? 0x100u : 0u) | (name_at << 9u));
        memcpy(fx + symbols_off + name_at, imports[i].name, n);
        name_at += (uint32_t)n;
    }
    size = symbols_off + name_at;
    w32(f + 32u + r32(f + 20u) - 16u + 12u, size);
    for (size_t i = 0u; arm64e && i <= CLIENT_SITE_COUNT; ++i) {
        uint64_t next = i == CLIENT_SITE_COUNT ? 0u : 1u; /* 8 bytes, in 8-byte units */
        uint64_t raw;
        if (i == CLIENT_SITE_COUNT) {
            raw = UINT64_C(0x1010) | (next << 51u);  /* plain rebase, image offset */
        } else if (ARM64E_SITE[i].auth) {
            raw = CLIENT_SITES[i][0] | ((uint64_t)ARM64E_SITE[i].div << 32u) |
                  ((uint64_t)ARM64E_SITE[i].ad << 48u) | ((uint64_t)ARM64E_SITE[i].key << 49u) |
                  (next << 51u) | (UINT64_C(3) << 62u);
        } else {
            raw = CLIENT_SITES[i][0] | ((uint64_t)CLIENT_SITES[i][1] << 32u) |
                  (next << 51u) | (UINT64_C(1) << 62u);
        }
        w64(f + CLIENT_DATA + i * 8u, raw);
    }
    for (size_t i = 0u; !arm64e && i <= CLIENT_SITE_COUNT; ++i) {
        uint64_t next = i == CLIENT_SITE_COUNT ? 0u : 2u; /* 8 bytes, in 4-byte units */
        uint64_t raw = i == CLIENT_SITE_COUNT
            ? (UINT64_C(0x1010) | (next << 51u))  /* rebase to __DATA + 0x10 */
            : ((UINT64_C(1) << 63u) | (next << 51u) |
               ((uint64_t)CLIENT_SITES[i][1] << 24u) | CLIENT_SITES[i][0]);
        w64(f + CLIENT_DATA + i * 8u, raw);
    }
    return f;
}

static void bind_tests(void) {
    ios27_cache_info *info = &info_storage;
    static ios27_chained_plan plan;
    static ios27_cache_bindings bindings;
    for (unsigned version = 2u; version <= 5u; version += 3u) {
        fixture f = build(version, version == 2u ? 7u : 2u, version == 2u);
        ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
        uint8_t *client = build_client(CLIENT_IMPORTS, CLIENT_IMPORT_COUNT);
        uint8_t *original = malloc(CLIENT_SIZE);
        ios27_macho_info macho;
        char error[192];
        assert(original);
        memcpy(original, client, CLIENT_SIZE);
        add_exports(&f);
        assert(ios27_cache_parse(parts, 2u, info, error, sizeof(error)) == 0);
        assert(ios27_macho_parse(client, CLIENT_SIZE, &macho, error, sizeof(error)) == 0);
        if (ios27_chained_parse(client, CLIENT_SIZE, &macho, &plan, error, sizeof(error))) {
            fprintf(stderr, "client chained parse: %s\n", error);
            abort();
        }
        assert(plan.count == CLIENT_SITE_COUNT + 1u && plan.import_count == CLIENT_IMPORT_COUNT);
        for (unsigned pass = 0u; pass < 2u; ++pass) {
            const uint64_t slide = pass ? UINT64_C(0x4000000) : 0u;
            const uint64_t want[CLIENT_SITE_COUNT] = {
                IMAGE_ADDR[0] + 0x100u + slide, IMAGE_ADDR[0] + 0x108u + slide,
                IMAGE_ADDR[0] + 0x120u + slide, 0x1234u, IMAGE_ADDR[1] + 0x80u + slide, 0u, 0u,
            };
            memcpy(client, original, CLIENT_SIZE);
            assert(ios27_cache_bind_plan(info, parts, 2u, client, CLIENT_SIZE, &plan, slide,
                                         &bindings, error, sizeof(error)) == 0);
            assert(bindings.used == 6u && bindings.resolved == 4u && bindings.weak_missing == 2u &&
                   !bindings.missing && !bindings.unsupported);
            assert(bindings.imports[0].provider == 0u && bindings.imports[0].hops == 2u);
            assert(!strcmp(bindings.imports[0].dependency, PATHS[1]));
            assert(bindings.imports[1].flags == 0x10u);
            assert(bindings.imports[4].status == IOS27_CACHE_BIND_WEAK_MISSING &&
                   !strcmp(bindings.imports[4].missing_image, "/usr/lib/liboptional.dylib"));
            assert(bindings.imports[5].status == IOS27_CACHE_BIND_WEAK_MISSING &&
                   !strcmp(bindings.imports[5].missing_image, "/usr/lib/liboptional.dylib"));
            assert(!bindings.is_used[6] && bindings.imports[6].status == IOS27_CACHE_BIND_RESOLVED);
            assert(ios27_cache_bind_apply(info, parts, 2u, client, CLIENT_SIZE, &macho, &plan,
                                          slide, CLIENT_LOAD, &bindings, error, sizeof(error)) == 0);
            for (size_t i = 0u; i < CLIENT_SITE_COUNT; ++i)
                assert(r64(client + CLIENT_DATA + i * 8u) == want[i]);
            assert(r64(client + CLIENT_DATA + CLIENT_SITE_COUNT * 8u) == CLIENT_LOAD + 0x1010u);
            assert(!memcmp(client, original, CLIENT_DATA) &&
                   !memcmp(client + CLIENT_DATA + 0x100u, original + CLIENT_DATA + 0x100u,
                           CLIENT_SIZE - CLIENT_DATA - 0x100u));
        }
        assert(ios27_cache_bind_plan(info, parts, 2u, original, CLIENT_SIZE, &plan,
                                     info->max_slide + 1u, &bindings, error, sizeof(error)) < 0);
        free(client);
        {   /* refusals: required missing, TLV, special ordinal; the copy is unchanged */
            static const struct { client_import import; uint32_t status; } refuse[] = {
                {{"_nowhere", 1u, 0u}, IOS27_CACHE_BIND_MISSING},
                {{"_sub_broken", 2u, 0u}, IOS27_CACHE_BIND_MISSING},
                {{"_answer", 3u, 0u}, IOS27_CACHE_BIND_MISSING},
                {{"_self", 0u, 0u}, IOS27_CACHE_BIND_MISSING},        /* client exports nothing */
                {{"_main", 0xffu, 0u}, IOS27_CACHE_BIND_UNSUPPORTED}, /* MH_DYLIB: no main exec */
                {{"_flat", 0xfeu, 0u}, IOS27_CACHE_BIND_MISSING},     /* client + 4 deps searched */
            };
            for (size_t r = 0u; r < sizeof(refuse) / sizeof(refuse[0]); ++r) {
                client_import imports[CLIENT_IMPORT_COUNT];
                uint8_t *bad;
                memcpy(imports, CLIENT_IMPORTS, sizeof(imports));
                imports[3] = refuse[r].import;
                bad = build_client(imports, CLIENT_IMPORT_COUNT);
                memcpy(original, bad, CLIENT_SIZE);
                assert(ios27_macho_parse(bad, CLIENT_SIZE, &macho, error, sizeof(error)) == 0);
                assert(ios27_chained_parse(bad, CLIENT_SIZE, &macho, &plan, error, sizeof(error)) == 0);
                assert(ios27_cache_bind_plan(info, parts, 2u, bad, CLIENT_SIZE, &plan, 0u,
                                             &bindings, error, sizeof(error)) == 1);
                assert(bindings.imports[3].status == refuse[r].status);
                assert(bindings.resolved == 3u && bindings.missing + bindings.unsupported == 1u);
                assert(ios27_cache_bind_apply(info, parts, 2u, bad, CLIENT_SIZE, &macho, &plan,
                                              0u, CLIENT_LOAD, &bindings, error, sizeof(error)) != 0);
                assert(!memcmp(bad, original, CLIENT_SIZE));
                if (r == 0u) printf("  refused bind (required import absent): %s\n", error);
                free(bad);
            }
        }
        {   /* malformed: an ordinal past the dependency table */
            client_import imports[CLIENT_IMPORT_COUNT];
            uint8_t *bad;
            memcpy(imports, CLIENT_IMPORTS, sizeof(imports));
            imports[2].ordinal = 5u;
            bad = build_client(imports, CLIENT_IMPORT_COUNT);
            assert(ios27_macho_parse(bad, CLIENT_SIZE, &macho, error, sizeof(error)) == 0);
            assert(ios27_chained_parse(bad, CLIENT_SIZE, &macho, &plan, error, sizeof(error)) == 0);
            assert(ios27_cache_bind_plan(info, parts, 2u, bad, CLIENT_SIZE, &plan, 0u,
                                         &bindings, error, sizeof(error)) < 0);
            assert(strstr(error, "outside the dependency table") && !bindings.used);
            free(bad);
        }
        free(original);
        release(&f);
    }
    puts("dyld cache binds: client imports bound through cache reexports at slide 0 and 0x4000000, "
         "weak-missing zeroed, refusals leave the copy unchanged");
}

/* ---- phase 27g: libfixture rebuilt as a zero-filled host library -------- */

#define HOST_CODE_OFF 0x180u
#define HOST_CODE_SIZE 0x80u

/* Rewrite image 0 as libsystem_kernel: __TEXT gets one __text section over
 * [0x180, 0x200), so _sub_same (0x180) lands in it and _fixture_value
 * (0x100) does not. Keeps add_exports' trie. */
static void make_host_library(fixture *f, const char *id) {
    uint8_t *h = f->main + 0x1000u, *c = h + 32u;
    uint32_t trie_off = 0u, trie_size = 0u;
    size_t n = strlen(id) + 1u;
    uint32_t id_size = (uint32_t)((24u + n + 7u) & ~(size_t)7u);
    unsigned arm64e = !memcmp(f->main, "dyld_v1  arm64e", 15u);
    for (uint32_t i = 0u, count = r32(h + 16u); i < count; ++i) {
        if (r32(c) == 0x80000033u) { trie_off = r32(c + 8u); trie_size = r32(c + 12u); }
        c += r32(c + 4u);
    }
    assert(trie_size);
    memset(h, 0, HOST_CODE_OFF);
    w32(h, 0xfeedfacfu);
    w32(h + 4u, 0x0100000cu);
    w32(h + 8u, arm64e ? 2u : 0u);
    w32(h + 12u, 6u);
    c = h + 32u;
    image_segment(c, "__TEXT", IMAGE_ADDR[0], 0x1000u, 5u);
    w32(c + 4u, 72u + 80u);
    w32(c + 64u, 1u);
    memcpy(c + 72u, "__text", 6u);
    memcpy(c + 88u, "__TEXT", 6u);
    w64(c + 104u, IMAGE_ADDR[0] + HOST_CODE_OFF);
    w64(c + 112u, HOST_CODE_SIZE);
    w32(c + 120u, 0x1000u + HOST_CODE_OFF);
    w32(c + 124u, 2u);
    w32(c + 136u, 0x80000400u);
    c += 152u;
    w32(c, 0x32u); w32(c + 4u, 24u); w32(c + 8u, r32(f->main + 0xd8u)); c += 24u;
    w32(c, 0x19u); w32(c + 4u, 72u); memcpy(c + 8u, "__LINKEDIT", 10u);
    w64(c + 24u, LINKEDIT_ADDR); w64(c + 32u, LINKEDIT_SIZE);
    w64(c + 40u, LINKEDIT_OFF); w64(c + 48u, LINKEDIT_SIZE);
    w32(c + 56u, 1u); w32(c + 60u, 1u); c += 72u;
    w32(c, 0x80000033u); w32(c + 4u, 16u); w32(c + 8u, trie_off); w32(c + 12u, trie_size); c += 16u;
    w32(c, 0x0du); w32(c + 4u, id_size); w32(c + 8u, 24u); memcpy(c + 24u, id, n); c += id_size;
    w32(h + 16u, 5u);
    w32(h + 20u, (uint32_t)(c - (h + 32u)));
    assert(c <= h + HOST_CODE_OFF);
}

static void signed_bind_tests(void) {
    ios27_cache_info *info = &info_storage;
    static ios27_chained_plan plan;
    static ios27_cache_bindings bindings;
    fixture f = build(5u, 2u, 0u);
    ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
    uint8_t *client = build_client_ex(CLIENT_IMPORTS, CLIENT_IMPORT_COUNT, 1u);
    uint8_t *original = malloc(CLIENT_SIZE);
    const uint64_t slide = UINT64_C(0x8000000);
    ios27_macho_info macho;
    char error[192];
    unsigned calls = 0u;
    assert(original);
    memcpy(original, client, CLIENT_SIZE);
    add_exports(&f);
    assert(ios27_cache_parse(parts, 2u, info, error, sizeof(error)) == 0);
    assert(ios27_macho_parse(client, CLIENT_SIZE, &macho, error, sizeof(error)) == 0);
    /* the arm64 parser refuses arm64e formats; the arm64e parser accepts them */
    assert(ios27_chained_parse(client, CLIENT_SIZE, &macho, &plan, error, sizeof(error)) != 0);
    if (ios27_chained_parse_arm64e(client, CLIENT_SIZE, &macho, &plan, error, sizeof(error))) {
        fprintf(stderr, "arm64e client parse: %s\n", error);
        abort();
    }
    assert(plan.count == CLIENT_SITE_COUNT + 1u);
    /* unsigned apply and a missing signer are refused, copy unchanged */
    assert(ios27_cache_bind_apply(info, parts, 2u, client, CLIENT_SIZE, &macho, &plan, slide,
                                  CLIENT_LOAD, &bindings, error, sizeof(error)) != 0);
    assert(strstr(error, "requires a PAC signer") && !memcmp(client, original, CLIENT_SIZE));
    assert(ios27_cache_bind_apply_signed(info, parts, 2u, client, CLIENT_SIZE, &macho, &plan,
                                         slide, CLIENT_LOAD, NULL, NULL, &bindings,
                                         error, sizeof(error)) != 0);
    for (unsigned hw = 0u; hw < 2u; ++hw) {
        ios27_arm64e_signer signer = hw ? hw_signer : fake_signer;
        const uint64_t value[CLIENT_SITE_COUNT] = {
            IMAGE_ADDR[0] + 0x100u + slide, IMAGE_ADDR[0] + 0x108u + slide,
            IMAGE_ADDR[0] + 0x120u + slide, 0x1234u, IMAGE_ADDR[1] + 0x80u + slide, 0u, 0u,
        };
        if (hw && !ios27_arm64e_pac_available()) {
            puts("  arm64e cache bind with hardware PAC skipped: FEAT_PAuth not available");
            break;
        }
        memcpy(client, original, CLIENT_SIZE);
        calls = 0u;
        assert(ios27_cache_bind_apply_signed(info, parts, 2u, client, CLIENT_SIZE, &macho, &plan,
                                             slide, CLIENT_LOAD, signer, hw ? NULL : &calls,
                                             &bindings, error, sizeof(error)) == 0);
        assert(bindings.resolved == 4u && bindings.weak_missing == 2u);
        for (size_t i = 0u; i < CLIENT_SITE_COUNT; ++i) {
            uint64_t want = value[i], slot = CLIENT_LOAD + 0x1000u + i * 8u;
            if (ARM64E_SITE[i].auth && want) {
                ios27_arm64e_auth_fields a = {(uint8_t)ARM64E_SITE[i].key,
                                              (uint8_t)ARM64E_SITE[i].ad, ARM64E_SITE[i].div, 0};
                uint64_t mod = ios27_arm64e_modifier(&a, slot);
                want = hw ? ios27_arm64e_hw_sign(want, mod, ARM64E_SITE[i].key)
                          : fake_signer(want, mod, ARM64E_SITE[i].key, NULL);
            }
            assert(r64(client + CLIENT_DATA + i * 8u) == want);
        }
        assert(r64(client + CLIENT_DATA + CLIENT_SITE_COUNT * 8u) == CLIENT_LOAD + 0x1010u);
        if (!hw) assert(calls == 3u); /* the weak-missing auth slot stays an unsigned 0 */
        printf("arm64e cache bind: 3 authenticated binds signed (%s signer), weak auth slot left 0\n",
               hw ? "hardware PAC" : "deterministic");
    }
    release(&f);
    {   /* an arm64e client cannot bind against an arm64 cache */
        fixture g = build(2u, 7u, 1u);
        ios27_cache_part_input p2[2] = {{g.main, MAIN_SIZE}, {g.sub, SUB_SIZE}};
        add_exports(&g);
        assert(ios27_cache_parse(p2, 2u, info, error, sizeof(error)) == 0);
        assert(ios27_cache_bind_plan(info, p2, 2u, original, CLIENT_SIZE, &plan, 0u, &bindings,
                                     error, sizeof(error)) < 0);
        assert(strstr(error, "arm64e image cannot bind against an arm64 cache"));
        release(&g);
    }
    free(client);
    free(original);
}

/* ---- phase 27i: self, main-executable, flat and weak lookups ------------- */

#define CLIENT_TRIE 0x3000u

/* Give a built client its own export trie (in its __LINKEDIT). */
static void client_exports(uint8_t *client, trie_entry *e, size_t count) {
    uint8_t cmd[16] = {0};
    size_t n = write_trie(client + CLIENT_TRIE, 0x400u, e, count);
    w32(cmd, 0x80000033u);
    w32(cmd + 4u, 16u);
    w32(cmd + 8u, CLIENT_TRIE);
    w32(cmd + 12u, (uint32_t)n);
    append_command(client, cmd, 16u);
}

static const client_import SPECIAL_IMPORTS[] = {
    {"_client_local", 0u, 0u},       /* self */
    {"_sub_same", 0xfeu, 0u},        /* flat: the client's weak definition comes first */
    {"_sub_same", 0xfdu, 0u},        /* weak: libfixture's strong definition wins */
    {"_framework_entry", 0xfeu, 0u}, /* flat: found in dependency 1 */
    {"_client_weak", 0xfdu, 0u},     /* weak: only a weak definition exists */
    {"_nowhere", 0xfeu, 1u},         /* flat, weak import, absent everywhere */
    {"_client_abs", 0u, 0u},         /* declared, unused */
};

static uint8_t *build_special_client(void) {
    trie_entry own[] = {
        t_regular("_client_local", 0u, 0x40u),
        t_regular("_client_weak", 0x04u, 0x80u),
        t_regular("_sub_same", 0x04u, 0x90u),
        t_regular("_client_abs", 2u, 0x777u),
    };
    uint8_t *client = build_client(SPECIAL_IMPORTS, 7u);
    client_exports(client, own, sizeof(own) / sizeof(own[0]));
    return client;
}

static void special_ordinal_tests(void) {
    ios27_cache_info *info = &info_storage;
    static ios27_chained_plan plan;
    static ios27_cache_bindings bindings;
    fixture f = build(2u, 7u, 1u);
    ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
    const uint64_t slide = UINT64_C(0x4000000);
    uint8_t *client = build_special_client();
    trie_entry own[] = {
        t_regular("_client_local", 0u, 0x40u),
        t_regular("_client_weak", 0x04u, 0x80u),
        t_regular("_sub_same", 0x04u, 0x90u),
        t_regular("_client_abs", 2u, 0x777u),
    };
    ios27_macho_info macho;
    char error[192];
    const uint64_t want[CLIENT_SITE_COUNT] = {
        CLIENT_LOAD + 0x40u, CLIENT_LOAD + 0x48u, CLIENT_LOAD + 0x90u,
        IMAGE_ADDR[0] + 0x180u + slide, IMAGE_ADDR[1] + 0x80u + slide, CLIENT_LOAD + 0x80u, 0u,
    };
    add_exports(&f);
    assert(ios27_cache_parse(parts, 2u, info, error, sizeof(error)) == 0);
    assert(ios27_macho_parse(client, CLIENT_SIZE, &macho, error, sizeof(error)) == 0);
    assert(ios27_chained_parse(client, CLIENT_SIZE, &macho, &plan, error, sizeof(error)) == 0);
    assert(plan.imports[1].ordinal == -2 && plan.imports[2].ordinal == -3);
    {
        int planned = ios27_cache_bind_plan_at(info, parts, 2u, client, CLIENT_SIZE, &plan, slide,
                                               CLIENT_LOAD, &bindings, error, sizeof(error));
        if (planned) {
            fprintf(stderr, "special plan %d: %s\n", planned, error);
            for (size_t i = 0u; i < bindings.import_count; ++i)
                fprintf(stderr, "  %zu status=%u\n", i, bindings.imports[i].status);
            abort();
        }
    }
    assert(bindings.resolved == 5u && bindings.weak_missing == 1u && !bindings.missing);
    assert(bindings.imports[0].in_client && bindings.imports[1].in_client &&
           !bindings.imports[2].in_client && bindings.imports[2].provider == 0u &&
           !strcmp(bindings.imports[3].dependency, PATHS[1]) && bindings.imports[4].in_client);
    assert(bindings.imports[6].value == 0x777u && bindings.imports[6].in_client);
    /* the default plan uses the preferred base */
    {
        static ios27_cache_bindings preferred;
        assert(ios27_cache_bind_plan(info, parts, 2u, client, CLIENT_SIZE, &plan, slide, &preferred,
                                     error, sizeof(error)) == 0);
        assert(preferred.load_base == CLIENT_BASE && preferred.imports[0].value == CLIENT_BASE + 0x40u);
    }
    assert(ios27_cache_bind_apply(info, parts, 2u, client, CLIENT_SIZE, &macho, &plan, slide,
                                  CLIENT_LOAD, &bindings, error, sizeof(error)) == 0);
    for (size_t i = 0u; i < CLIENT_SITE_COUNT; ++i)
        assert(r64(client + CLIENT_DATA + i * 8u) == want[i]);
    free(client);
    {   /* main-executable ordinal: resolved through the client when it is MH_EXECUTE */
        static const client_import main_imports[] = {
            {"_client_local", 0xffu, 0u}, {"_client_local", 0xffu, 0u}, {"_fixture_abs", 4u, 0u},
            {"_framework_entry", 1u, 0u}, {"_client_local", 0u, 0u}, {"_client_local", 0u, 0u},
            {"_client_local", 0u, 0u},
        };
        uint8_t *exe = build_client(main_imports, 7u);
        w32(exe + 12u, 2u); /* MH_EXECUTE */
        client_exports(exe, own, sizeof(own) / sizeof(own[0]));
        assert(ios27_macho_parse(exe, CLIENT_SIZE, &macho, error, sizeof(error)) == 0);
        assert(ios27_chained_parse(exe, CLIENT_SIZE, &macho, &plan, error, sizeof(error)) == 0);
        assert(ios27_cache_bind_plan_at(info, parts, 2u, exe, CLIENT_SIZE, &plan, slide, CLIENT_LOAD,
                                        &bindings, error, sizeof(error)) == 0);
        assert(bindings.imports[0].in_client && bindings.imports[0].value == CLIENT_LOAD + 0x40u);
        free(exe);
    }
    {   /* self re-exports and thread-local self definitions stay unsupported */
        static const client_import self_imports[] = {
            {"_client_res", 0u, 0u}, {"_client_alias", 0u, 0u}, {"_fixture_abs", 4u, 0u},
            {"_framework_entry", 1u, 0u}, {"_client_res", 0xfeu, 0u}, {"_client_local", 0u, 0u},
            {"_client_local", 0u, 0u},
        };
        trie_entry odd[] = {
            t_regular("_client_local", 0u, 0x40u),
            t_resolver("_client_res", 0x100u, 0x120u),
            t_reexport("_client_alias", 1u, "_framework_entry"),
        };
        uint8_t *bad = build_client(self_imports, 7u), *before = malloc(CLIENT_SIZE);
        assert(before);
        client_exports(bad, odd, sizeof(odd) / sizeof(odd[0]));
        memcpy(before, bad, CLIENT_SIZE);
        assert(ios27_macho_parse(bad, CLIENT_SIZE, &macho, error, sizeof(error)) == 0);
        assert(ios27_chained_parse(bad, CLIENT_SIZE, &macho, &plan, error, sizeof(error)) == 0);
        assert(ios27_cache_bind_plan_at(info, parts, 2u, bad, CLIENT_SIZE, &plan, slide, CLIENT_LOAD,
                                        &bindings, error, sizeof(error)) == 1);
        assert(bindings.imports[0].status == IOS27_CACHE_BIND_UNSUPPORTED &&
               bindings.imports[1].status == IOS27_CACHE_BIND_UNSUPPORTED &&
               bindings.imports[4].status == IOS27_CACHE_BIND_UNSUPPORTED &&
               bindings.unsupported == 3u);
        assert(ios27_cache_bind_apply(info, parts, 2u, bad, CLIENT_SIZE, &macho, &plan, slide,
                                      CLIENT_LOAD, &bindings, error, sizeof(error)) != 0 &&
               !memcmp(bad, before, CLIENT_SIZE));
        free(bad);
        free(before);
    }
    release(&f);
    puts("dyld cache special ordinals: self, main-executable, flat and weak-coalesced lookups bound; "
         "self reexport and resolver refused");
}

/* ---- phase 27j: thread-local imports bound to TLV descriptors ------------ */

static void tlv_tests(void) {
    ios27_cache_info *info = &info_storage;
    static ios27_chained_plan plan;
    static ios27_cache_bindings bindings;
    static const client_import imports[] = {
        {"_fixture_tls", 4u, 0u},  /* direct */
        {"_fixture_tls", 1u, 0u},  /* through the framework's implicit reexport */
        {"_fixture_abs", 4u, 0u}, {"_framework_entry", 1u, 0u},
        {"_fixture_tls", 0xfeu, 0u}, /* flat */
        {"_fixture_value", 4u, 0u}, {"_fixture_value", 4u, 0u},
    };
    const uint64_t slide = UINT64_C(0x4000000);
    for (unsigned version = 2u; version <= 5u; version += 3u) {
        fixture f = build(version, version == 2u ? 7u : 2u, version == 2u);
        ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
        uint8_t *client = build_client(imports, 7u), *before = malloc(CLIENT_SIZE);
        ios27_cache_symbol sym;
        ios27_macho_info macho;
        char error[192];
        assert(before);
        add_exports(&f);
        assert(ios27_cache_parse(parts, 2u, info, error, sizeof(error)) == 0);
        assert(ios27_cache_resolve_symbol(info, parts, 2u, 1u, "_fixture_tls", &sym,
                                          error, sizeof(error)) == 0);
        assert(sym.address == TLV_ADDR && (sym.flags & 3u) == 1u && sym.hops == 1u);
        assert(ios27_macho_parse(client, CLIENT_SIZE, &macho, error, sizeof(error)) == 0);
        assert(ios27_chained_parse(client, CLIENT_SIZE, &macho, &plan, error, sizeof(error)) == 0);
        assert(ios27_cache_bind_apply(info, parts, 2u, client, CLIENT_SIZE, &macho, &plan, slide,
                                      CLIENT_LOAD, &bindings, error, sizeof(error)) == 0);
        assert(bindings.resolved == 6u && bindings.tlv == 3u);
        for (size_t i = 0u; i < 3u; ++i) {
            size_t site = i == 0u ? 0u : i == 1u ? 2u : 5u; /* sites of imports 0, 1, 4 */
            assert(r64(client + CLIENT_DATA + site * 8u) == TLV_ADDR + slide + (site == 1u ? 8u : 0u));
        }
        assert(r64(client + CLIENT_DATA + 8u) == TLV_ADDR + slide + 8u); /* addend on import 0 */
        /* the descriptor must be in S_THREAD_LOCAL_VARIABLES, inside the section */
        {
            uint8_t *header = f.main + 0x1000u, *c = header + 32u, *seg = NULL;
            for (uint32_t i = 0u; i < r32(header + 16u); ++i) {
                if (r32(c) == 0x19u && !memcmp(c + 8u, "__DATA", 7u)) seg = c;
                c += r32(c + 4u);
            }
            assert(seg);
            w32(seg + 136u, 0u); /* now S_REGULAR */
            memcpy(before, client, CLIENT_SIZE);
            assert(ios27_cache_resolve_symbol(info, parts, 2u, 0u, "_fixture_tls", &sym,
                                              error, sizeof(error)) < 0);
            assert(strstr(error, "not a TLV descriptor"));
            assert(ios27_cache_bind_plan(info, parts, 2u, client, CLIENT_SIZE, &plan, slide,
                                         &bindings, error, sizeof(error)) < 0);
            w32(seg + 136u, 0x13u);
            w64(seg + 112u, 16u); /* section shorter than one descriptor */
            assert(ios27_cache_resolve_symbol(info, parts, 2u, 0u, "_fixture_tls", &sym,
                                              error, sizeof(error)) < 0);
            w64(seg + 112u, 24u);
        }
        {   /* a client's own TLV export outside any TLV section is malformed */
            static const client_import self_tlv[] = {
                {"_client_tls", 0u, 0u}, {"_fixture_abs", 4u, 0u}, {"_fixture_abs", 4u, 0u},
                {"_framework_entry", 1u, 0u}, {"_fixture_abs", 4u, 0u}, {"_fixture_abs", 4u, 0u},
                {"_fixture_abs", 4u, 0u},
            };
            trie_entry own[] = {t_regular("_client_tls", 1u, 0x1100u)};
            uint8_t *bad = build_client(self_tlv, 7u);
            client_exports(bad, own, 1u);
            assert(ios27_macho_parse(bad, CLIENT_SIZE, &macho, error, sizeof(error)) == 0);
            assert(ios27_chained_parse(bad, CLIENT_SIZE, &macho, &plan, error, sizeof(error)) == 0);
            assert(ios27_cache_bind_plan(info, parts, 2u, bad, CLIENT_SIZE, &plan, 0u, &bindings,
                                         error, sizeof(error)) < 0);
            assert(strstr(error, "client thread-local export is not a TLV descriptor"));
            free(bad);
        }
        free(client);
        free(before);
        release(&f);
    }
    puts("dyld cache TLV binds: thread-local imports bound to slid __thread_vars descriptors "
         "(direct, reexported, flat); descriptor placement enforced");
}

/* ---- phase 27l: an import census past the 256-entry plan limit ---------- */

#define BIG_IMPORTS 3000u
#define BIG_SIZE 0x40000u

/* A dylib whose chained import table alone (no bind sites) has BIG_IMPORTS
 * entries in the given DYLD_CHAINED_IMPORT* format, cycling through the
 * fixture's resolvable, weak-missing, required-missing and special cases. */
static uint8_t *build_big_client(uint32_t format) {
    static const struct { const char *name; uint8_t ordinal; unsigned weak; } cycle[] = {
        {"_sub_alias", 1u, 0u}, {"_fixture_tls", 4u, 0u}, {"_fixture_abs", 4u, 0u},
        {"_optional_value", 3u, 1u}, {"_nowhere", 2u, 0u}, {"_framework_entry", 0xfeu, 0u},
        {"_fixture_value", 0xfdu, 0u}, {"_fixture_value", 0xffu, 0u},
    };
    static const char *const deps[4] = {
        "/System/Library/Frameworks/Fixture.framework/Fixture",
        "/usr/lib/system/libsub.dylib", "/usr/lib/liboptional.dylib",
        "/usr/lib/libfixture.dylib",
    };
    const uint32_t width = format == 1u ? 4u : format == 2u ? 8u : 16u;
    uint8_t *f = calloc(1u, BIG_SIZE), *cmd, *fx;
    uint32_t imports_off = 32u, symbols_off = imports_off + BIG_IMPORTS * width, name_at = 0u;
    uint32_t names[8];
    assert(f);
    w32(f, 0xfeedfacfu);
    w32(f + 4u, 0x0100000cu);
    w32(f + 12u, 6u);
    cmd = f + 32u;
    client_segment(cmd, "__TEXT", CLIENT_BASE, 0x1000u, 0u, 5u); cmd += 72u;
    client_segment(cmd, "__LINKEDIT", CLIENT_BASE + 0x1000u, BIG_SIZE - 0x1000u, 0x1000u, 1u); cmd += 72u;
    for (unsigned i = 0u; i < 4u; ++i) {
        size_t n = strlen(deps[i]) + 1u;
        uint32_t cs = (uint32_t)((24u + n + 7u) & ~(size_t)7u);
        w32(cmd, i == 2u ? IOS27_DYLD_LC_LOAD_WEAK_DYLIB : IOS27_DYLD_LC_LOAD_DYLIB);
        w32(cmd + 4u, cs);
        w32(cmd + 8u, 24u);
        memcpy(cmd + 24u, deps[i], n);
        cmd += cs;
    }
    w32(cmd, 0x80000034u);
    w32(cmd + 4u, 16u);
    w32(cmd + 8u, 0x1000u);
    cmd += 16u;
    w32(f + 16u, 2u + 4u + 1u);
    w32(f + 20u, (uint32_t)(cmd - (f + 32u)));
    fx = f + 0x1000u;
    w32(fx + 4u, 28u);  /* starts: one segment table with no chains */
    w32(fx + 8u, imports_off);
    w32(fx + 12u, symbols_off);
    w32(fx + 16u, BIG_IMPORTS);
    w32(fx + 20u, format);
    w32(fx + 28u, 0u);
    for (unsigned c = 0u; c < 8u; ++c) {
        size_t n = strlen(cycle[c].name) + 1u;
        names[c] = name_at;
        memcpy(fx + symbols_off + name_at, cycle[c].name, n);
        name_at += (uint32_t)n;
    }
    for (uint32_t i = 0u; i < BIG_IMPORTS; ++i) {
        unsigned c = i % 8u;
        uint8_t *e = fx + imports_off + i * width;
        if (width == 16u) {
            uint16_t o = cycle[c].ordinal >= 0xfdu ? (uint16_t)(0xff00u | cycle[c].ordinal)
                                                   : cycle[c].ordinal;
            w32(e, o | (cycle[c].weak ? 0x10000u : 0u));
            w32(e + 4u, names[c]);
            w64(e + 8u, 0u);
        } else {
            w32(e, cycle[c].ordinal | (cycle[c].weak ? 0x100u : 0u) | (names[c] << 9u));
            if (width == 8u) w32(e + 4u, 0u);
        }
    }
    w32(f + 32u + r32(f + 20u) - 16u + 12u, symbols_off + name_at);
    assert(0x1000u + symbols_off + name_at <= BIG_SIZE);
    return f;
}

static void census_tests(void) {
    ios27_cache_info *info = &info_storage;
    fixture f = build(2u, 7u, 1u);
    ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
    char error[192];
    add_exports(&f);
    assert(ios27_cache_parse(parts, 2u, info, error, sizeof(error)) == 0);
    for (uint32_t format = 1u; format <= 3u; ++format) {
        uint8_t *big = build_big_client(format);
        ios27_cache_census c;
        ios27_macho_info macho;
        static ios27_chained_plan plan;
        if (ios27_cache_import_census(info, parts, 2u, big, BIG_SIZE, 0u, NULL, NULL, &c,
                                      error, sizeof(error))) {
            fprintf(stderr, "census format %u: %s\n", format, error);
            abort();
        }
        /* 375 full cycles: 5 resolved (1 TLV), 1 weak-missing, 1 missing,
         * 1 unsupported (main-executable ordinal in a dylib) */
        assert(c.imports == BIG_IMPORTS && c.resolved == 1875u && c.tlv == 375u &&
               c.weak_missing == 375u && c.missing == 375u && c.unsupported == 375u &&
               !c.host_placeholder && c.per_ordinal_special == 1125u);
        /* the bounded chained plan refuses this table; the census does not */
        assert(ios27_macho_parse(big, BIG_SIZE, &macho, error, sizeof(error)) == 0);
        assert(ios27_chained_parse(big, BIG_SIZE, &macho, &plan, error, sizeof(error)) != 0);
        /* a corrupt name offset is malformed, never read out of bounds */
        w32(big + 0x1000u + 32u + 5u * (format == 1u ? 4u : format == 2u ? 8u : 16u) +
            (format == 3u ? 4u : 0u), format == 3u ? 0x7fffffffu : (0x7fffffu << 9u) | 1u);
        assert(ios27_cache_import_census(info, parts, 2u, big, BIG_SIZE, 0u, NULL, NULL, &c,
                                         error, sizeof(error)) < 0 && !c.imports);
        free(big);
    }
    release(&f);
    puts("dyld cache import census: 3000-import tables in all three import formats classified "
         "past the 256-entry plan limit");
}

static void placeholder_tests(void) {
    ios27_cache_info *info = &info_storage;
    static ios27_chained_plan plan;
    static ios27_cache_bindings bindings;
    for (unsigned version = 2u; version <= 5u; version += 3u) {
        fixture f = build(version, version == 2u ? 7u : 2u, version == 2u);
        ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
        ios27_cache_placeholders ranges;
        ios27_cache_symbol sym;
        ios27_macho_info macho;
        client_import imports[CLIENT_IMPORT_COUNT];
        uint8_t *client, *original = malloc(CLIENT_SIZE);
        char error[192];
        assert(original);
        add_exports(&f);
        make_host_library(&f, "/usr/lib/system/libsystem_kernel.dylib");
        assert(ios27_cache_parse(parts, 2u, info, error, sizeof(error)) == 0);
        assert(ios27_cache_host_placeholders(info, parts, 2u, 0u, &ranges, error, sizeof(error)) == 0);
        assert(ranges.count == 1u && ranges.zero_bytes == HOST_CODE_SIZE);
        assert(ranges.start[0] == IMAGE_ADDR[0] + HOST_CODE_OFF &&
               ranges.end[0] == IMAGE_ADDR[0] + HOST_CODE_OFF + HOST_CODE_SIZE);
        assert(ios27_cache_host_placeholders(info, parts, 2u, 1u, &ranges, error, sizeof(error)) == 0 &&
               !ranges.count);
        assert(ios27_cache_resolve_symbol(info, parts, 2u, 0u, "_sub_same", &sym,
                                          error, sizeof(error)) == 0 && sym.host_placeholder);
        assert(ios27_cache_resolve_symbol(info, parts, 2u, 2u, "_sub_same", &sym,
                                          error, sizeof(error)) == 0 && sym.host_placeholder &&
               sym.hops == 1u);
        assert(ios27_cache_resolve_symbol(info, parts, 2u, 0u, "_fixture_value", &sym,
                                          error, sizeof(error)) == 0 && !sym.host_placeholder);
        assert(ios27_cache_resolve_symbol(info, parts, 2u, 0u, "_fixture_abs", &sym,
                                          error, sizeof(error)) == 0 && !sym.host_placeholder);
        memcpy(imports, CLIENT_IMPORTS, sizeof(imports));
        imports[3] = (client_import){"_sub_same", 2u, 0u};
        client = build_client(imports, CLIENT_IMPORT_COUNT);
        memcpy(original, client, CLIENT_SIZE);
        assert(ios27_macho_parse(client, CLIENT_SIZE, &macho, error, sizeof(error)) == 0);
        assert(ios27_chained_parse(client, CLIENT_SIZE, &macho, &plan, error, sizeof(error)) == 0);
        assert(ios27_cache_bind_plan(info, parts, 2u, client, CLIENT_SIZE, &plan, 0u, &bindings,
                                     error, sizeof(error)) == 1);
        assert(bindings.imports[3].status == IOS27_CACHE_BIND_HOST_PLACEHOLDER &&
               bindings.host_placeholder == 1u && bindings.resolved == 3u);
        assert(bindings.imports[3].value == IMAGE_ADDR[0] + HOST_CODE_OFF);
        assert(ios27_cache_bind_apply(info, parts, 2u, client, CLIENT_SIZE, &macho, &plan, 0u,
                                      CLIENT_LOAD, &bindings, error, sizeof(error)) != 0);
        assert(strstr(error, "zero-filled simulator host code") && !memcmp(client, original, CLIENT_SIZE));
        if (version == 2u) printf("  refused bind (host placeholder): %s\n", error);
        /* one non-zero instruction byte: unclassified, binding proceeds */
        f.main[0x1000u + HOST_CODE_OFF + 0x40u] = 0x1fu;
        assert(ios27_cache_host_placeholders(info, parts, 2u, 0u, &ranges, error, sizeof(error)) == 0 &&
               !ranges.count);
        assert(ios27_cache_bind_plan(info, parts, 2u, client, CLIENT_SIZE, &plan, 0u, &bindings,
                                     error, sizeof(error)) == 0 &&
               bindings.imports[3].status == IOS27_CACHE_BIND_RESOLVED);
        f.main[0x1000u + HOST_CODE_OFF + 0x40u] = 0u;
        /* not one of the three host libraries: never classified */
        make_host_library(&f, "/usr/lib/system/libsystem_c.dylib");
        assert(ios27_cache_host_placeholders(info, parts, 2u, 0u, &ranges, error, sizeof(error)) == 0 &&
               !ranges.count);
        make_host_library(&f, "/usr/lib/system/libsystem_pthread.dylib");
        assert(ios27_cache_host_placeholders(info, parts, 2u, 0u, &ranges, error, sizeof(error)) == 0 &&
               ranges.count == 1u);
        {   /* malformed host code sections are refused */
            uint8_t *sec = f.main + 0x1000u + 32u + 72u;
            static const struct { uint32_t at; uint32_t value; } bad[] = {
                {64u, 0x80000401u},  /* not S_REGULAR */
                {32u, 0x182u},       /* misaligned address (low word) */
                {48u, 0x1000u + HOST_CODE_OFF + 4u}, /* file/VM offset mismatch */
            };
            for (size_t i = 0u; i < sizeof(bad) / sizeof(bad[0]); ++i) {
                uint32_t saved = r32(sec + bad[i].at);
                w32(sec + bad[i].at, i == 1u ? (uint32_t)(IMAGE_ADDR[0] + 0x182u) : bad[i].value);
                assert(ios27_cache_host_placeholders(info, parts, 2u, 0u, &ranges,
                                                     error, sizeof(error)) != 0);
                assert(strstr(error, "invalid simulator host code section") && !ranges.count);
                w32(sec + bad[i].at, saved);
            }
            w32(f.main + 0x1000u + 32u + 60u, 7u); /* rwx __TEXT */
            assert(ios27_cache_host_placeholders(info, parts, 2u, 0u, &ranges, error, sizeof(error)) != 0);
            w32(f.main + 0x1000u + 32u + 60u, 5u);
        }
        free(client);
        free(original);
        release(&f);
    }
    puts("dyld cache host placeholders: zero-filled host code detected, binds into it refused, "
         "non-zero or non-host code unclassified");
}

static void patch_table_tests(void) {
    fixture f = build(2u, 7u, 1u);
    ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
    ios27_cache_info *info = &info_storage;
    ios27_cache_patch_summary summary;
    char error[192];
    uint8_t *patch;

    assert(ios27_cache_parse(parts, 2u, info, error, sizeof(error)) == 0);
    assert(ios27_cache_inspect_patch_table(info, parts, 2u, &summary,
                                          error, sizeof(error)) == 0);
    assert(summary.version == 0u && summary.address == 0u && summary.size == 0u);
    assert(ios27_cache_validate_patch_records(info, parts, 2u, &summary,
                                             error, sizeof(error)) == 0);
    assert(summary.version == 0u);

    patch = add_patch_table(&f);
    assert(ios27_cache_parse(parts, 2u, info, error, sizeof(error)) == 0);
    assert(ios27_cache_inspect_patch_table(info, parts, 2u, &summary,
                                          error, sizeof(error)) == 0);
    assert(summary.version == 4u && summary.location_version == 0u);
    assert(summary.address == PATCH_ADDR && summary.size == PATCH_SIZE);
    assert(summary.images == 3u && summary.exports == 1u && summary.clients == 1u);
    assert(summary.client_exports == 1u && summary.locations == 1u &&
           summary.name_bytes == 8u);
    assert(summary.got_clients == 3u && summary.got_exports == 1u &&
           summary.got_locations == 1u);
    assert(ios27_cache_validate_patch_records(info, parts, 2u, &summary,
                                             error, sizeof(error)) == 0);
    assert(summary.version == 4u && summary.exports == 1u && summary.got_locations == 1u);

    const struct { size_t offset; uint32_t value; const char *diagnostic; } bad_records[] = {
        {0xa4u, 2u, "image has an invalid client or export range"},
        {0xacu, 2u, "image has an invalid client or export range"},
        {0x104u, 2u, "invalid GOT export range"},
        {0xd4u, 8u, "export name is empty or out of bounds"},
        {0xd4u, 7u, "export name is empty or out of bounds"},
        {0xfcu, 0x61616161u, "export name is empty or out of bounds"},
        {0xd8u, 3u, "client has an invalid image or export range"},
        {0xe0u, 2u, "client has an invalid image or export range"},
        {0xe4u, 1u, "client export has an invalid export or location reference"},
        {0xecu, 2u, "client export has an invalid export or location reference"},
        {0x118u, 1u, "GOT export has an invalid export or location reference"},
        {0x120u, 2u, "GOT export has an invalid export or location reference"},
        {0x128u, REGION_SIZE - 7u, "GOT location is outside the shared region"},
    };
    for (size_t i = 0u; i < sizeof(bad_records) / sizeof(bad_records[0]); ++i) {
        uint8_t *field = patch + bad_records[i].offset;
        uint32_t saved = r32(field);
        w32(field, bad_records[i].value);
        assert(ios27_cache_inspect_patch_table(info, parts, 2u, &summary,
                                              error, sizeof(error)) == 0);
        assert(ios27_cache_validate_patch_records(info, parts, 2u, &summary,
                                                 error, sizeof(error)) != 0);
        assert(strstr(error, bad_records[i].diagnostic));
        assert(summary.version == 0u && summary.address == 0u && summary.size == 0u);
        w32(field, saved);
    }

    const struct { uint8_t *field; uint64_t value; const char *diagnostic; } invalid[] = {
        {f.main + 0x98u, 0u, "table extent"},
        {f.main + 0x98u, REGION + 0x20000u, "header is outside mapped data"},
        {f.main + 0xa0u, 151u, "table extent"},
        {patch, 3u, "table version"},
        {patch, (UINT64_C(1) << 32u) | 4u, "table version"},
        {patch + 8u, PATCH_ADDR + 8u, "overlapping"},
        {patch + 8u, PATCH_ADDR + 0xa1u, "unaligned"},
        {patch + 16u, UINT64_MAX, "outside its table"},
        {patch + 16u, 2u, "image count mismatch"},
    };
    for (size_t i = 0u; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        uint64_t saved = r64(invalid[i].field);
        w64(invalid[i].field, invalid[i].value);
        assert(ios27_cache_inspect_patch_table(info, parts, 2u, &summary,
                                              error, sizeof(error)) != 0);
        assert(strstr(error, invalid[i].diagnostic));
        assert(summary.version == 0u && summary.address == 0u && summary.size == 0u);
        w64(invalid[i].field, saved);
    }
    parts[1].size = PATCH_OFF + 0xa0u; /* header fits, first array does not */
    assert(ios27_cache_inspect_patch_table(info, parts, 2u, &summary,
                                          error, sizeof(error)) != 0);
    assert(strstr(error, "array is outside mapped data"));
    release(&f);
    puts("dyld cache patch table: v4 subcache layout and records checked");
}

static void patch_image_tests(void) {
    fixture f = build(2u, 7u, 1u);
    ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
    ios27_cache_info *info = &info_storage;
    ios27_cache_patch_image_summary summary;
    char error[192];
    uint8_t *patch;

    assert(ios27_cache_parse(parts, 2u, info, error, sizeof(error)) == 0);
    assert(ios27_cache_inspect_patch_image(info, parts, 2u, 0u, &summary,
                                          error, sizeof(error)) == 0);
    assert(summary.version == 0u);

    patch = add_patch_table(&f);
    /* Give the third image the patch ranges so selection must use its index. */
    memcpy(patch + 0xc0u, patch + 0xa0u, 16u);
    memset(patch + 0xa0u, 0, 16u);
    memcpy(patch + 0x110u, patch + 0x100u, 8u);
    memset(patch + 0x100u, 0, 8u);
    assert(ios27_cache_parse(parts, 2u, info, error, sizeof(error)) == 0);
    assert(ios27_cache_inspect_patch_image(info, parts, 2u, 0u, &summary,
                                          error, sizeof(error)) == 0);
    assert(summary.version == 4u && summary.clients == 0u && summary.exports == 0u &&
           summary.client_export_refs == 0u && summary.got_location_refs == 0u);
    assert(ios27_cache_inspect_patch_image(info, parts, 2u, 2u, &summary,
                                          error, sizeof(error)) == 0);
    assert(summary.version == 4u && summary.clients == 1u && summary.exports == 1u);
    assert(summary.client_export_refs == 1u && summary.got_exports == 1u &&
           summary.got_location_refs == 1u);
    assert(ios27_cache_inspect_patch_image(info, parts, 2u, 3u, &summary,
                                          error, sizeof(error)) != 0);
    assert(summary.version == 0u && strstr(error, "image index is out of bounds"));

    w32(patch + 0xe0u, 2u);
    assert(ios27_cache_inspect_patch_image(info, parts, 2u, 2u, &summary,
                                          error, sizeof(error)) != 0);
    assert(summary.version == 0u && strstr(error, "client has an invalid"));
    w32(patch + 0xe0u, 1u);

    w32(patch + 0x120u, 2u);
    assert(ios27_cache_inspect_patch_image(info, parts, 2u, 2u, &summary,
                                          error, sizeof(error)) != 0);
    assert(summary.version == 0u && strstr(error, "invalid location range"));
    w32(patch + 0x120u, 1u);

    w32(patch + 0xccu, 0u);
    w32(patch + 0xbcu, 1u); /* The referenced export now belongs to image 1. */
    assert(ios27_cache_inspect_patch_image(info, parts, 2u, 2u, &summary,
                                          error, sizeof(error)) != 0);
    assert(summary.version == 0u && strstr(error, "selected image's export range"));
    release(&f);
    puts("dyld cache patch image: selected and empty images, invalid references checked");
}

static void slide_tests(void) {
    ios27_cache_info *info = &info_storage;
    const uint64_t amount = UINT64_C(0x8000000);
    for (unsigned version = 2u; version <= 5u; version += (version == 3u ? 2u : 1u)) {
        fixture f = build(version, 2u, 0u);
        uint8_t *data = malloc(DATA_SIZE), *orig = malloc(DATA_SIZE);
        expect e[8];
        size_t n = expected_for(version, e), rebased = 0u, dry = 0u;
        unsigned calls = 0u;
        assert(data && orig);
        assert(parse(&f, info) == 0);
        memcpy(data, f.main + DATA_OFF, DATA_SIZE);
        memcpy(orig, data, DATA_SIZE);
        /* validation-only walk writes nothing and needs no signer */
        assert(slide(&f, info, NULL, amount, NULL, &dry) == 0 && dry == n);
        if (version != 2u) {
            /* writing authenticated rebases without a signer is refused */
            assert(slide(&f, info, data, amount, NULL, &rebased) != 0);
            assert(!memcmp(data, orig, DATA_SIZE));
        }
        {
            ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
            char error[192];
            assert(ios27_cache_slide_mapping(info, parts, 2u, data_mapping_index(info),
                                             data, amount, fake_signer, &calls,
                                             &rebased, error, sizeof(error)) == 0);
        }
        assert(rebased == n);
        for (size_t i = 0u; i < n; ++i) {
            uint64_t got = r64(data + e[i].off), want;
            if (e[i].kind == 1u) {
                want = 0u;
            } else if (e[i].kind == 0u) {
                want = (e[i].target + amount) | e[i].high;
            } else {
                ios27_arm64e_auth_fields a = {(uint8_t)e[i].key, (uint8_t)e[i].addr_div,
                                              e[i].div, 0};
                want = fake_signer(e[i].target + amount,
                                   ios27_arm64e_modifier(&a, DATA_ADDR + amount + e[i].off),
                                   e[i].key, NULL);
            }
            assert(got == want);
            w64(data + e[i].off, r64(orig + e[i].off)); /* restore for diff */
        }
        assert(!memcmp(data, orig, DATA_SIZE)); /* nothing else was written */
        assert(calls == (version == 2u ? 0u : 2u));
        /* zero slide is legal and only strips chain metadata */
        memcpy(data, orig, DATA_SIZE);
        assert(slide(&f, info, data, 0u, fake_signer, &rebased) == 0);
        if (version == 2u) assert(r64(data + 0x10u) == REGION + 0x1000u);
        printf("slide info v%u: %zu rebases applied at slide 0x%llx\n", version,
               rebased, (unsigned long long)amount);
        free(data); free(orig);
        release(&f);
    }
}

/* Mutate a fresh fixture, then require that sliding fails and the output
 * copy is untouched. */
typedef void (*mutator)(fixture *f);
static void expect_slide_failure(unsigned version, mutator mutate, uint64_t amount,
                                 const char *why) {
    ios27_cache_info *info = &info_storage;
    fixture f = build(version, 2u, 0u);
    ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
    uint8_t *data = malloc(DATA_SIZE), *orig = malloc(DATA_SIZE);
    char error[192] = "";
    size_t rebased = 99u;
    assert(data && orig);
    if (mutate) mutate(&f);
    assert(parse(&f, info) == 0);
    memcpy(data, f.main + DATA_OFF, DATA_SIZE);
    memcpy(orig, data, DATA_SIZE);
    assert(ios27_cache_slide_mapping(info, parts, 2u, data_mapping_index(info),
                                     data, amount, fake_signer, NULL, &rebased,
                                     error, sizeof(error)) != 0);
    assert(rebased == 0u && error[0]);
    assert(!memcmp(data, orig, DATA_SIZE));
    printf("  refused v%u (%s): %s\n", version, why, error);
    free(data); free(orig);
    release(&f);
}

static void m_delta_leaves_page(fixture *f) { w64(f->main + DATA_OFF + 0x40u, v2(REGION, 0x3fc0u)); }
static void m_extras_overlap(fixture *f) { w16(f->main + SLIDE_OFF + 46u, 0x8000u | (0x20u / 4u)); }
static void m_target_outside(fixture *f) { w64(f->main + DATA_OFF + 0x40u, v2(REGION + REGION_SIZE + 8u, 0u)); }
static void m_page_count(fixture *f) { w32(f->main + SLIDE_OFF + 12u, 3u); }
static void m_extras_index(fixture *f) { w16(f->main + SLIDE_OFF + 42u, 0x8000u | 5u); }
static void m_delta_mask(fixture *f) { w64(f->main + SLIDE_OFF + 24u, UINT64_C(0x00ff0f0000000000)); }
static void m_v2_reserved_start(fixture *f) { w16(f->main + SLIDE_OFF + 40u, 0x4004u); }
static void m_v3_misaligned(fixture *f) { w16(f->main + SLIDE_OFF + 24u, 0x14u); }
static void m_v3_reserved(fixture *f) {
    uint8_t *p = f->main + DATA_OFF + 0x18u;
    w64(p, r64(p) | (UINT64_C(1) << 62u));
}
static void m_v3_auth_outside(fixture *f) {
    w64(f->main + DATA_OFF + 0x40u, v3_auth(0x200000u, 0u, 0u, 0u, 0u));
}
static void m_v5_reserved(fixture *f) {
    uint8_t *p = f->main + DATA_OFF + 0x10u;
    w64(p, r64(p) | (UINT64_C(1) << 45u));
}
static void m_v5_loop(fixture *f) {
    /* last link points back to the first entry: must be refused, not spun */
    w64(f->main + DATA_OFF + 0x40u, v5_auth(0xc020u, 0x77u, 0u, 1u, 0u) |
        ((uint64_t)0u << 52u));
    w64(f->main + DATA_OFF + 0x10u, v5_reg(0x1000u, 0x5au, 8u));
    w64(f->main + DATA_OFF + 0x18u, v5_auth(0x2000u, 0x1234u, 1u, 0u, 0u) |
        ((uint64_t)0x7ffu << 52u));
}

static void slide_failure_tests(void) {
    expect_slide_failure(2u, m_delta_leaves_page, 0x4000u, "chain leaves page");
    expect_slide_failure(2u, m_extras_overlap, 0x4000u, "overlapping extras chains");
    expect_slide_failure(2u, m_target_outside, 0x4000u, "target outside region");
    expect_slide_failure(2u, m_page_count, 0x4000u, "page count mismatch");
    expect_slide_failure(2u, m_extras_index, 0x4000u, "extras index out of bounds");
    expect_slide_failure(2u, m_delta_mask, 0x4000u, "non-contiguous delta mask");
    expect_slide_failure(2u, m_v2_reserved_start, 0x4000u, "reserved page attributes");
    expect_slide_failure(2u, NULL, 0x4001u, "unaligned slide");
    expect_slide_failure(2u, NULL, MAX_SLIDE + 0x4000u, "slide beyond max_slide");
    expect_slide_failure(3u, m_v3_misaligned, 0x4000u, "misaligned page start");
    expect_slide_failure(3u, m_v3_reserved, 0x4000u, "v3 reserved bit");
    expect_slide_failure(3u, m_v3_auth_outside, 0x4000u, "v3 auth target outside region");
    expect_slide_failure(5u, m_v5_reserved, 0x4000u, "v5 reserved bits");
    expect_slide_failure(5u, m_v5_loop, 0x4000u, "v5 chain runs off page");
}

static void expect_parse_failure(unsigned version, mutator mutate, const char *why) {
    ios27_cache_info *info = &info_storage;
    fixture f = build(version, 7u, 1u);
    char error[192] = "";
    ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
    mutate(&f);
    assert(ios27_cache_parse(parts, 2u, info, error, sizeof(error)) != 0);
    assert(error[0] && info->mapping_count == 0u && info->part_count == 0u);
    printf("  refused cache (%s): %s\n", why, error);
    release(&f);
}

static void p_magic(fixture *f) { f->main[8] = 'x'; }
static void p_header_size(fixture *f) { w32(f->main + 0x10u, 0x100u); }
static void p_no_mappings(fixture *f) { w32(f->main + 0x14u, 0u); }
static void p_prot(fixture *f) { w32(f->main + 0x220u + 28u, 7u); }
static void p_overlap(fixture *f) {
    /* move the subcache onto the main DATA mapping */
    w64(f->main + 0x320u, 0x8000u);
    w64(f->sub + 0x200u, REGION + 0x8000u);
}
static void p_sub_uuid(fixture *f) { f->sub[0x58u] ^= 1u; }
static void p_sub_base(fixture *f) { w64(f->main + 0x320u, SUB_VM + 0x4000u); }
static void p_sub_platform(fixture *f) { w32(f->sub + 0xd8u, 1u); }
static void p_suffix(fixture *f) { memcpy(f->main + 0x328u, ".0/", 4u); }
static void p_dup_path(fixture *f) { w32(f->main + 0x350u + 32u + 24u, r32(f->main + 0x350u + 24u)); }
static void p_rel_path(fixture *f) { f->main[0x3b0u] = 'u'; }
static void p_path_oob(fixture *f) { w32(f->main + 0x350u + 24u, MAIN_SIZE + 1u); }
static void p_slide_geometry(fixture *f) { w64(f->main + 0x298u + 8u, DATA_SIZE - 0x4000u); }
static void p_slide_version(fixture *f) { w32(f->main + SLIDE_OFF, 3u); }
static void p_outside_region(fixture *f) { w64(f->main + 0x240u, REGION + REGION_SIZE); }
static void p_max_slide(fixture *f) { w64(f->main + 0xf0u, REGION + 1u); }
static void p_file_span(fixture *f) { w64(f->main + 0x240u + 8u, 0x8000u); }
static void p_too_many_subs(fixture *f) { w32(f->main + 0x18cu, 64u); }

static void parse_failure_tests(void) {
    expect_parse_failure(2u, p_magic, "bad magic");
    expect_parse_failure(2u, p_header_size, "header smaller than image table fields");
    expect_parse_failure(2u, p_no_mappings, "zero mappings");
    expect_parse_failure(2u, p_prot, "initProt exceeds maxProt");
    expect_parse_failure(2u, p_overlap, "subcache overlaps next mapping or region");
    expect_parse_failure(2u, p_sub_uuid, "subcache UUID mismatch");
    expect_parse_failure(2u, p_sub_base, "subcache base mismatch");
    expect_parse_failure(2u, p_sub_platform, "subcache platform mismatch");
    expect_parse_failure(2u, p_suffix, "invalid suffix characters");
    expect_parse_failure(2u, p_dup_path, "duplicate image path");
    expect_parse_failure(2u, p_rel_path, "relative image path");
    expect_parse_failure(2u, p_path_oob, "image path out of bounds");
    expect_parse_failure(2u, p_slide_geometry, "slide table geometry mismatch");
    expect_parse_failure(2u, p_slide_version, "v3 slide info in arm64 cache");
    expect_parse_failure(2u, p_outside_region, "mapping outside shared region");
    expect_parse_failure(2u, p_max_slide, "max_slide beyond region start");
    expect_parse_failure(2u, p_file_span, "mapping beyond file");
    expect_parse_failure(2u, p_too_many_subs, "too many subcaches");
    {   /* wrong number of part files */
        fixture f = build(2u, 7u, 1u);
        ios27_cache_part_input one[1] = {{f.main, MAIN_SIZE}};
        char error[192];
        assert(ios27_cache_parse(one, 1u, &info_storage, error, sizeof(error)) != 0);
        release(&f);
    }
    {   /* every truncation of the main header fails cleanly */
        fixture f = build(2u, 7u, 1u);
        char error[192];
        for (size_t n = 0u; n < 0x400u; n += 7u)
            assert(ios27_cache_parse_main(f.main, n, &info_storage, error,
                                          sizeof(error)) != 0);
        release(&f);
    }
}

static uint32_t rng_state = 0x27b0c0deu;
static uint32_t rng(void) {
    rng_state ^= rng_state << 13u;
    rng_state ^= rng_state >> 17u;
    rng_state ^= rng_state << 5u;
    return rng_state;
}

/* Deterministic mutation sweep: never crash, never write past the copy. */
static void mutation_sweep(void) {
    size_t accepted = 0u, refused = 0u;
    uint8_t *data = malloc(DATA_SIZE + 64u);
    assert(data);
    for (unsigned iter = 0u; iter < 6000u; ++iter) {
        unsigned version = (iter % 3u) == 0u ? 2u : ((iter % 3u) == 1u ? 3u : 5u);
        fixture f = build(version, 2u, 0u);
        ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
        char error[192];
        unsigned flips = 1u + rng() % 4u;
        for (unsigned k = 0u; k < flips; ++k) {
            uint32_t where = rng() % 4u;
            uint32_t at = where == 0u ? rng() % 0x400u
                        : where == 1u ? SLIDE_OFF + rng() % 48u
                        : where == 2u ? DATA_OFF + rng() % 0x200u
                        : DATA_OFF + PAGE + 0x100u + rng() % 0x10u;
            f.main[at] ^= (uint8_t)(1u << (rng() % 8u));
        }
        if (ios27_cache_parse(parts, 2u, &info_storage, error, sizeof(error)) != 0) {
            ++refused;
        } else {
            for (size_t i = 0u; i < info_storage.mapping_count; ++i) {
                const ios27_cache_mapping *m = &info_storage.mappings[i];
                size_t rebased;
                if (!m->slide_version || m->size > DATA_SIZE) continue;
                memset(data + m->size, 0xee, 64u);
                memcpy(data, parts[m->part].bytes + m->file_offset, (size_t)m->size);
                if (ios27_cache_slide_mapping(&info_storage, parts, 2u, i, data,
                                              0x4000u, fake_signer, NULL,
                                              &rebased, error, sizeof(error)) == 0)
                    ++accepted;
                else
                    ++refused;
                for (unsigned k = 0u; k < 64u; ++k) assert(data[m->size + k] == 0xeeu);
            }
        }
        release(&f);
    }
    free(data);
    printf("mutation sweep: 6000 fixtures, %zu slid, %zu refused, no crash\n",
           accepted, refused);
}

#if defined(__linux__)
typedef struct {
    char dir[PATH_MAX];
    int fds[2];
    void *views[2];
    ios27_cache_part_input parts[2];
} on_disk;

static void write_all(const char *path, const uint8_t *bytes, size_t n) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    assert(fd >= 0);
    assert(write(fd, bytes, n) == (ssize_t)n);
    assert(close(fd) == 0);
}

static on_disk stage(const fixture *f) {
    on_disk d;
    char path[sizeof(d.dir) + sizeof("/cache.01")];
    const char *tmp = getenv("TMPDIR");
    const uint8_t *bytes[2] = {f->main, f->sub};
    const size_t sizes[2] = {MAIN_SIZE, SUB_SIZE};
    int n = snprintf(d.dir, sizeof(d.dir), "%s/ios27-cachemap-XXXXXX",
                     tmp && *tmp ? tmp : "/tmp");
    assert(n > 0 && (size_t)n < sizeof(d.dir));
    assert(mkdtemp(d.dir));
    for (unsigned i = 0u; i < 2u; ++i) {
        snprintf(path, sizeof(path), "%s/cache%s", d.dir, i ? ".01" : "");
        write_all(path, bytes[i], sizes[i]);
        d.fds[i] = open(path, O_RDONLY | O_CLOEXEC);
        assert(d.fds[i] >= 0);
        d.views[i] = mmap(NULL, sizes[i], PROT_READ, MAP_PRIVATE, d.fds[i], 0);
        assert(d.views[i] != MAP_FAILED);
        d.parts[i].bytes = d.views[i];
        d.parts[i].size = sizes[i];
    }
    return d;
}

static void unstage(on_disk *d) {
    char path[sizeof(d->dir) + sizeof("/cache.01")];
    const size_t sizes[2] = {MAIN_SIZE, SUB_SIZE};
    for (unsigned i = 0u; i < 2u; ++i) {
        assert(munmap(d->views[i], sizes[i]) == 0);
        assert(close(d->fds[i]) == 0);
        snprintf(path, sizeof(path), "%s/cache%s", d->dir, i ? ".01" : "");
        assert(unlink(path) == 0);
    }
    assert(rmdir(d->dir) == 0);
}

static int range_free(uint64_t address, size_t size) {
    void *p = mmap((void *)(uintptr_t)address, size, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) return 0;
    assert(munmap(p, size) == 0);
    return p == (void *)(uintptr_t)address;
}

static int write_faults(volatile uint8_t *where) {
    int status;
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid) {
        struct rlimit none = {0, 0};
        (void)setrlimit(RLIMIT_CORE, &none);
        alarm(5u);
        *where = 0x55u;
        _exit(0);
    }
    assert(waitpid(pid, &status, 0) == pid);
    return WIFSIGNALED(status) && (WTERMSIG(status) == SIGSEGV || WTERMSIG(status) == SIGBUS);
}

static void native_map_tests(void) {
    ios27_cache_info *info = &info_storage;
    static ios27_cache_mapped mapped;
    char error[192];
    long page = sysconf(_SC_PAGESIZE);
    if (page != 4096L && page != 16384L) {
        printf("native cache map skipped: unsupported host page size %ld\n", page);
        return;
    }
    {   /* arm64 v2 simulator fixture at slide 0 and at a non-zero slide */
        fixture f = build(2u, 7u, 1u);
        on_disk d = stage(&f);
        expect e[8];
        size_t n = expected_for(2u, e);
        assert(ios27_cache_parse(d.parts, 2u, info, error, sizeof(error)) == 0);
        for (unsigned pass = 0u; pass < 2u; ++pass) {
            uint64_t slide = pass ? UINT64_C(0x4000000) : 0u;
            const uint8_t *data = (const uint8_t *)(uintptr_t)(DATA_ADDR + slide);
            if (!range_free(REGION + slide, 0x44000u)) {
                printf("native cache map skipped: preferred region 0x%llx occupied\n",
                       (unsigned long long)(REGION + slide));
                continue;
            }
            if (ios27_cache_map(info, d.parts, d.fds, 2u, slide, NULL, NULL, &mapped,
                                error, sizeof(error)) != 0) {
                fprintf(stderr, "cache map failed: %s\n", error);
                abort();
            }
            assert(mapped.count == 4u && mapped.rebased == n && mapped.slide == slide);
            assert(!memcmp((const void *)(uintptr_t)(REGION + slide), f.main, 0x4000u));
            assert(!memcmp((const void *)(uintptr_t)(REGION + SUB_VM + slide), f.sub, SUB_SIZE));
            for (size_t i = 0u; i < n; ++i)
                assert(r64(data + e[i].off) == (e[i].kind == 1u ? 0u : e[i].target + slide));
            assert(write_faults((volatile uint8_t *)(uintptr_t)(REGION + slide + 0x10u)));
            assert(write_faults((volatile uint8_t *)(uintptr_t)(REGION + 0xc000u + slide)));
            assert(!write_faults((volatile uint8_t *)(uintptr_t)(DATA_ADDR + slide + 0x800u)));
            ios27_cache_unmap(&mapped);
            assert(mapped.count == 0u && range_free(REGION + slide, 0x44000u));
            printf("native cache map: 4 mappings at slide 0x%llx, %zu rebases, text/linkedit read-only, no exec\n",
                   (unsigned long long)slide, n);
        }
        {   /* an occupied DATA range is refused and nothing is left behind */
            void *blocker = mmap((void *)(uintptr_t)DATA_ADDR, 0x4000u, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (blocker == (void *)(uintptr_t)DATA_ADDR) {
                *(volatile uint8_t *)blocker = 0x27u;
                assert(ios27_cache_map(info, d.parts, d.fds, 2u, 0u, NULL, NULL, &mapped,
                                       error, sizeof(error)) != 0);
                assert(strstr(error, "already occupied") && mapped.count == 0u);
                assert(range_free(REGION, 0x4000u));
                assert(*(volatile uint8_t *)blocker == 0x27u);
                assert(munmap(blocker, 0x4000u) == 0);
                printf("  refused map (occupied range): %s\n", error);
            }
        }
        {   /* descriptors must match the parsed parts */
            int swapped[2] = {d.fds[1], d.fds[0]};
            assert(ios27_cache_map(info, d.parts, swapped, 2u, 0u, NULL, NULL, &mapped,
                                   error, sizeof(error)) != 0 && mapped.count == 0u);
            printf("  refused map (descriptor/part mismatch): %s\n", error);
            assert(ios27_cache_map(info, d.parts, d.fds, 2u, 0x800u, NULL, NULL,
                                   &mapped, error, sizeof(error)) != 0);
            assert(ios27_cache_map(info, d.parts, d.fds, 2u, MAX_SLIDE + 0x4000u, NULL,
                                   NULL, &mapped, error, sizeof(error)) != 0);
        }
        {   /* another build can have a subcache of exactly the same size */
            fixture other = build(2u, 7u, 1u);
            other.sub[0x58u] ^= 1u;
            on_disk different = stage(&other);
            int wrong[2] = {d.fds[0], different.fds[1]};
            assert(different.parts[1].size == d.parts[1].size);
            assert(ios27_cache_map(info, d.parts, wrong, 2u, 0u, NULL, NULL, &mapped,
                                   error, sizeof(error)) != 0 && mapped.count == 0u);
            assert(strstr(error, "descriptor does not match"));
            unstage(&different);
            release(&other);
        }
        {
            uint64_t address = info->mappings[0].address;
            info->mappings[0].address = UINTPTR_MAX - (uint64_t)page + 1u;
            assert(ios27_cache_map(info, d.parts, d.fds, 2u, PAGE, NULL, NULL, &mapped,
                                   error, sizeof(error)) != 0 && mapped.count == 0u);
            assert(strstr(error, "invalid cache mapping geometry"));
            info->mappings[0].address = address;
        }
        unstage(&d);
        release(&f);
    }
    {   /* no slide info: only slide 0 */
        fixture f = build(2u, 7u, 1u);
        on_disk d;
        w32(f.main + 0x13cu, 0u);
        d = stage(&f);
        assert(ios27_cache_parse(d.parts, 2u, info, error, sizeof(error)) == 0);
        assert(ios27_cache_map(info, d.parts, d.fds, 2u, 0x4000u, NULL, NULL, &mapped,
                               error, sizeof(error)) != 0);
        printf("  refused map (slide without slide info): %s\n", error);
        unstage(&d);
        release(&f);
    }
    for (unsigned version = 3u; version <= 5u; version += 2u) {
        /* arm64e: auth rebases signed in place (fake signer, then hardware) */
        fixture f = build(version, 2u, 0u);
        on_disk d = stage(&f);
        const uint64_t slide = UINT64_C(0x8000000);
        const uint8_t *data = (const uint8_t *)(uintptr_t)(DATA_ADDR + slide);
        expect e[8];
        size_t n = expected_for(version, e);
        assert(ios27_cache_parse(d.parts, 2u, info, error, sizeof(error)) == 0);
        if (!range_free(REGION + slide, 0x44000u)) { unstage(&d); release(&f); continue; }
        assert(ios27_cache_map(info, d.parts, d.fds, 2u, slide, NULL, NULL, &mapped,
                               error, sizeof(error)) != 0 && mapped.count == 0u);
        for (unsigned hw = 0u; hw < 2u; ++hw) {
            ios27_arm64e_signer signer = hw ? hw_signer : fake_signer;
            if (hw && !ios27_arm64e_pac_available()) break;
            assert(ios27_cache_map(info, d.parts, d.fds, 2u, slide, signer, NULL, &mapped,
                                   error, sizeof(error)) == 0);
            for (size_t i = 0u; i < n; ++i) {
                ios27_arm64e_auth_fields a = {(uint8_t)e[i].key, (uint8_t)e[i].addr_div,
                                              e[i].div, 0};
                uint64_t target = e[i].target + slide, want;
                if (e[i].kind != 2u) {
                    want = target | e[i].high;
                } else {
                    uint64_t mod = ios27_arm64e_modifier(&a, DATA_ADDR + slide + e[i].off);
                    want = hw ? ios27_arm64e_hw_sign(target, mod, e[i].key)
                              : fake_signer(target, mod, e[i].key, NULL);
                }
                assert(r64(data + e[i].off) == want);
            }
            ios27_cache_unmap(&mapped);
            printf("native cache map v%u: auth rebases signed in place (%s signer)\n",
                   version, hw ? "hardware PAC" : "deterministic");
        }
        unstage(&d);
        release(&f);
    }
}
/* Phase 27h: bind a client against the live mapping and read the bound
 * addresses back from the mapped (read-only, non-executable) cache. */
static void live_bind_tests(void) {
    ios27_cache_info *info = &info_storage;
    static ios27_cache_mapped mapped;
    static ios27_chained_plan plan;
    static ios27_cache_bindings bindings;
    for (unsigned version = 2u; version <= 5u; version += 3u) {
        fixture f = build(version, version == 2u ? 7u : 2u, version == 2u);
        uint8_t *client = build_client_ex(CLIENT_IMPORTS, CLIENT_IMPORT_COUNT, version == 5u);
        const uint64_t slide = UINT64_C(0x4000000);
        ios27_macho_info macho;
        on_disk d;
        size_t checked = 0u;
        char error[192];
        add_exports(&f);
        d = stage(&f);
        assert(ios27_cache_parse(d.parts, 2u, info, error, sizeof(error)) == 0);
        if (!range_free(REGION + slide, 0x44000u)) {
            printf("live cache bind skipped: region occupied\n");
            unstage(&d); release(&f); free(client);
            continue;
        }
        assert(ios27_cache_map(info, d.parts, d.fds, 2u, slide, version == 5u ? fake_signer : NULL,
                               NULL, &mapped, error, sizeof(error)) == 0);
        assert(ios27_macho_parse(client, CLIENT_SIZE, &macho, error, sizeof(error)) == 0);
        assert((version == 5u ? ios27_chained_parse_arm64e : ios27_chained_parse)(
                   client, CLIENT_SIZE, &macho, &plan, error, sizeof(error)) == 0);
        assert(version == 5u
               ? ios27_cache_bind_apply_signed(info, d.parts, 2u, client,
                                               CLIENT_SIZE, &macho, &plan, slide, CLIENT_LOAD,
                                               fake_signer, NULL, &bindings, error, sizeof(error)) == 0
               : ios27_cache_bind_apply(info, d.parts, 2u, client, CLIENT_SIZE, &macho, &plan, slide,
                                        CLIENT_LOAD, &bindings, error, sizeof(error)) == 0);
        assert(ios27_cache_bind_check_mapped(&bindings, &mapped, &checked, error, sizeof(error)) == 0);
        assert(checked == 3u); /* _sub_alias, _fixture_resolved, _framework_entry */
        for (size_t i = 0u; i < bindings.import_count; ++i) {
            const ios27_cache_import_binding *b = &bindings.imports[i];
            const uint8_t *live, *file;
            if (!bindings.is_used[i] || b->status != IOS27_CACHE_BIND_RESOLVED || (b->flags & 3u) == 2u)
                continue;
            live = (const uint8_t *)(uintptr_t)b->value;
            file = (b->unslid >= REGION + SUB_VM ? f.sub + (b->unslid - REGION - SUB_VM)
                                                  : f.main + (b->unslid - REGION));
            assert(!memcmp(live, file, 16u)); /* the slid address is the mapped cache byte */
        }
        assert(write_faults((volatile uint8_t *)(uintptr_t)bindings.imports[0].value));
        {   /* a plan for another slide does not match this mapping */
            static ios27_cache_bindings other;
            assert(ios27_cache_bind_plan(info, d.parts, 2u, client, CLIENT_SIZE, &plan, 0u, &other,
                                         error, sizeof(error)) == 0);
            assert(ios27_cache_bind_check_mapped(&other, &mapped, &checked, error, sizeof(error)) != 0);
            assert(strstr(error, "different slide") && !checked);
        }
        ios27_cache_unmap(&mapped);
        assert(ios27_cache_bind_check_mapped(&bindings, &mapped, &checked, error, sizeof(error)) != 0);
        printf("live cache bind v%u: %zu bound addresses inside the mapping at slide 0x%llx, "
               "bytes match the cache file, targets read-only\n",
               version, (size_t)3u, (unsigned long long)slide);
        unstage(&d);
        release(&f);
        free(client);
    }
}

/* Phase 27k: the client itself, loaded next to the live cache. Every bound
 * slot is read back from the loaded client's own __DATA page. */
static void client_load_tests(void) {
    ios27_cache_info *info = &info_storage;
    static ios27_cache_mapped mapped;
    static ios27_cache_client loaded;
    static ios27_cache_bindings bindings;
    if (sysconf(_SC_PAGESIZE) != 4096) {
        puts("cache client load skipped: fixture segments are 4 KiB, host pages are not");
        return;
    }
    for (unsigned version = 2u; version <= 5u; version += 3u) {
        fixture f = build(version, version == 2u ? 7u : 2u, version == 2u);
        uint8_t *client = build_client_ex(CLIENT_IMPORTS, CLIENT_IMPORT_COUNT, version == 5u);
        uint8_t *before = malloc(CLIENT_SIZE);
        const uint64_t slide = UINT64_C(0x4000000);
        on_disk d;
        char error[192];
        uint64_t base;
        assert(before);
        memcpy(before, client, CLIENT_SIZE);
        add_exports(&f);
        d = stage(&f);
        assert(ios27_cache_parse(d.parts, 2u, info, error, sizeof(error)) == 0);
        if (!range_free(REGION + slide, 0x44000u)) {
            printf("cache client load skipped: region occupied\n");
            unstage(&d); release(&f); free(client); free(before);
            continue;
        }
        assert(ios27_cache_map(info, d.parts, d.fds, 2u, slide, version == 5u ? fake_signer : NULL,
                               NULL, &mapped, error, sizeof(error)) == 0);
        if (version == 5u) /* an arm64e client without a signer is refused, nothing left mapped */
            assert(ios27_cache_client_load(info, d.parts, 2u, &mapped, client, CLIENT_SIZE, NULL, NULL,
                                           &loaded, &bindings, error, sizeof(error)) != 0 &&
                   !loaded.base);
        if (ios27_cache_client_load(info, d.parts, 2u, &mapped, client, CLIENT_SIZE,
                                    version == 5u ? fake_signer : NULL, NULL, &loaded, &bindings,
                                    error, sizeof(error))) {
            fprintf(stderr, "client load: %s\n", error);
            abort();
        }
        assert(!memcmp(client, before, CLIENT_SIZE)); /* the file bytes are never written */
        base = (uint64_t)(uintptr_t)loaded.base;
        assert(loaded.preferred_base == CLIENT_BASE && loaded.size == 0x4000u);
        assert(loaded.segment_count == 3u && loaded.exec_withheld == 1u);
        assert(!strcmp(loaded.segments[0].name, "__TEXT") && loaded.segments[0].prot == PROT_READ);
        assert(loaded.segments[1].prot == (PROT_READ | PROT_WRITE));
        {
            const uint8_t *data = (const uint8_t *)loaded.base + 0x1000u;
            const uint64_t want[3] = {IMAGE_ADDR[0] + 0x100u + slide, IMAGE_ADDR[0] + 0x108u + slide,
                                      IMAGE_ADDR[0] + 0x120u + slide};
            for (size_t i = 0u; i < 3u; ++i) {
                uint64_t got = r64(data + i * 8u);
                if (version == 5u && ARM64E_SITE[i].auth) {
                    ios27_arm64e_auth_fields a = {(uint8_t)ARM64E_SITE[i].key,
                                                  (uint8_t)ARM64E_SITE[i].ad, ARM64E_SITE[i].div, 0};
                    assert(got == fake_signer(want[i], ios27_arm64e_modifier(&a, base + 0x1000u + i * 8u),
                                              ARM64E_SITE[i].key, NULL));
                } else {
                    assert(got == want[i]);
                }
            }
            /* the internal rebase points into the loaded client, not its file */
            assert(r64(data + CLIENT_SITE_COUNT * 8u) == base + 0x1010u);
            /* a slot bound into the cache dereferences to the cache's own bytes */
            if (version == 2u)
                assert(!memcmp((const void *)(uintptr_t)r64(data),
                               f.main + (IMAGE_ADDR[0] + 0x100u - REGION), 16u));
        }
        assert(write_faults((volatile uint8_t *)loaded.base));                 /* __TEXT r-- */
        assert(!write_faults((volatile uint8_t *)loaded.base + 0x1000u + 0x200u)); /* __DATA rw- */
        ios27_cache_client_unload(&loaded);
        assert(range_free(base, 0x4000u));
        {   /* a client planned against an unrelated slide cannot load */
            static ios27_cache_mapped other;
            other = mapped;
            other.slide = 0u;
            assert(ios27_cache_client_load(info, d.parts, 2u, &other, client, CLIENT_SIZE,
                                           version == 5u ? fake_signer : NULL, NULL, &loaded,
                                           &bindings, error, sizeof(error)) != 0);
            assert(!loaded.base && !bindings.plan);
        }
        {   /* misaligned segments are refused before anything is mapped */
            uint8_t *bad = malloc(CLIENT_SIZE);
            assert(bad);
            memcpy(bad, client, CLIENT_SIZE);
            w64(bad + 32u + 72u + 24u, CLIENT_BASE + 0x1800u);
            assert(ios27_cache_client_load(info, d.parts, 2u, &mapped, bad, CLIENT_SIZE,
                                           version == 5u ? fake_signer : NULL, NULL, &loaded,
                                           &bindings, error, sizeof(error)) != 0 && !loaded.base);
            free(bad);
        }
        ios27_cache_unmap(&mapped);
        printf("cache client load v%u: client mapped beside the cache, 8 fixups at its runtime base, "
               "text read-only (exec withheld), /proc/self/maps verified\n", version);
        unstage(&d);
        release(&f);
        free(client);
        free(before);
    }
}

/* Phase 27m: a client past every plan limit. 4096 chained fixups across
 * 2 x 16 KiB pages of __DATA (one bind per import for 3000 resolvable,
 * weak-missing and TLV imports, then rebases), in ADDEND64 import format so
 * the bounded plan cannot parse it at all. */
#define HUGE_IMPORTS 3000u
#define HUGE_FIXUPS 4096u
#define HUGE_DATA 0x4000u
#define HUGE_DATA_SIZE 0x8000u
#define HUGE_LINKEDIT (HUGE_DATA + HUGE_DATA_SIZE)
#define HUGE_SIZE (HUGE_LINKEDIT + 0x20000u)

static const struct { const char *name; uint8_t ordinal; unsigned weak; int64_t addend; } HUGE_CYCLE[] = {
    {"_sub_alias", 1u, 0u, 0}, {"_fixture_tls", 4u, 0u, 0}, {"_fixture_abs", 4u, 0u, 16},
    {"_optional_value", 3u, 1u, 0}, {"_framework_entry", 0xfeu, 0u, -8},
    {"_fixture_value", 0xfdu, 0u, 0x10000},
};
#define HUGE_CYCLE_N 6u

static uint8_t *build_huge_client(void) {
    static const char *const deps[4] = {
        "/System/Library/Frameworks/Fixture.framework/Fixture",
        "/usr/lib/system/libsub.dylib", "/usr/lib/liboptional.dylib",
        "/usr/lib/libfixture.dylib",
    };
    uint8_t *f = calloc(1u, HUGE_SIZE), *cmd, *fx;
    uint32_t starts = 32u, seg_info, imports_off, symbols_off, name_at = 0u, names[HUGE_CYCLE_N];
    assert(f);
    w32(f, 0xfeedfacfu);
    w32(f + 4u, 0x0100000cu);
    w32(f + 12u, 6u);
    cmd = f + 32u;
    client_segment(cmd, "__TEXT", CLIENT_BASE, HUGE_DATA, 0u, 5u); cmd += 72u;
    client_segment(cmd, "__DATA", CLIENT_BASE + HUGE_DATA, HUGE_DATA_SIZE, HUGE_DATA, 3u); cmd += 72u;
    client_segment(cmd, "__LINKEDIT", CLIENT_BASE + HUGE_LINKEDIT, HUGE_SIZE - HUGE_LINKEDIT,
                   HUGE_LINKEDIT, 1u); cmd += 72u;
    for (unsigned i = 0u; i < 4u; ++i) {
        size_t n = strlen(deps[i]) + 1u;
        uint32_t cs = (uint32_t)((24u + n + 7u) & ~(size_t)7u);
        w32(cmd, i == 2u ? IOS27_DYLD_LC_LOAD_WEAK_DYLIB : IOS27_DYLD_LC_LOAD_DYLIB);
        w32(cmd + 4u, cs);
        w32(cmd + 8u, 24u);
        memcpy(cmd + 24u, deps[i], n);
        cmd += cs;
    }
    w32(cmd, 0x80000034u); w32(cmd + 4u, 16u); w32(cmd + 8u, HUGE_LINKEDIT); cmd += 16u;
    w32(f + 16u, 3u + 4u + 1u);
    w32(f + 20u, (uint32_t)(cmd - (f + 32u)));
    fx = f + HUGE_LINKEDIT;
    /* starts_in_image: 3 segments, only __DATA has chains */
    w32(fx + starts, 3u);
    seg_info = 16u;
    w32(fx + starts + 8u, seg_info);
    w32(fx + starts + seg_info, 22u + 2u * 2u);
    w16(fx + starts + seg_info + 4u, 0x4000u);
    w16(fx + starts + seg_info + 6u, 6u);
    w64(fx + starts + seg_info + 8u, HUGE_DATA);
    w16(fx + starts + seg_info + 20u, 2u);
    w16(fx + starts + seg_info + 22u, 0u);
    w16(fx + starts + seg_info + 24u, 0u);
    imports_off = 128u;
    symbols_off = imports_off + HUGE_IMPORTS * 16u;
    w32(fx + 4u, starts);
    w32(fx + 8u, imports_off);
    w32(fx + 12u, symbols_off);
    w32(fx + 16u, HUGE_IMPORTS);
    w32(fx + 20u, 3u); /* DYLD_CHAINED_IMPORT_ADDEND64 */
    for (unsigned c = 0u; c < HUGE_CYCLE_N; ++c) {
        size_t n = strlen(HUGE_CYCLE[c].name) + 1u;
        names[c] = name_at;
        memcpy(fx + symbols_off + name_at, HUGE_CYCLE[c].name, n);
        name_at += (uint32_t)n;
    }
    for (uint32_t i = 0u; i < HUGE_IMPORTS; ++i) {
        unsigned c = i % HUGE_CYCLE_N;
        uint8_t *e = fx + imports_off + i * 16u;
        uint16_t o = HUGE_CYCLE[c].ordinal >= 0xfdu ? (uint16_t)(0xff00u | HUGE_CYCLE[c].ordinal)
                                                    : HUGE_CYCLE[c].ordinal;
        w32(e, o | (HUGE_CYCLE[c].weak ? 0x10000u : 0u));
        w32(e + 4u, names[c]);
        w64(e + 8u, (uint64_t)HUGE_CYCLE[c].addend);
    }
    w32(f + 32u + r32(f + 20u) - 16u + 12u, symbols_off + name_at);
    /* 2048 slots per 16 KiB page, 8-byte stride (next = 2 in 4-byte units) */
    for (uint32_t k = 0u; k < HUGE_FIXUPS; ++k) {
        uint64_t next = (k % 2048u) == 2047u ? 0u : 2u, raw;
        if (k < HUGE_IMPORTS)
            raw = (UINT64_C(1) << 63u) | (next << 51u) | k;
        else
            raw = (next << 51u) | (uint64_t)(HUGE_DATA + 8u * (k - HUGE_IMPORTS));
        w64(f + HUGE_DATA + 8u * k, raw);
    }
    return f;
}

static void huge_client_tests(void) {
    ios27_cache_info *info = &info_storage;
    static ios27_cache_mapped mapped;
    static ios27_cache_client loaded;
    static ios27_cache_bindings bindings;
    static ios27_chained_plan plan;
    fixture f = build(2u, 7u, 1u);
    uint8_t *client = build_huge_client(), *copy = malloc(HUGE_SIZE);
    const uint64_t slide = UINT64_C(0x4000000);
    ios27_cache_census census;
    ios27_macho_info macho;
    on_disk d;
    size_t applied = 0u;
    char error[192];
    assert(copy);
    add_exports(&f);
    d = stage(&f);
    assert(ios27_cache_parse(d.parts, 2u, info, error, sizeof(error)) == 0);
    assert(ios27_macho_parse(client, HUGE_SIZE, &macho, error, sizeof(error)) == 0);
    assert(ios27_chained_parse(client, HUGE_SIZE, &macho, &plan, error, sizeof(error)) != 0);
    /* in-buffer bind at an arbitrary base */
    memcpy(copy, client, HUGE_SIZE);
    if (ios27_cache_bind_image(info, d.parts, 2u, copy, HUGE_SIZE, &macho, slide, CLIENT_LOAD,
                               NULL, NULL, &census, &applied, error, sizeof(error))) {
        fprintf(stderr, "huge bind: %s\n", error);
        abort();
    }
    assert(applied == HUGE_FIXUPS && census.imports == HUGE_IMPORTS && census.resolved == 2500u &&
           census.weak_missing == 500u && census.tlv == 500u && !census.missing);
    for (uint32_t k = 0u; k < HUGE_FIXUPS; ++k) {
        uint64_t got = r64(copy + HUGE_DATA + 8u * k), want;
        if (k >= HUGE_IMPORTS) {
            want = CLIENT_LOAD + HUGE_DATA + 8u * (k - HUGE_IMPORTS);
        } else {
            unsigned c = k % HUGE_CYCLE_N;
            const uint64_t base[HUGE_CYCLE_N] = {
                IMAGE_ADDR[0] + 0x100u + slide, TLV_ADDR + slide, 0x1234u, 0u,
                IMAGE_ADDR[1] + 0x80u + slide, IMAGE_ADDR[0] + 0x100u + slide,
            };
            want = c == 3u ? 0u : base[c] + (uint64_t)HUGE_CYCLE[c].addend;
        }
        if (got != want) {
            fprintf(stderr, "huge slot %u: 0x%llx != 0x%llx\n", k, (unsigned long long)got,
                    (unsigned long long)want);
            abort();
        }
    }
    /* a single required-missing import refuses everything, copy unchanged */
    {
        uint8_t *bad = malloc(HUGE_SIZE);
        assert(bad);
        memcpy(bad, client, HUGE_SIZE);
        w32(bad + HUGE_LINKEDIT + 128u + 2999u * 16u, 3u); /* last import: required, uncached */
        memcpy(copy, bad, HUGE_SIZE);
        assert(ios27_cache_bind_image(info, d.parts, 2u, copy, HUGE_SIZE, &macho, slide,
                                      CLIENT_LOAD, NULL, NULL, &census, &applied,
                                      error, sizeof(error)) != 0);
        assert(!memcmp(copy, bad, HUGE_SIZE) && !applied && !census.imports);
        /* a chain that runs off its page is refused by the walk, copy unchanged */
        memcpy(bad, client, HUGE_SIZE);
        w64(bad + HUGE_DATA + 8u * 2047u, r64(bad + HUGE_DATA + 8u * 2047u) | (UINT64_C(2) << 51u));
        memcpy(copy, bad, HUGE_SIZE);
        assert(ios27_cache_bind_image(info, d.parts, 2u, copy, HUGE_SIZE, &macho, slide,
                                      CLIENT_LOAD, NULL, NULL, &census, &applied,
                                      error, sizeof(error)) != 0 && !memcmp(copy, bad, HUGE_SIZE));
        free(bad);
    }
    /* loaded next to the live cache */
    if (sysconf(_SC_PAGESIZE) <= 16384 && range_free(REGION + slide, 0x44000u)) {
        assert(ios27_cache_map(info, d.parts, d.fds, 2u, slide, NULL, NULL, &mapped,
                               error, sizeof(error)) == 0);
        if (ios27_cache_client_load(info, d.parts, 2u, &mapped, client, HUGE_SIZE, NULL, NULL,
                                    &loaded, &bindings, error, sizeof(error))) {
            fprintf(stderr, "huge client load: %s\n", error);
            abort();
        }
        assert(loaded.uncapped && loaded.fixups == HUGE_FIXUPS && loaded.census.resolved == 2500u);
        assert(!bindings.plan && loaded.exec_withheld == 1u);
        {
            const uint8_t *data = (const uint8_t *)loaded.base + HUGE_DATA;
            uint64_t base = (uint64_t)(uintptr_t)loaded.base;
            assert(r64(data) == IMAGE_ADDR[0] + 0x100u + slide);
            assert(!memcmp((const void *)(uintptr_t)r64(data), f.main + 0x1100u, 16u));
            assert(r64(data + 8u * (HUGE_FIXUPS - 1u)) ==
                   base + HUGE_DATA + 8u * (HUGE_FIXUPS - 1u - HUGE_IMPORTS));
        }
        ios27_cache_client_unload(&loaded);
        ios27_cache_unmap(&mapped);
        puts("huge cache client: 3000 ADDEND64 imports, 4096 fixups over 2 pages loaded beside the "
             "live cache (uncapped path), exec withheld");
    } else {
        puts("huge cache client live load skipped: region occupied or host pages over 16 KiB");
    }
    printf("huge cache bind: %zu fixups applied in-buffer, all 4096 slot values exact, "
           "refusals leave the copy unchanged\n", applied ? applied : (size_t)HUGE_FIXUPS);
    unstage(&d);
    release(&f);
    free(client);
    free(copy);
}

/* ---- phase 27n: explicit replacements for host placeholders ------------- */

/* libfixture is rewritten as a zero-filled libsystem_platform whose __text
 * covers _sub_same (0x180). Its export trie gains _memcpy and _strlen inside
 * the same placeholder range; the replacements are the project's own
 * original implementations in this process. */
static void override_tests(void) {
    ios27_cache_info *info = &info_storage;
    static const char platform[] = "/usr/lib/system/libsystem_platform.dylib";
    static const struct { const char *name; uint8_t ordinal; unsigned weak; int64_t addend; } cycle[] = {
        {"_memcpy", 4u, 0u, 0}, {"_strlen", 4u, 0u, 0},
        {"_sub_same", 4u, 0u, 0}, {"_fixture_value", 4u, 0u, 0},
    };
    fixture f = build(2u, 7u, 1u);
    ios27_cache_part_input parts[2] = {{f.main, MAIN_SIZE}, {f.sub, SUB_SIZE}};
    uint8_t *client, *copy = malloc(HUGE_SIZE);
    ios27_macho_info macho;
    ios27_cache_census census;
    char error[192];
    size_t applied = 0u, hits[3] = {0u, 0u, 0u};
    const uint64_t memcpy_at = (uint64_t)(uintptr_t)&ios27_platform_memcpy;
    const uint64_t strlen_at = (uint64_t)(uintptr_t)&ios27_platform_strlen;
    ios27_cache_override entries[3] = {
        {platform, "_memcpy", memcpy_at},
        {platform, "_strlen", strlen_at},
        {platform, "_never_imported", memcpy_at},
    };
    ios27_cache_override_region region[2] = {
        {memcpy_at, 1u}, {strlen_at, 1u},
    };
    ios27_cache_overrides overrides = {entries, 3u, region, 2u, hits};
    (void)cycle;
    assert(copy);
    {   /* libfixture's trie: the 27e entries plus two placeholder-range exports */
        trie_entry lib[] = {
            t_regular("_fixture_value", 0u, 0x100u),
            t_regular("_fixture_tls", 1u, TLV_ADDR - IMAGE_ADDR[0]),
            t_regular("_fixture_abs", 2u, 0x1234u),
            t_resolver("_fixture_resolved", 0x120u, 0x140u),
            t_regular("_fixture_wild", 0u, 0x100000u),
            t_regular("_sub_same", 0u, 0x180u),
            t_regular("_memcpy", 0u, 0x1a0u),
            t_regular("_strlen", 0u, 0x1c0u),
        };
        add_exports(&f);
        (void)write_trie(f.main + TRIE_LIB, TRIE_ROOM, lib, sizeof(lib) / sizeof(lib[0]));
        {   /* refresh the LC_DYLD_EXPORTS_TRIE size */
            uint8_t *c = f.main + 0x1000u + 32u;
            while (r32(c) != 0x80000033u) c += r32(c + 4u);
            w32(c + 12u, TRIE_ROOM);
        }
        make_host_library(&f, platform);
    }
    assert(ios27_cache_parse(parts, 2u, info, error, sizeof(error)) == 0);
    /* A huge client whose imports cycle: _memcpy and _strlen (overridable),
     * _sub_same (placeholder, no override), _fixture_value (outside the range). */
    client = build_huge_client();
    {
        uint8_t *fx = client + HUGE_LINKEDIT;
        uint32_t symbols = r32(fx + 12u), at = 0u, names[4];
        static const char *const n[4] = {"_memcpy", "_strlen", "_sub_same", "_fixture_value"};
        for (unsigned k = 0u; k < 4u; ++k) {
            size_t len = strlen(n[k]) + 1u;
            names[k] = at;
            memcpy(fx + symbols + at, n[k], len);
            at += (uint32_t)len;
        }
        for (uint32_t i = 0u; i < HUGE_IMPORTS; ++i) {
            uint8_t *e = fx + 128u + i * 16u;
            unsigned k = i % 4u;
            w32(e, 4u);             /* ordinal 4: libfixture (now libsystem_platform) */
            w32(e + 4u, names[k]);
            w64(e + 8u, 0u);
        }
        w32(client + 32u + r32(client + 20u) - 16u + 12u, symbols + at);
    }
    assert(ios27_macho_parse(client, HUGE_SIZE, &macho, error, sizeof(error)) == 0);
    /* without overrides: 1500 placeholders (memcpy, strlen, sub_same thirds) refuse */
    assert(ios27_cache_import_census(info, parts, 2u, client, HUGE_SIZE, 0u, NULL, NULL, &census,
                                     error, sizeof(error)) == 0);
    assert(census.host_placeholder == 2250u && census.resolved == 750u && !census.overridden);
    /* with overrides: memcpy and strlen bind to the replacements, sub_same still refuses */
    assert(ios27_cache_import_census_with(info, parts, 2u, client, HUGE_SIZE, 0u, &overrides,
                                          NULL, NULL, &census, error, sizeof(error)) == 0);
    assert(census.overridden == 1500u && census.host_placeholder == 750u && census.resolved == 750u);
    assert(hits[0] == 750u && hits[1] == 750u && hits[2] == 0u);
    memcpy(copy, client, HUGE_SIZE);
    assert(ios27_cache_bind_image_with(info, parts, 2u, copy, HUGE_SIZE, &macho, 0u, CLIENT_LOAD,
                                       &overrides, NULL, NULL, &census, &applied,
                                       error, sizeof(error)) != 0);
    assert(strstr(error, "zero-filled simulator host code") && !memcmp(copy, client, HUGE_SIZE));
    /* override _sub_same too (with memmove): every import binds */
    {
        const uint64_t memmove_at = (uint64_t)(uintptr_t)&ios27_platform_memmove;
        ios27_cache_override all[3] = {
            {platform, "_memcpy", memcpy_at}, {platform, "_strlen", strlen_at},
            {platform, "_sub_same", memmove_at},
        };
        ios27_cache_override_region regions[3] = {{memcpy_at, 1u}, {strlen_at, 1u}, {memmove_at, 1u}};
        ios27_cache_overrides full = {all, 3u, regions, 3u, hits};
        assert(ios27_cache_bind_image_with(info, parts, 2u, copy, HUGE_SIZE, &macho, 0u, CLIENT_LOAD,
                                           &full, NULL, NULL, &census, &applied,
                                           error, sizeof(error)) == 0);
        assert(applied == HUGE_FIXUPS && census.overridden == 2250u && census.resolved == 750u);
        for (uint32_t k = 0u; k < HUGE_IMPORTS; ++k) {
            const uint64_t want[4] = {memcpy_at, strlen_at, memmove_at, IMAGE_ADDR[0] + 0x100u};
            assert(r64(copy + HUGE_DATA + 8u * k) == want[k % 4u]);
        }
        /* a bound slot really is the replacement: call strlen and memcpy through them */
        {
            size_t (*bound_strlen)(const char *);
            void *(*bound_memcpy)(void *, const void *, size_t);
            char buffer[8] = {0};
            uint64_t a = r64(copy + HUGE_DATA + 8u), b = r64(copy + HUGE_DATA);
            memcpy(&bound_strlen, &a, sizeof(bound_strlen));
            memcpy(&bound_memcpy, &b, sizeof(bound_memcpy));
            assert(bound_strlen("ios27") == 5u);
            assert(bound_memcpy(buffer, "27n", 4u) == buffer && !strcmp(buffer, "27n"));
        }
    }
    {   /* validation refusals */
        ios27_cache_override bad[2] = {{platform, "_memcpy", memcpy_at}, {platform, "_memcpy", strlen_at}};
        ios27_cache_overrides dup = {bad, 2u, region, 2u, NULL};
        ios27_cache_override other = {"/usr/lib/system/libsystem_c.dylib", "_memcpy", memcpy_at};
        ios27_cache_overrides not_host = {&other, 1u, region, 2u, NULL};
        ios27_cache_override stray = {platform, "_memcpy", memcpy_at + 0x100000u};
        ios27_cache_overrides outside = {&stray, 1u, region, 2u, NULL};
        assert(ios27_cache_overrides_validate(&dup, error, sizeof(error)) && strstr(error, "duplicate"));
        assert(ios27_cache_overrides_validate(&not_host, error, sizeof(error)) &&
               strstr(error, "not a simulator host library"));
        assert(ios27_cache_overrides_validate(&outside, error, sizeof(error)) &&
               strstr(error, "outside every declared region"));
        memcpy(copy, client, HUGE_SIZE);
        assert(ios27_cache_bind_image_with(info, parts, 2u, copy, HUGE_SIZE, &macho, 0u, CLIENT_LOAD,
                                           &outside, NULL, NULL, &census, &applied,
                                           error, sizeof(error)) != 0 &&
               !memcmp(copy, client, HUGE_SIZE));
    }
    {   /* an override never retargets a non-placeholder import of the same name */
        ios27_cache_override wrong = {platform, "_fixture_value", memcpy_at};
        ios27_cache_overrides o = {&wrong, 1u, region, 2u, hits};
        assert(ios27_cache_import_census_with(info, parts, 2u, client, HUGE_SIZE, 0u, &o, NULL, NULL,
                                              &census, error, sizeof(error)) == 0);
        assert(!census.overridden && census.resolved == 750u && hits[0] == 0u);
    }
    free(client);
    free(copy);
    release(&f);
    puts("dyld cache overrides: 2250 host-placeholder imports bound to original replacements "
         "(memcpy/strlen/memmove, called through the bound slots); unmatched placeholders still refuse");
}

#endif

static int emit(const char *dir) {
    fixture f = build(2u, 7u, 1u);
    char path[4096];
    FILE *out;
    add_patch_table(&f);
    add_exports(&f);
    snprintf(path, sizeof(path), "%s/dyld_shared_cache_arm64", dir);
    out = fopen(path, "wb");
    if (!out || fwrite(f.main, 1u, MAIN_SIZE, out) != MAIN_SIZE || fclose(out)) return 1;
    snprintf(path, sizeof(path), "%s/dyld_shared_cache_arm64.01", dir);
    out = fopen(path, "wb");
    if (!out || fwrite(f.sub, 1u, SUB_SIZE, out) != SUB_SIZE || fclose(out)) return 1;
    release(&f);
    {
        uint8_t *client = build_client(CLIENT_IMPORTS, CLIENT_IMPORT_COUNT);
        snprintf(path, sizeof(path), "%s/client.dylib", dir);
        out = fopen(path, "wb");
        if (!out || fwrite(client, 1u, CLIENT_SIZE, out) != CLIENT_SIZE || fclose(out)) return 1;
        free(client);
        client = build_huge_client();
        snprintf(path, sizeof(path), "%s/huge.dylib", dir);
        out = fopen(path, "wb");
        if (!out || fwrite(client, 1u, HUGE_SIZE, out) != HUGE_SIZE || fclose(out)) return 1;
        free(client);
        client = build_big_client(3u);
        snprintf(path, sizeof(path), "%s/big.dylib", dir);
        out = fopen(path, "wb");
        if (!out || fwrite(client, 1u, BIG_SIZE, out) != BIG_SIZE || fclose(out)) return 1;
        free(client);
        client = build_special_client();
        snprintf(path, sizeof(path), "%s/special.dylib", dir);
        out = fopen(path, "wb");
        if (!out || fwrite(client, 1u, CLIENT_SIZE, out) != CLIENT_SIZE || fclose(out)) return 1;
        free(client);
    }
    return 0;
}

/* Host-placeholder variant: image 0 is a zero-filled libsystem_kernel and
 * the client imports _sub_same (placeholder code) through libsub. With
 * platform != 0 image 0 is libsystem_platform instead (phase 27n probe). */
static int emit_host_as(const char *dir, const char *id);
static int emit_host(const char *dir) {
    return emit_host_as(dir, "/usr/lib/system/libsystem_kernel.dylib");
}
static int emit_host_as(const char *dir, const char *id) {
    fixture f = build(2u, 7u, 1u);
    client_import imports[CLIENT_IMPORT_COUNT];
    uint8_t *client;
    char path[4096];
    FILE *out;
    add_exports(&f);
    make_host_library(&f, id);
    memcpy(imports, CLIENT_IMPORTS, sizeof(imports));
    imports[3] = (client_import){"_sub_same", 2u, 0u};
    client = build_client(imports, CLIENT_IMPORT_COUNT);
    snprintf(path, sizeof(path), "%s/dyld_shared_cache_arm64", dir);
    out = fopen(path, "wb");
    if (!out || fwrite(f.main, 1u, MAIN_SIZE, out) != MAIN_SIZE || fclose(out)) return 1;
    snprintf(path, sizeof(path), "%s/dyld_shared_cache_arm64.01", dir);
    out = fopen(path, "wb");
    if (!out || fwrite(f.sub, 1u, SUB_SIZE, out) != SUB_SIZE || fclose(out)) return 1;
    snprintf(path, sizeof(path), "%s/client.dylib", dir);
    out = fopen(path, "wb");
    if (!out || fwrite(client, 1u, CLIENT_SIZE, out) != CLIENT_SIZE || fclose(out)) return 1;
    free(client);
    release(&f);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--emit")) return emit(argv[2]);
    if (argc == 3 && !strcmp(argv[1], "--emit-host")) return emit_host(argv[2]);
    if (argc == 3 && !strcmp(argv[1], "--emit-platform-host"))
        return emit_host_as(argv[2], "/usr/lib/system/libsystem_platform.dylib");
    if (argc != 1) {
        fprintf(stderr, "usage: %s [--emit DIR | --emit-host DIR]\n", argv[0]);
        return 2;
    }
    structure_tests();
    image_inspection_tests();
    patch_table_tests();
    patch_image_tests();
    export_tests();
    bind_tests();
    signed_bind_tests();
    special_ordinal_tests();
    tlv_tests();
    census_tests();
    placeholder_tests();
    slide_tests();
    hardware_slide_tests();
    slide_failure_tests();
    parse_failure_tests();
    mutation_sweep();
#if defined(__linux__)
    native_map_tests();
    live_bind_tests();
    client_load_tests();
    huge_client_tests();
    override_tests();
#endif
    printf("dyld shared cache tests passed\n");
    return 0;
}

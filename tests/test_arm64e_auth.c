/* Phase 27a: arm64e authenticated pointer relocations from genuine Clang
 * MH_OBJECTs, transactional signing, and (on AArch64 Linux with FEAT_PAuth)
 * native execution that authenticates every signed pointer.
 *
 * usage: test_arm64e_auth <arm64e-consumer.o> <arm64e-provider.o>
 *                         <arm64-consumer.o> <arm64-provider.o> [--native]
 */
#include "ios27/arm64e_auth.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__aarch64__) && defined(__linux__)
#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define EXPECTED_ENTRY 0x2740
#define AUTH_SLOTS 8u

typedef struct {
    uint8_t *bytes;
    size_t size;
} blob;

static blob read_file(const char *path) {
    blob b = {NULL, 0u};
    FILE *f = fopen(path, "rb");
    long n;
    assert(f);
    assert(fseek(f, 0, SEEK_END) == 0);
    n = ftell(f);
    assert(n > 0 && n < 4 * 1024 * 1024);
    assert(fseek(f, 0, SEEK_SET) == 0);
    b.size = (size_t)n;
    b.bytes = malloc(b.size);
    assert(b.bytes);
    assert(fread(b.bytes, 1u, b.size, f) == b.size);
    fclose(f);
    return b;
}

static blob clone(blob b) {
    blob c = {malloc(b.size), b.size};
    assert(c.bytes);
    memcpy(c.bytes, b.bytes, b.size);
    return c;
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}
static uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4u) << 32u);
}
static void wr32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0u; i < 4u; ++i) p[i] = (uint8_t)(v >> (8u * i));
}
static void wr64(uint8_t *p, uint64_t v) {
    wr32(p, (uint32_t)v);
    wr32(p + 4u, (uint32_t)(v >> 32u));
}

/* Locate a section header in a thin 64-bit MH_OBJECT (test helper only). */
static uint8_t *find_section(blob b, const char *seg, const char *sect) {
    size_t cursor = 32u;
    uint32_t ncmds = rd32(b.bytes + 16u);
    for (uint32_t i = 0u; i < ncmds; ++i) {
        uint32_t cmd = rd32(b.bytes + cursor), size = rd32(b.bytes + cursor + 4u);
        if (cmd == 0x19u) {
            uint32_t nsect = rd32(b.bytes + cursor + 64u);
            for (uint32_t k = 0u; k < nsect; ++k) {
                uint8_t *s = b.bytes + cursor + 72u + (size_t)k * 80u;
                if (!strncmp((const char *)s, sect, 16u) &&
                    !strncmp((const char *)s + 16u, seg, 16u))
                    return s;
            }
        }
        cursor += size;
    }
    return NULL;
}

static int cmp_offset(const void *a, const void *b) {
    const ios27_arm64e_sign_request *x = a, *y = b;
    return (x->offset > y->offset) - (x->offset < y->offset);
}

static ios27_arm64e_auth_plan *new_plan(void) {
    ios27_arm64e_auth_plan *p = calloc(1u, sizeof(*p));
    assert(p);
    return p;
}

static void sort_plan(ios27_arm64e_auth_plan *p) {
    qsort(p->requests, p->count, sizeof(p->requests[0]), cmp_offset);
}

static int link_pair(blob consumer, blob provider, uint8_t *out, size_t cap,
                     uintptr_t base, size_t page,
                     ios27_darwin_link_layout *layout,
                     ios27_arm64e_auth_plan *plan, char *error, size_t ecap) {
    ios27_darwin_link_input in[2] = {
        {consumer.bytes, consumer.size}, {provider.bytes, provider.size}};
    return ios27_arm64e_link_objects(in, 2u, "_fixture_arm64e_entry", out,
                                     cap, base, page, layout, plan,
                                     error, ecap);
}

/* Expected encodings, by slot order in the consumer's __data then __const. */
static const ios27_arm64e_auth_fields expected[AUTH_SLOTS] = {
    {IOS27_ARM64E_KEY_IA, 0u, 0x0000u, 0},  /* plain_table[0]  add  */
    {IOS27_ARM64E_KEY_IA, 0u, 0x0000u, 0},  /* plain_table[1]  mul  */
    {IOS27_ARM64E_KEY_IB, 0u, 0x5a5au, 0},  /* custom_ib       mul  */
    {IOS27_ARM64E_KEY_IA, 1u, 0x0042u, 0},  /* custom_ia_addr  add  */
    {IOS27_ARM64E_KEY_DA, 0u, 0x1234u, 0},  /* custom_da       seed */
    {IOS27_ARM64E_KEY_DB, 1u, 0x0077u, 0},  /* custom_db_addr  seed */
    {IOS27_ARM64E_KEY_DA, 0u, 0x0badu, 8},  /* custom_da_addend values+8 */
    {IOS27_ARM64E_KEY_IA, 0u, 0x0000u, 0},  /* const_table[0]  sub  */
};

static void check_plan(const ios27_arm64e_auth_plan *plan,
                       const ios27_darwin_link_layout *layout,
                       const uint8_t *image, uintptr_t base) {
    const ios27_arm64e_sign_request *r = plan->requests;
    uint64_t rx_end = (uint64_t)base + layout->rx_bytes;
    uint64_t ro_end = rx_end + layout->ro_bytes;
    assert(plan->count == AUTH_SLOTS);
    for (size_t i = 0u; i < AUTH_SLOTS; ++i) {
        assert(r[i].auth.key == expected[i].key);
        assert(r[i].auth.address_diversity == expected[i].address_diversity);
        assert(r[i].auth.discriminator == expected[i].discriminator);
        assert(r[i].auth.addend == expected[i].addend);
        /* every slot sits in the RW region and holds its unsigned target */
        assert(r[i].offset >= layout->rx_bytes + layout->ro_bytes);
        assert((r[i].offset & 7u) == 0u);
        assert(rd64(image + r[i].offset) == r[i].target);
        if (r[i].auth.key <= IOS27_ARM64E_KEY_IB) {
            assert(r[i].target >= (uint64_t)base && r[i].target < rx_end);
            assert((r[i].target & 3u) == 0u);
        } else {
            assert(r[i].target >= rx_end && r[i].target < ro_end);
        }
    }
    /* the seven __data slots are contiguous; __const follows */
    for (size_t i = 1u; i < 7u; ++i)
        assert(r[i].offset == r[0].offset + 8u * i);
    assert(r[7].offset > r[6].offset);
    /* cross-object identities: add/mul/sub are 8 bytes apart in provider
     * __text; provider_values follows the 4-byte seed in __TEXT,__const. */
    assert(r[3].target == r[0].target);
    assert(r[2].target == r[1].target && r[1].target == r[0].target + 8u);
    assert(r[7].target == r[0].target + 16u);
    assert(r[5].target == r[4].target);
    assert(r[6].target == r[4].target + 4u + 8u);
}

static void decode_tests(void) {
    ios27_arm64e_auth_fields f;
    assert(ios27_arm64e_decode_object_slot(UINT64_C(0x8000000000000000), &f) == 0);
    assert(f.key == 0u && !f.address_diversity && !f.discriminator && !f.addend);
    assert(ios27_arm64e_decode_object_slot(UINT64_C(0x80025a5a00000000), &f) == 0);
    assert(f.key == IOS27_ARM64E_KEY_IB && f.discriminator == 0x5a5au);
    assert(ios27_arm64e_decode_object_slot(UINT64_C(0x80070077fffffffc), &f) == 0);
    assert(f.key == IOS27_ARM64E_KEY_DB && f.address_diversity == 1u &&
           f.discriminator == 0x77u && f.addend == -4);
    assert(ios27_arm64e_decode_object_slot(UINT64_C(0x0000000000000000), &f) == -1);
    assert(ios27_arm64e_decode_object_slot(UINT64_C(0x7fff123400000000), &f) == -1);
    for (unsigned bit = 51u; bit <= 62u; ++bit)
        assert(ios27_arm64e_decode_object_slot(
                   (UINT64_C(1) << 63u) | (UINT64_C(1) << bit), &f) == -1);
    assert(ios27_arm64e_decode_object_slot(UINT64_C(0x8000000000000000), NULL) == -1);
    assert(ios27_arm64e_blend(UINT64_C(0xffff123456789abc), 0x77u) ==
           UINT64_C(0x0077123456789abc));
    f.address_diversity = 0u;
    f.discriminator = 0x1234u;
    assert(ios27_arm64e_modifier(&f, UINT64_C(0x1000)) == 0x1234u);
    f.address_diversity = 1u;
    assert(ios27_arm64e_modifier(&f, UINT64_C(0x1000)) ==
           UINT64_C(0x1234000000001000));
}

static int expect_link_failure(blob consumer, blob provider, const char *why) {
    const size_t cap = 4u * 16384u;
    uint8_t *out = malloc(cap);
    ios27_arm64e_auth_plan *plan = new_plan();
    ios27_darwin_link_layout layout;
    char error[256] = "";
    int rc;
    assert(out);
    memset(out, 0xa5, cap);
    plan->count = 99u;
    rc = link_pair(consumer, provider, out, cap, UINT32_C(0x100000), 16384u,
                   &layout, plan, error, sizeof(error));
    assert(rc != 0);
    assert(plan->count == 0u);
    assert(layout.image_bytes == 0u);
    for (size_t i = 0u; i < cap; ++i) assert(out[i] == 0xa5u);
    assert(error[0]);
    printf("  refused (%s): %s\n", why, error);
    free(plan);
    free(out);
    return 0;
}

static void link_tests(blob ec, blob ep, blob ac, blob ap) {
    const size_t cap = 4u * 16384u;
    uint8_t *out = malloc(cap);
    ios27_arm64e_auth_plan *plan = new_plan();
    ios27_darwin_link_layout layout;
    char error[256];
    assert(out);
    for (unsigned pass = 0u; pass < 2u; ++pass) {
        size_t page = pass ? 4096u : 16384u;
        uintptr_t base = pass ? UINT32_C(0x7f000) : UINT32_C(0x100000);
        memset(out, 0, cap);
        if (link_pair(ec, ep, out, cap, base, page, &layout, plan,
                      error, sizeof(error)) != 0) {
            fprintf(stderr, "arm64e link failed: %s\n", error);
            abort();
        }
        assert(layout.rx_bytes == page && layout.ro_bytes == page);
        sort_plan(plan);
        check_plan(plan, &layout, out, base);
        printf("arm64e link (page %zu): %zu authenticated slots planned\n",
               page, plan->count);
    }
    {   /* The phase 19d arm64 linker still refuses every arm64e object. */
        ios27_darwin_link_input in[2] = {{ec.bytes, ec.size}, {ep.bytes, ep.size}};
        assert(ios27_darwin_link_objects(in, 2u, "_fixture_arm64e_entry", out,
                                         cap, UINT32_C(0x100000), 16384u,
                                         &layout, error, sizeof(error)) != 0);
        assert(layout.image_bytes == 0u);
    }
    /* Plain arm64 objects, and arm64/arm64e mixtures, are not arm64e. */
    expect_link_failure(ac, ap, "arm64 objects");
    expect_link_failure(ec, ap, "mixed arm64e consumer + arm64 provider");
    {   /* NULL plan is rejected before anything else. */
        ios27_darwin_link_input in[2] = {{ec.bytes, ec.size}, {ep.bytes, ep.size}};
        assert(ios27_arm64e_link_objects(in, 2u, "_fixture_arm64e_entry", out,
                                         cap, UINT32_C(0x100000), 16384u,
                                         &layout, NULL, error, sizeof(error)) != 0);
    }
    free(plan);
    free(out);
}

static void mutation_tests(blob ec, blob ep) {
    uint8_t *data = find_section(ec, "__DATA", "__data");
    uint32_t fileoff, reloff;
    assert(data);
    fileoff = rd32(data + 48u);
    reloff = rd32(data + 56u);
    assert(rd32(data + 60u) == 7u);
    {   blob m = clone(ec);   /* bit 63 cleared: no longer an auth slot */
        wr64(m.bytes + fileoff, rd64(m.bytes + fileoff) & ~(UINT64_C(1) << 63u));
        expect_link_failure(m, ep, "auth marker cleared"); free(m.bytes); }
    {   blob m = clone(ec);   /* reserved bit 55 set */
        wr64(m.bytes + fileoff, rd64(m.bytes + fileoff) | (UINT64_C(1) << 55u));
        expect_link_failure(m, ep, "reserved bit set"); free(m.bytes); }
    {   blob m = clone(ec);   /* r_length 3 -> 2 */
        uint8_t *r = m.bytes + reloff + 4u;
        wr32(r, (rd32(r) & ~(UINT32_C(3) << 25u)) | (UINT32_C(2) << 25u));
        expect_link_failure(m, ep, "4-byte auth relocation"); free(m.bytes); }
    {   blob m = clone(ec);   /* r_pcrel */
        uint8_t *r = m.bytes + reloff + 4u;
        wr32(r, rd32(r) | (UINT32_C(1) << 24u));
        expect_link_failure(m, ep, "pc-relative auth relocation"); free(m.bytes); }
    {   blob m = clone(ec);   /* misaligned slot address */
        uint8_t *r = m.bytes + reloff;
        wr32(r, rd32(r) + 4u);
        expect_link_failure(m, ep, "misaligned auth slot"); free(m.bytes); }
    {   blob m = clone(ec);   /* ptrauth ABI version 1 */
        wr32(m.bytes + 8u, UINT32_C(0x81000002));
        expect_link_failure(m, ep, "ptrauth ABI version 1"); free(m.bytes); }
    {   blob m = clone(ec);   /* arm64e without the ptrauth ABI flag */
        wr32(m.bytes + 8u, UINT32_C(2));
        expect_link_failure(m, ep, "arm64e without ptrauth ABI flag"); free(m.bytes); }
}

static uint64_t fake_signer(uint64_t v, uint64_t mod, unsigned key, void *ctx) {
    ++*(unsigned *)ctx;
    return v ^ (mod * UINT64_C(0x9e3779b97f4a7c15)) ^ ((uint64_t)(key + 1u) << 56u);
}

static void signer_tests(blob ec, blob ep) {
    const size_t cap = 4u * 16384u;
    const uintptr_t base = UINT32_C(0x100000);
    uint8_t *image = malloc(cap), *snapshot = malloc(cap);
    ios27_arm64e_auth_plan *plan = new_plan(), *bad = new_plan();
    ios27_darwin_link_layout layout;
    char error[256];
    unsigned calls = 0u;
    assert(image && snapshot);
    assert(link_pair(ec, ep, image, cap, base, 16384u, &layout, plan,
                     error, sizeof(error)) == 0);
    sort_plan(plan);
    memcpy(snapshot, image, layout.image_bytes);

    /* Each failure below must leave the image byte-for-byte unchanged. */
#define EXPECT_SIGN_FAIL(mutate)                                              \
    do {                                                                      \
        memcpy(bad, plan, sizeof(*plan));                                     \
        mutate;                                                               \
        assert(ios27_arm64e_sign_image_with(image, layout.image_bytes, base,  \
                                            bad, fake_signer, &calls, error,  \
                                            sizeof(error)) != 0);             \
        assert(!memcmp(image, snapshot, layout.image_bytes));                 \
    } while (0)
    EXPECT_SIGN_FAIL(bad->requests[7].offset = bad->requests[6].offset);
    EXPECT_SIGN_FAIL(bad->requests[3].offset += 4u);
    EXPECT_SIGN_FAIL(bad->requests[3].offset = layout.image_bytes - 4u);
    EXPECT_SIGN_FAIL(bad->requests[3].offset = (size_t)-8);
    EXPECT_SIGN_FAIL(bad->requests[5].target += 8u);
    EXPECT_SIGN_FAIL(bad->requests[5].auth.key = 4u);
    EXPECT_SIGN_FAIL(bad->requests[5].auth.address_diversity = 2u);
    EXPECT_SIGN_FAIL(bad->count = IOS27_ARM64E_MAX_AUTH + 1u);
    EXPECT_SIGN_FAIL(wr64(image + plan->requests[7].offset,
                          plan->requests[7].target + 4u);
                     memcpy(snapshot, image, layout.image_bytes));
    /* restore the deliberately corrupted slot */
    wr64(image + plan->requests[7].offset, plan->requests[7].target);
    memcpy(snapshot, image, layout.image_bytes);
    assert(ios27_arm64e_sign_image_with(image, layout.image_bytes, base, plan,
                                        NULL, NULL, error, sizeof(error)) != 0);
    assert(!memcmp(image, snapshot, layout.image_bytes));
#undef EXPECT_SIGN_FAIL

    calls = 0u;
    assert(ios27_arm64e_sign_image_with(image, layout.image_bytes, base, plan,
                                        fake_signer, &calls, error,
                                        sizeof(error)) == 0);
    assert(calls == AUTH_SLOTS);
    for (size_t i = 0u; i < plan->count; ++i) {
        const ios27_arm64e_sign_request *r = &plan->requests[i];
        uint64_t slot = (uint64_t)base + r->offset;
        uint64_t mod = r->auth.address_diversity
            ? ((slot & UINT64_C(0x0000ffffffffffff)) |
               ((uint64_t)r->auth.discriminator << 48u))
            : r->auth.discriminator;
        unsigned scratch = 0u;
        assert(rd64(image + r->offset) ==
               fake_signer(r->target, mod, r->auth.key, &scratch));
    }
    /* Bytes outside the eight slots are untouched by signing. */
    for (size_t i = 0u, k = 0u; i < layout.image_bytes; ++i) {
        if (k < plan->count && i == plan->requests[k].offset) {
            i += 7u; ++k; continue;
        }
        assert(image[i] == snapshot[i]);
    }
    /* Re-signing an already signed image is refused and changes nothing. */
    memcpy(snapshot, image, layout.image_bytes);
    assert(ios27_arm64e_sign_image_with(image, layout.image_bytes, base, plan,
                                        fake_signer, &calls, error,
                                        sizeof(error)) != 0);
    assert(!memcmp(image, snapshot, layout.image_bytes));
#if !(defined(__aarch64__) && defined(__linux__))
    assert(ios27_arm64e_pac_available() == 0);
    assert(ios27_arm64e_sign_image(image, layout.image_bytes, base, plan,
                                   error, sizeof(error)) != 0);
#endif
    printf("arm64e transactional signing: %zu slots, failures roll back\n",
           plan->count);
    free(bad);
    free(plan);
    free(snapshot);
    free(image);
}

#if defined(__aarch64__) && defined(__linux__)
typedef void (*plan_mutator)(ios27_arm64e_auth_plan *plan);

typedef struct {
    uint8_t *map;
    size_t map_bytes;
    ios27_darwin_link_layout layout;
} native_image;

static native_image prepare(blob ec, blob ep, plan_mutator mutate,
                            ios27_arm64e_auth_plan *plan_out) {
    native_image n;
    long page = sysconf(_SC_PAGESIZE);
    ios27_arm64e_auth_plan *plan = new_plan();
    char error[256];
    assert(page == 4096L || page == 16384L);
    n.map_bytes = 4u * (size_t)page;
    n.map = mmap(NULL, n.map_bytes, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(n.map != MAP_FAILED);
    if (link_pair(ec, ep, n.map, n.map_bytes, (uintptr_t)n.map, (size_t)page,
                  &n.layout, plan, error, sizeof(error)) != 0) {
        fprintf(stderr, "native arm64e link failed: %s\n", error);
        abort();
    }
    sort_plan(plan);
    if (mutate) mutate(plan);
    if (ios27_arm64e_sign_image(n.map, n.layout.image_bytes, (uintptr_t)n.map,
                                plan, error, sizeof(error)) != 0) {
        fprintf(stderr, "native arm64e signing failed: %s\n", error);
        abort();
    }
    __builtin___clear_cache((char *)n.map, (char *)n.map + n.layout.rx_bytes);
    assert(mprotect(n.map, n.layout.rx_bytes, PROT_READ | PROT_EXEC) == 0);
    assert(mprotect(n.map + n.layout.rx_bytes, n.layout.ro_bytes,
                    PROT_READ) == 0);
    if (plan_out) memcpy(plan_out, plan, sizeof(*plan));
    free(plan);
    return n;
}

static int call_entry(const native_image *n) {
    int (*entry)(void) = (int (*)(void))(uintptr_t)(n->map + n->layout.entry_offset);
    return entry();
}

/* Run the entry in a child. Returns exit code (>= 0) or -signal. */
static int run_child(const native_image *n) {
    int status;
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        struct rlimit none = {0, 0};
        (void)setrlimit(RLIMIT_CORE, &none);
        alarm(10u);
        _exit(call_entry(n) == EXPECTED_ENTRY ? 0 : 1);
    }
    assert(waitpid(pid, &status, 0) == pid);
    if (WIFSIGNALED(status)) return -WTERMSIG(status);
    assert(WIFEXITED(status));
    return WEXITSTATUS(status);
}

static void release(native_image *n) {
    assert(munmap(n->map, n->map_bytes) == 0);
}

static int auth_fault(int outcome) {
    return outcome == -SIGILL || outcome == -SIGSEGV ||
           outcome == -SIGBUS || outcome == -SIGTRAP;
}

/* Negative cases. Each mutator is chosen so that the forged signature is
 * provably different from the correct one in this process, so the fault is
 * deterministic rather than subject to a PAC collision. */
static void wrong_discriminator(ios27_arm64e_auth_plan *p) {
    ios27_arm64e_sign_request *r = &p->requests[0];
    uint64_t good = ios27_arm64e_hw_sign(r->target, 0u, IOS27_ARM64E_KEY_IA);
    for (uint16_t d = 1u; d; ++d) {
        if (ios27_arm64e_hw_sign(r->target, d, IOS27_ARM64E_KEY_IA) != good) {
            r->auth.discriminator = d;
            return;
        }
    }
    abort();
}
static void left_unsigned(ios27_arm64e_auth_plan *p) {
    assert(ios27_arm64e_hw_sign(p->requests[0].target, 0u,
                                IOS27_ARM64E_KEY_IA) != p->requests[0].target);
    memmove(&p->requests[0], &p->requests[1],
            (p->count - 1u) * sizeof(p->requests[0]));
    --p->count;
}
static void wrong_key(ios27_arm64e_auth_plan *p) {
    ios27_arm64e_sign_request *r = &p->requests[2];
    assert(r->auth.key == IOS27_ARM64E_KEY_IB);
    assert(ios27_arm64e_hw_sign(r->target, 0x5a5au, IOS27_ARM64E_KEY_IA) !=
           ios27_arm64e_hw_sign(r->target, 0x5a5au, IOS27_ARM64E_KEY_IB));
    r->auth.key = IOS27_ARM64E_KEY_IA;
}
static void lost_address_diversity(ios27_arm64e_auth_plan *p) {
    ios27_arm64e_sign_request *r = &p->requests[5];
    assert(r->auth.key == IOS27_ARM64E_KEY_DB && r->auth.address_diversity);
    r->auth.address_diversity = 0u;
}

static int native_tests(blob ec, blob ep) {
    ios27_arm64e_auth_plan *plan = new_plan();
    native_image n;
    size_t changed = 0u;
    int value;
    if (!ios27_arm64e_pac_available()) {
        printf("skip: FEAT_PAuth (HWCAP_PACA) not available in this process\n");
        free(plan);
        return 77;
    }
    n = prepare(ec, ep, NULL, plan);
    for (size_t i = 0u; i < plan->count; ++i)
        changed += rd64(n.map + plan->requests[i].offset) != plan->requests[i].target;
    assert(changed > 0u); /* signatures were actually applied */
    value = call_entry(&n);
    printf("native arm64e entry returned 0x%x after authenticating %zu slots"
           " (%zu carried non-zero PACs)\n", value, plan->count, changed);
    assert(value == EXPECTED_ENTRY);
    assert(run_child(&n) == 0);
    release(&n);
    {   /* A second, differently placed image re-signs address-diverse slots. */
        native_image m = prepare(ec, ep, NULL, NULL);
        assert(call_entry(&m) == EXPECTED_ENTRY);
        release(&m);
    }
    {
        static const struct { plan_mutator fn; const char *name; } cases[] = {
            {wrong_discriminator, "IA pointer signed with wrong discriminator"},
            {left_unsigned, "IA pointer left unsigned"},
            {wrong_key, "IB pointer signed with IA"},
            {lost_address_diversity, "DB pointer signed without address blend"},
        };
        for (size_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            native_image bad = prepare(ec, ep, cases[i].fn, NULL);
            int outcome = run_child(&bad);
            printf("  %s: child %s %d\n", cases[i].name,
                   outcome < 0 ? "killed by signal" : "exited", outcome < 0 ? -outcome : outcome);
            assert(auth_fault(outcome));
            release(&bad);
        }
    }
    free(plan);
    return 0;
}
#endif

int main(int argc, char **argv) {
    blob ec, ep, ac, ap;
    int native = argc == 6 && !strcmp(argv[5], "--native");
    if (argc != 5 && !native) {
        fprintf(stderr, "usage: %s arm64e-consumer.o arm64e-provider.o "
                "arm64-consumer.o arm64-provider.o [--native]\n", argv[0]);
        return 2;
    }
    ec = read_file(argv[1]);
    ep = read_file(argv[2]);
    ac = read_file(argv[3]);
    ap = read_file(argv[4]);
    if (native) {
#if defined(__aarch64__) && defined(__linux__)
        int rc = native_tests(ec, ep);
        free(ec.bytes); free(ep.bytes); free(ac.bytes); free(ap.bytes);
        return rc;
#else
        printf("skip: native arm64e PAC execution requires AArch64 Linux\n");
        free(ec.bytes); free(ep.bytes); free(ac.bytes); free(ap.bytes);
        return 77;
#endif
    }
    decode_tests();
    link_tests(ec, ep, ac, ap);
    mutation_tests(ec, ep);
    signer_tests(ec, ep);
    free(ec.bytes); free(ep.bytes); free(ac.bytes); free(ap.bytes);
    printf("arm64e authenticated relocation tests passed\n");
    return 0;
}

/* Phase 27c: arm64e chained fixups (DYLD_CHAINED_PTR_ARM64E, _USERLAND,
 * _USERLAND24) parsed, applied with process-key signing, and executed.
 *
 * The image is synthetic, built here from Apple's documented
 * mach-o/fixup-chains.h layouts, because no linker available to this project
 * emits arm64e chained fixups (LLVM ld64.lld refuses -fixup_chains for
 * arm64e). Its code is hand-assembled arm64e (braaz, braa, autda, autdb).
 * usage: test_chained_arm64e [--native]
 */
#include "ios27/chained.h"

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

#define IMAGE_SIZE 0x8000u
#define VM_BASE UINT64_C(0x100000000)
#define DATA_VM 0x4000u
#define FIX_OFF 0x400u
#define P2 0x2000u /* third DATA page (4K pages) */

static void le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8u); }
static void le32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0u; i < 4u; ++i) p[i] = (uint8_t)(v >> (8u * i));
}
static void le64(uint8_t *p, uint64_t v) { le32(p, (uint32_t)v); le32(p + 4u, (uint32_t)(v >> 32u)); }
static uint64_t rd64(const uint8_t *p) {
    uint64_t v = 0u;
    for (unsigned i = 0u; i < 8u; ++i) v |= (uint64_t)p[i] << (8u * i);
    return v;
}

static void segment(uint8_t *p, const char *name, uint64_t vmaddr, uint64_t vmsize,
                    uint64_t fileoff, uint64_t filesize, uint32_t prot) {
    le32(p, 0x19u); le32(p + 4u, 72u);
    memcpy(p + 8u, name, strlen(name));
    le64(p + 24u, vmaddr); le64(p + 32u, vmsize);
    le64(p + 40u, fileoff); le64(p + 48u, filesize);
    le32(p + 56u, prot); le32(p + 60u, prot);
}

/* fixup-chains.h encoders (bit positions per dyld_chained_ptr_arm64e_*). */
static uint64_t auth_bind(uint32_t ordinal, uint16_t div, unsigned ad, unsigned key, unsigned next) {
    return ordinal | ((uint64_t)div << 32u) | ((uint64_t)ad << 48u) | ((uint64_t)key << 49u) |
           ((uint64_t)next << 51u) | (UINT64_C(1) << 62u) | (UINT64_C(1) << 63u);
}
static uint64_t auth_rebase(uint32_t target, uint16_t div, unsigned ad, unsigned key, unsigned next) {
    return target | ((uint64_t)div << 32u) | ((uint64_t)ad << 48u) | ((uint64_t)key << 49u) |
           ((uint64_t)next << 51u) | (UINT64_C(1) << 63u);
}
static uint64_t plain_rebase(uint64_t target, uint8_t high8, unsigned next) {
    return (target & ((UINT64_C(1) << 43u) - 1u)) | ((uint64_t)high8 << 43u) | ((uint64_t)next << 51u);
}
static uint64_t plain_bind(uint32_t ordinal, int32_t addend, unsigned next) {
    return ordinal | ((uint64_t)((uint32_t)addend & 0x7ffffu) << 32u) |
           ((uint64_t)next << 51u) | (UINT64_C(1) << 62u);
}

static const uint32_t ENTRY_OFF[6] = {0x200u, 0x240u, 0x280u, 0x2c0u, 0x340u, 0x360u};

static void code(uint8_t *t, uint32_t off, const uint32_t *words, size_t n) {
    for (size_t i = 0u; i < n; ++i) le32(t + off + 4u * i, words[i]);
}

static void build(uint8_t *image, uint16_t format) {
    uint8_t *f = image + FIX_OFF, *d = image + DATA_VM;
    uint64_t tagged_target = format == 1u ? VM_BASE + 0x800u : 0x800u;
    memset(image, 0, IMAGE_SIZE);
    le32(image, 0xfeedfacfu);
    le32(image + 4u, 0x0100000cu);
    le32(image + 8u, 0x80000002u);   /* CPU_SUBTYPE_ARM64E | PTRAUTH_ABI */
    le32(image + 12u, 2u);
    le32(image + 16u, 3u);
    le32(image + 20u, 160u);
    segment(image + 32u, "__TEXT", VM_BASE, 0x4000u, 0u, 0x1000u, 5u);
    segment(image + 104u, "__DATA", VM_BASE + DATA_VM, 0x4000u, DATA_VM, 0x4000u, 3u);
    le32(image + 176u, 0x80000034u);
    le32(image + 180u, 16u);
    le32(image + 184u, FIX_OFF);
    le32(image + 188u, 0x80u);
    /* dyld_chained_fixups_header */
    le32(f + 4u, 0x20u);  /* starts_offset */
    le32(f + 8u, 0x60u);  /* imports_offset */
    le32(f + 12u, 0x70u); /* symbols_offset */
    le32(f + 16u, 2u);    /* imports_count */
    le32(f + 20u, 2u);    /* DYLD_CHAINED_IMPORT_ADDEND */
    /* dyld_chained_starts_in_image + dyld_chained_starts_in_segment */
    le32(f + 0x20u, 2u);
    le32(f + 0x28u, 12u);
    le32(f + 0x2cu, 30u);
    le16(f + 0x30u, 4096u);
    le16(f + 0x32u, format);
    le64(f + 0x34u, DATA_VM);
    le16(f + 0x40u, 4u);
    le16(f + 0x42u, 0x000u);
    le16(f + 0x44u, 0xffffu);
    le16(f + 0x46u, 0x010u);
    le16(f + 0x48u, 0xffffu);
    /* imports: _answer (+0), _value (+16) */
    le32(f + 0x60u, 1u);
    le32(f + 0x68u, (8u << 9u) | 1u);
    le32(f + 0x6cu, 16u);
    memcpy(f + 0x70u, "_answer\0_value", 15u);
    /* chains: page 0 and page 2 of __DATA */
    le64(d + 0x00u, auth_bind(0u, 0u, 0u, IOS27_ARM64E_KEY_IA, 1u));
    le64(d + 0x08u, auth_rebase(0x300u, 0x42u, 1u, IOS27_ARM64E_KEY_IA, 1u));
    le64(d + 0x10u, plain_rebase(tagged_target, 0x5au, 1u));
    le64(d + 0x18u, plain_bind(1u, -4, 1u));
    le64(d + 0x20u, auth_rebase(DATA_VM + 0x100u, 0x1234u, 0u, IOS27_ARM64E_KEY_DA, 0u));
    le64(d + P2 + 0x10u, auth_bind(1u, 0x77u, 1u, IOS27_ARM64E_KEY_DB, 0u));
    le32(d + 0x100u, 0x2727u);
    le32(image + 0x800u, 0x5a5au);
    {   /* hand-assembled arm64e entries; adrp page deltas are layout-relative */
        static const uint32_t e0[] = {0x90000030u, 0xf9400210u, 0xd61f0a1fu};          /* braaz via bind */
        static const uint32_t e1[] = {0x90000031u, 0x91002231u, 0xf9400230u,
                                      0xf2e00851u, 0xd71f0a11u};                       /* braa, addr-div */
        static const uint32_t e2[] = {0x90000030u, 0xf9401210u, 0xd2824691u,
                                      0xdac11a30u, 0xb9400200u, 0xd65f03c0u};          /* autda */
        static const uint32_t e3[] = {0xd0000031u, 0x91004231u, 0xf9400230u, 0xf2e00ef1u,
                                      0xdac11e30u, 0xb9400200u, 0xd65f03c0u};          /* autdb, addr-div */
        static const uint32_t e4[] = {0x90000030u, 0xf9400e10u, 0xb9400200u, 0xd65f03c0u}; /* plain bind */
        static const uint32_t e5[] = {0x90000030u, 0xf9400a10u, 0xb9400200u, 0xd65f03c0u}; /* tagged rebase */
        static const uint32_t target[] = {0x528005c0u, 0xd65f03c0u};                     /* mov w0,#46; ret */
        code(image, ENTRY_OFF[0], e0, 3u);
        code(image, ENTRY_OFF[1], e1, 5u);
        code(image, ENTRY_OFF[2], e2, 6u);
        code(image, ENTRY_OFF[3], e3, 7u);
        code(image, ENTRY_OFF[4], e4, 4u);
        code(image, ENTRY_OFF[5], e5, 4u);
        code(image, 0x300u, target, 2u);
    }
}

static int host_answer(void) { return 42; }
static int host_values[8] = {10, 11, 12, 13, 14, 15, 16, 17};

typedef struct { int fail_value; } resolve_ctx;
static int resolve(void *opaque, const char *symbol, int32_t ordinal, uint64_t *value) {
    resolve_ctx *ctx = opaque;
    if (ordinal != 1) return -1;
    if (!strcmp(symbol, "_answer")) {
        *value = (uint64_t)(uintptr_t)&host_answer;
        return 0;
    }
    if (!strcmp(symbol, "_value") && !(ctx && ctx->fail_value)) {
        *value = (uint64_t)(uintptr_t)host_values;
        return 0;
    }
    return -1;
}

static uint64_t fake_signer(uint64_t v, uint64_t mod, unsigned key, void *ctx) {
    if (ctx) ++*(unsigned *)ctx;
    return v ^ (mod * UINT64_C(0x9e3779b97f4a7c15)) ^ ((uint64_t)(key + 1u) << 60u);
}

static void parse_ok(const uint8_t *image, ios27_macho_info *info, ios27_chained_plan *plan) {
    char error[160];
    assert(ios27_macho_parse(image, IMAGE_SIZE, info, error, sizeof(error)) == 0);
    if (ios27_chained_parse_arm64e(image, IMAGE_SIZE, info, plan, error, sizeof(error))) {
        fprintf(stderr, "arm64e chained parse failed: %s\n", error);
        abort();
    }
}

static void expect_refused(uint8_t *image, const char *why) {
    ios27_macho_info info;
    static ios27_chained_plan plan;
    char error[160] = "";
    assert(ios27_macho_parse(image, IMAGE_SIZE, &info, error, sizeof(error)) == 0);
    assert(ios27_chained_parse_arm64e(image, IMAGE_SIZE, &info, &plan, error, sizeof(error)) != 0);
    assert(plan.count == 0u && plan.import_count == 0u && error[0]);
    printf("  refused (%s): %s\n", why, error);
}

static void portable_tests(uint16_t format) {
    static uint8_t image[IMAGE_SIZE], copy[IMAGE_SIZE], before[IMAGE_SIZE];
    static ios27_chained_plan plan;
    ios27_macho_info info;
    const uint64_t load = UINT64_C(0x200000000);
    char error[160];
    unsigned calls = 0u;
    resolve_ctx rc = {0};
    build(image, format);
    parse_ok(image, &info, &plan);
    assert(plan.count == 6u && plan.import_count == 2u);
    assert(plan.imports[1].addend == 16 && !strcmp(plan.imports[1].symbol, "_value"));
    {   /* decoded fields, in chain order */
        const ios27_chained_patch *p = plan.patches;
        assert(p[0].is_bind && p[0].is_auth && p[0].import_index == 0u &&
               p[0].auth.key == IOS27_ARM64E_KEY_IA && !p[0].auth.discriminator);
        assert(!p[1].is_bind && p[1].is_auth && p[1].rebase_target == 0x300u &&
               p[1].auth.address_diversity && p[1].auth.discriminator == 0x42u);
        assert(!p[2].is_bind && !p[2].is_auth && p[2].rebase_target == 0x800u &&
               p[2].high8 == 0x5au);
        assert(p[3].is_bind && !p[3].is_auth && p[3].import_index == 1u &&
               p[3].bind_addend == -4);
        assert(p[4].is_auth && p[4].auth.key == IOS27_ARM64E_KEY_DA &&
               p[4].rebase_target == DATA_VM + 0x100u);
        assert(p[5].is_bind && p[5].is_auth && p[5].auth.key == IOS27_ARM64E_KEY_DB &&
               p[5].segment_offset == P2 + 0x10u && p[5].auth.address_diversity);
        for (unsigned i = 0u; i < 6u; ++i) assert(p[i].format == format);
    }
    /* The arm64 parser and the unsigned applier keep refusing arm64e. */
    assert(ios27_chained_parse(image, IMAGE_SIZE, &info, &plan, error, sizeof(error)) != 0);
    parse_ok(image, &info, &plan);
    memcpy(copy, image, IMAGE_SIZE);
    assert(ios27_chained_apply(copy, IMAGE_SIZE, &info, &plan, load, resolve, &rc,
                               error, sizeof(error)) != 0);
    assert(!memcmp(copy, image, IMAGE_SIZE));
    assert(ios27_chained_apply_signed(copy, IMAGE_SIZE, &info, &plan, load, resolve, &rc,
                                      NULL, NULL, error, sizeof(error)) != 0);
    /* Resolver failure for a strong import rolls everything back. */
    rc.fail_value = 1;
    assert(ios27_chained_apply_signed(copy, IMAGE_SIZE, &info, &plan, load, resolve, &rc,
                                      fake_signer, NULL, error, sizeof(error)) != 0);
    assert(!memcmp(copy, image, IMAGE_SIZE));
    rc.fail_value = 0;
    memcpy(before, copy, IMAGE_SIZE);
    assert(ios27_chained_apply_signed(copy, IMAGE_SIZE, &info, &plan, load, resolve, &rc,
                                      fake_signer, &calls, error, sizeof(error)) == 0);
    assert(calls == 4u);
    {
        const uint64_t d = load + DATA_VM;
        uint64_t answer = (uint64_t)(uintptr_t)&host_answer;
        uint64_t values = (uint64_t)(uintptr_t)host_values;
        ios27_arm64e_auth_fields ia0 = {IOS27_ARM64E_KEY_IA, 0u, 0u, 0};
        ios27_arm64e_auth_fields ia42 = {IOS27_ARM64E_KEY_IA, 1u, 0x42u, 0};
        ios27_arm64e_auth_fields da = {IOS27_ARM64E_KEY_DA, 0u, 0x1234u, 0};
        ios27_arm64e_auth_fields db = {IOS27_ARM64E_KEY_DB, 1u, 0x77u, 0};
        assert(rd64(copy + DATA_VM + 0x00u) ==
               fake_signer(answer, ios27_arm64e_modifier(&ia0, d), 0u, NULL));
        assert(rd64(copy + DATA_VM + 0x08u) ==
               fake_signer(load + 0x300u, ios27_arm64e_modifier(&ia42, d + 8u), 0u, NULL));
        assert(rd64(copy + DATA_VM + 0x10u) == ((load + 0x800u) | (UINT64_C(0x5a) << 56u)));
        assert(rd64(copy + DATA_VM + 0x18u) == values + 16u - 4u);
        assert(rd64(copy + DATA_VM + 0x20u) ==
               fake_signer(load + DATA_VM + 0x100u, ios27_arm64e_modifier(&da, d + 0x20u), 2u, NULL));
        assert(rd64(copy + DATA_VM + P2 + 0x10u) ==
               fake_signer(values + 16u, ios27_arm64e_modifier(&db, d + P2 + 0x10u), 3u, NULL));
        /* only the six slots changed */
        for (unsigned off = 0u; off < 0x28u; off += 8u)
            le64(before + DATA_VM + off, rd64(copy + DATA_VM + off));
        le64(before + DATA_VM + P2 + 0x10u, rd64(copy + DATA_VM + P2 + 0x10u));
        assert(!memcmp(before, copy, IMAGE_SIZE));
    }
    printf("arm64e chained format %u: 6 fixups (4 authenticated rebases/binds signed, "
           "19-bit bind addend, high8 tag)\n", format);
}

static void refusal_tests(void) {
    static uint8_t image[IMAGE_SIZE];
    build(image, 9u); le32(image + 8u, 0u);
    expect_refused(image, "arm64 image");
    build(image, 9u); le16(image + FIX_OFF + 0x32u, 6u);
    expect_refused(image, "PTR_64_OFFSET in arm64e mode");
    build(image, 9u); le16(image + FIX_OFF + 0x32u, 7u);
    expect_refused(image, "ARM64E_KERNEL format");
    build(image, 1u); le64(image + DATA_VM + 0x10u, plain_rebase(0x800u, 0x5au, 1u));
    expect_refused(image, "ARM64E rebase given as offset, below preferred base");
    build(image, 9u); le64(image + DATA_VM, rd64(image + DATA_VM) | (UINT64_C(1) << 20u));
    expect_refused(image, "USERLAND bind zero bits");
    build(image, 12u); le64(image + DATA_VM, rd64(image + DATA_VM) | (UINT64_C(1) << 28u));
    expect_refused(image, "USERLAND24 bind zero bits");
    build(image, 12u); le64(image + DATA_VM + 0x18u, plain_bind(2u, 0, 1u));
    expect_refused(image, "bind ordinal out of range");
    build(image, 9u); le64(image + DATA_VM + 0x20u, auth_rebase(0x9000u, 0u, 0u, 2u, 0u));
    expect_refused(image, "auth rebase outside image");
    build(image, 9u); le64(image + DATA_VM + 0x20u, auth_rebase(DATA_VM + 0x100u, 0u, 0u, 2u, 0x7ffu));
    expect_refused(image, "next escapes page");
    build(image, 9u); le16(image + FIX_OFF + 0x46u, 0x014u);
    expect_refused(image, "4-byte aligned page start");
}

#if defined(__aarch64__) && defined(__linux__)
typedef int (*entry_fn)(void);
typedef struct { uint8_t *map; } loaded;

static uint64_t hw_signer(uint64_t v, uint64_t mod, unsigned key, void *ctx) {
    (void)ctx;
    return ios27_arm64e_hw_sign(v, mod, key);
}

static loaded load_image(uint16_t format) {
    static uint8_t image[IMAGE_SIZE], copy[IMAGE_SIZE];
    static ios27_chained_plan plan;
    ios27_macho_info info;
    char error[160];
    loaded l;
    resolve_ctx rc = {0};
    build(image, format);
    parse_ok(image, &info, &plan);
    l.map = mmap(NULL, 0x8000u, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(l.map != MAP_FAILED && ((uintptr_t)l.map & 0xfffu) == 0u);
    memcpy(copy, image, IMAGE_SIZE);
    if (ios27_chained_apply_signed(copy, IMAGE_SIZE, &info, &plan, (uint64_t)(uintptr_t)l.map,
                                   resolve, &rc, hw_signer, NULL, error, sizeof(error))) {
        fprintf(stderr, "native arm64e chained apply failed: %s\n", error);
        abort();
    }
    memcpy(l.map, copy, 0x1000u);                       /* __TEXT file bytes */
    memcpy(l.map + DATA_VM, copy + DATA_VM, 0x4000u);   /* __DATA file bytes */
    __builtin___clear_cache((char *)l.map, (char *)l.map + 0x1000u);
    assert(mprotect(l.map, 0x4000u, PROT_READ | PROT_EXEC) == 0);
    return l;
}

static int call(const loaded *l, unsigned entry) {
    entry_fn fn = (entry_fn)(uintptr_t)(l->map + ENTRY_OFF[entry]);
    return fn();
}

static int child(const loaded *l, unsigned entry, int expect) {
    int status;
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid) {
        struct rlimit none = {0, 0};
        (void)setrlimit(RLIMIT_CORE, &none);
        alarm(10u);
        _exit(call(l, entry) == expect ? 0 : 1);
    }
    assert(waitpid(pid, &status, 0) == pid);
    return WIFSIGNALED(status) ? -WTERMSIG(status) : WEXITSTATUS(status);
}

static void unload(loaded *l) { assert(munmap(l->map, 0x8000u) == 0); }

/* Replace one signed slot with a forgery that is provably different from the
 * correct signature in this process, so the fault cannot be a PAC collision. */
static uint64_t forge(uint64_t current, uint64_t target, unsigned key,
                      uint64_t slot, unsigned blend, uint16_t disc) {
    for (unsigned k = 0u; k < 4096u; ++k) {
        uint16_t d = (uint16_t)(disc + k);
        uint64_t mod = blend ? ios27_arm64e_blend(slot, d) : d;
        uint64_t forged = ios27_arm64e_hw_sign(target, mod, key);
        if (forged != current) return forged;
    }
    abort();
}

static int native_tests(void) {
    static const int expected[6] = {42, 0x2e, 0x2727, 14, 13, 0x5a5a};
    static const uint16_t formats[3] = {1u, 9u, 12u};
    if (!ios27_arm64e_pac_available()) {
        printf("skip: FEAT_PAuth (HWCAP_PACA) not available\n");
        return 77;
    }
    for (unsigned f = 0u; f < 3u; ++f) {
        loaded l = load_image(formats[f]);
        for (unsigned e = 0u; e < 6u; ++e) {
            int got = call(&l, e);
            if (got != expected[e]) {
                fprintf(stderr, "format %u entry %u returned %d\n", formats[f], e, got);
                abort();
            }
            assert(child(&l, e, expected[e]) == 0);
        }
        printf("native arm64e chained format %u: braaz/braa/autda/autdb/plain/tagged entries all correct\n",
               formats[f]);
        unload(&l);
    }
    for (unsigned c = 0u; c < 5u; ++c) {
        loaded l = load_image(12u);
        uint64_t base = (uint64_t)(uintptr_t)l.map, d = base + DATA_VM;
        uint64_t answer = (uint64_t)(uintptr_t)&host_answer;
        uint64_t values = (uint64_t)(uintptr_t)host_values;
        uint8_t *slot;
        uint64_t forged;
        unsigned entry;
        const char *name;
        switch (c) {
        case 0:
            slot = l.map + DATA_VM; entry = 0u; name = "IA auth bind, wrong discriminator";
            forged = forge(rd64(slot), answer, IOS27_ARM64E_KEY_IA, d, 0u, 1u);
            break;
        case 1:
            slot = l.map + DATA_VM; entry = 0u; name = "IA auth bind left unsigned";
            forged = answer;
            assert(ios27_arm64e_hw_sign(answer, 0u, IOS27_ARM64E_KEY_IA) != answer);
            break;
        case 2:
            slot = l.map + DATA_VM + 8u; entry = 1u; name = "IA auth rebase without address blend";
            forged = forge(rd64(slot), base + 0x300u, IOS27_ARM64E_KEY_IA, d + 8u, 0u, 0x42u);
            break;
        case 3:
            slot = l.map + DATA_VM + 0x20u; entry = 2u; name = "DA auth rebase signed with DB";
            forged = forge(rd64(slot), d + 0x100u, IOS27_ARM64E_KEY_DB, d + 0x20u, 0u, 0x1234u);
            break;
        default:
            slot = l.map + DATA_VM + P2 + 0x10u; entry = 3u; name = "DB auth bind, wrong blended discriminator";
            forged = forge(rd64(slot), values + 16u, IOS27_ARM64E_KEY_DB, d + P2 + 0x10u, 1u, 0x78u);
            break;
        }
        le64(slot, forged);
        {
            int outcome = child(&l, entry, expected[entry]);
            printf("  %s: child %s %d\n", name,
                   outcome < 0 ? "killed by signal" : "exited", outcome < 0 ? -outcome : outcome);
            assert(outcome == -SIGILL || outcome == -SIGSEGV || outcome == -SIGBUS ||
                   outcome == -SIGTRAP);
        }
        unload(&l);
    }
    return 0;
}
#endif

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--native")) {
#if defined(__aarch64__) && defined(__linux__)
        return native_tests();
#else
        printf("skip: native arm64e chained execution requires AArch64 Linux\n");
        return 77;
#endif
    }
    if (argc != 1) {
        fprintf(stderr, "usage: %s [--native]\n", argv[0]);
        return 2;
    }
    portable_tests(1u);
    portable_tests(9u);
    portable_tests(12u);
    refusal_tests();
    printf("arm64e chained fixup tests passed\n");
    return 0;
}

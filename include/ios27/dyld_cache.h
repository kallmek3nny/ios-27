#ifndef IOS27_DYLD_CACHE_H
#define IOS27_DYLD_CACHE_H

#include "ios27/arm64e_auth.h"
#include "ios27/macho.h"
#include <stddef.h>
#include <stdint.h>

/*
 * Phase 27b: bounded dyld shared cache reader and slide-info rebaser.
 *
 * Read-only parsing of the modern (dyld 1100+) split cache layout:
 * dyld_cache_header, dyld_cache_mapping_info, dyld_cache_mapping_and_slide_info,
 * dyld_subcache_entry (56-byte, suffixed form) and dyld_cache_image_info,
 * for "dyld_v1   arm64" and "dyld_v1  arm64e" caches.
 *
 * Slide info v2 (arm64), v3 (arm64e) and v5 (arm64e) chains are validated in
 * full before a single byte is written, then applied to a caller-owned
 * writable copy of one mapping. arm64e authenticated rebases are signed only
 * through a caller-supplied signer (phase 27a), never forged in software.
 *
 * Not provided: closures/PrebuiltLoaderSets, applying cache patches, ObjC/Swift
 * optimizations, local symbols, code-signature validation, v1/v4 slide info,
 * the 24-byte pre-suffix subcache table, or executable mappings. Inputs must
 * be trusted and quiescent; validation is not a sandbox for hostile files.
 */

#define IOS27_CACHE_MAX_PARTS 64u
#define IOS27_CACHE_MAX_MAPPINGS 256u
#define IOS27_CACHE_MAX_IMAGES 65536u
#define IOS27_CACHE_SUFFIX_MAX 32u

typedef struct {
    const uint8_t *bytes;
    size_t size;
} ios27_cache_part_input;

typedef struct {
    uint64_t address;      /* unslid VM address */
    uint64_t size;
    uint64_t file_offset;  /* within its part */
    uint64_t flags;        /* DYLD_CACHE_MAPPING_* from the slide table, else 0 */
    uint64_t slide_offset; /* slide info file offset within its part, 0 if none */
    uint64_t slide_size;
    uint32_t max_prot;
    uint32_t init_prot;
    uint32_t slide_version; /* 0 when the mapping has no slide info */
    uint32_t part;          /* 0 = main cache file */
} ios27_cache_mapping;

typedef struct {
    unsigned arm64e : 1;
    unsigned simulator : 1;
    uint8_t uuid[16];
    uint32_t platform;
    uint32_t format_version;
    uint64_t shared_region_start;
    uint64_t shared_region_size;
    uint64_t max_slide;
    uint32_t images_offset;
    uint32_t images_count;
    size_t part_count;                 /* 1 + subcache entries */
    char suffix[IOS27_CACHE_MAX_PARTS][IOS27_CACHE_SUFFIX_MAX];
    uint8_t part_uuid[IOS27_CACHE_MAX_PARTS][16];
    uint64_t part_vm_offset[IOS27_CACHE_MAX_PARTS];
    size_t mapping_count;              /* across all parts, sorted by address */
    ios27_cache_mapping mappings[IOS27_CACHE_MAX_MAPPINGS];
} ios27_cache_info;

/* Parse only the main file: header, its own mappings, subcache table and
 * image table. part_count tells the caller which suffixed files to open. */
int ios27_cache_parse_main(const uint8_t *main, size_t size,
                           ios27_cache_info *out, char *error, size_t cap);

/* Parse main (parts[0]) plus every subcache in table order. Subcache magic,
 * platform and UUID must match; each part's first mapping must begin at
 * shared_region_start + vm offset; all mappings must lie in the shared
 * region and must not overlap; slide tables must mirror the mappings. */
int ios27_cache_parse(const ios27_cache_part_input *parts, size_t part_count,
                      ios27_cache_info *out, char *error, size_t cap);

/* Image table entry i: unslid header address and NUL-terminated path inside
 * main (pointer into the caller's buffer). */
int ios27_cache_image(const ios27_cache_info *info, const uint8_t *main,
                      size_t size, uint32_t index, uint64_t *address,
                      const char **path, char *error, size_t cap);

int ios27_cache_find_image(const ios27_cache_info *info, const uint8_t *main,
                           size_t size, const char *path, uint32_t *index);

/* Translate an unslid VM span to (mapping index, part file offset). */
int ios27_cache_locate(const ios27_cache_info *info, uint64_t address,
                       uint64_t size, size_t *mapping, uint64_t *file_offset);

typedef struct {
    const uint8_t *bytes; /* borrowed view of the Mach-O header and load commands */
    size_t size;
    uint64_t address;
    uint64_t file_offset;
    uint32_t part;
    uint32_t load_commands;
    ios27_macho_info macho;
} ios27_cache_image_view;

/* Locate an image by cache image-table index and inspect its Mach-O commands.
 * The header and commands must fit within one file-backed cache mapping.
 * The returned view borrows bytes from parts[] for read-only inspection. */
int ios27_cache_inspect_image(const ios27_cache_info *info,
                              const ios27_cache_part_input *parts, size_t part_count,
                              uint32_t index, ios27_cache_image_view *out,
                              char *error, size_t cap);

typedef struct {
    uint64_t address; /* unslid VM address */
    uint64_t size;
    uint32_t version; /* zero when the cache has no patch table */
    uint32_t location_version;
    uint64_t images;
    uint64_t exports;
    uint64_t clients;
    uint64_t client_exports;
    uint64_t locations;
    uint64_t name_bytes;
    uint64_t got_clients;
    uint64_t got_exports;
    uint64_t got_locations;
} ios27_cache_patch_summary;

/* Inspect the v4 patch-table header and array spans using the same parts
 * supplied to ios27_cache_parse. A cache without a table yields a zeroed
 * summary. Inspection reads only metadata geometry and counts. */
int ios27_cache_inspect_patch_table(const ios27_cache_info *info,
                                    const ios27_cache_part_input *parts,
                                    size_t part_count, ios27_cache_patch_summary *out,
                                    char *error, size_t cap);

/* Inspect the layout and verify record index ranges, terminated export names,
 * and GOT locations relative to the shared region. A cache without a table
 * yields a zeroed summary. Validation reads metadata from the input parts. */
int ios27_cache_validate_patch_records(const ios27_cache_info *info,
                                       const ios27_cache_part_input *parts,
                                       size_t part_count, ios27_cache_patch_summary *out,
                                       char *error, size_t cap);

typedef struct {
    uint32_t version; /* zero when the cache has no patch table */
    uint32_t clients;
    uint32_t exports;
    uint32_t got_exports;
    uint64_t client_export_refs;
    uint64_t got_location_refs;
} ios27_cache_patch_image_summary;

/* Inspect one image's export and client ranges by image-table index.
 * Reference totals sum the counts declared by that image's client and GOT
 * records. A cache without a table yields a zeroed summary. */
int ios27_cache_inspect_patch_image(const ios27_cache_info *info,
                                    const ios27_cache_part_input *parts, size_t part_count,
                                    uint32_t index, ios27_cache_patch_image_summary *out,
                                    char *error, size_t cap);

/*
 * Rebase one mapping in place. data must be a writable copy of exactly
 * mapping.size bytes taken from its part at mapping.file_offset; slide is the
 * runtime displacement from the unslid addresses (page-aligned, <= max_slide).
 * Every chain on every page is validated first; on any error data is
 * untouched. Authenticated v3/v5 rebases require signer (else refused) and
 * are signed with the slid slot address as address diversity.
 */
int ios27_cache_slide_mapping(const ios27_cache_info *info,
                              const ios27_cache_part_input *parts,
                              size_t part_count, size_t mapping,
                              uint8_t *data, uint64_t slide,
                              ios27_arm64e_signer signer, void *context,
                              size_t *rebased, char *error, size_t cap);

/*
 * Phase 27d (Linux/Android only): map a parsed cache into this process.
 *
 * Every mapping is placed with MAP_PRIVATE | MAP_FIXED_NOREPLACE at
 * address + slide from fds[part] at file_offset; an occupied range is an
 * error, never permission to replace it. Mappings with slide info are
 * mapped RW, validated against parts[] (the caller's read-only view of the
 * same files) and rebased in place. Each descriptor's size and cache header
 * must match its part and the parsed UUID. Then every mapping is set to
 * init_prot WITHOUT PROT_EXEC and checked against /proc/self/maps. A
 * non-zero slide needs slide info. Any failure unmaps everything this call
 * created. No executable page is ever created and no cache code runs.
 */
typedef struct {
    void *address;
    size_t size;
    int prot;   /* final PROT_READ / PROT_WRITE bits */
} ios27_cache_region;

typedef struct {
    size_t count;
    uint64_t slide;
    size_t rebased;
    ios27_cache_region regions[IOS27_CACHE_MAX_MAPPINGS];
} ios27_cache_mapped;

int ios27_cache_map(const ios27_cache_info *info,
                    const ios27_cache_part_input *parts, const int *fds,
                    size_t part_count, uint64_t slide,
                    ios27_arm64e_signer signer, void *context,
                    ios27_cache_mapped *out, char *error, size_t cap);

/* Unmap every region recorded by ios27_cache_map; idempotent. */
void ios27_cache_unmap(ios27_cache_mapped *mapped);

/*
 * Phase 27e: export lookup and re-export symbol resolution over cached images.
 *
 * The export trie of a cached image lives in the cache's shared LINKEDIT.
 * Its load-command offset is translated through the image's own __LINKEDIT
 * segment (vm = linkedit.vmaddr + offset - linkedit.fileoff) and read from
 * the one file-backed cache mapping that holds it. Only the path for the
 * requested name is walked: no enumeration of a whole (possibly huge) trie.
 *
 * Results are metadata. address is an unslid cache VM address; nothing is
 * mapped, bound, called or made executable here, and a found export is not
 * evidence that its implementation exists (see the simulator host-library
 * placeholders in springboard-loading.md).
 */
#define IOS27_CACHE_SYMBOL_NAME_MAX 4096u
#define IOS27_CACHE_RESOLVE_MAX_DEPTH 128u
#define IOS27_CACHE_RESOLVE_MAX_STEPS 4096u

typedef struct {
    uint64_t flags;        /* EXPORT_SYMBOL_FLAGS_* as stored */
    uint64_t value;        /* image-relative offset, absolute value, or reexport ordinal */
    uint64_t resolver;     /* image-relative, STUB_AND_RESOLVER only */
    const char *imported;  /* reexport only: borrowed, NUL-terminated, may be "" */
} ios27_cache_export;

/* Look name up in one cached image's export trie. Returns 0 when found,
 * 1 when the image exports no such name (or has no trie), -1 on malformed
 * commands, spans or trie bytes. out is zeroed unless 0 is returned. */
int ios27_cache_lookup_export(const ios27_cache_info *info,
                              const ios27_cache_part_input *parts, size_t part_count,
                              uint32_t index, const char *name,
                              ios27_cache_export *out, char *error, size_t cap);

typedef struct {
    uint32_t requested;        /* image-table index the lookup started from */
    uint32_t provider;         /* image-table index that defines the symbol */
    uint32_t hops;             /* reexport edges followed (explicit or implicit) */
    uint64_t flags;
    uint64_t offset;           /* provider-relative offset, or the absolute value */
    uint64_t address;          /* unslid VM address; equals offset for absolute */
    uint64_t resolver_address; /* unslid VM address of the resolver, else 0 */
    const char *name;          /* name as defined by the provider (borrowed) */
    const char *provider_path; /* borrowed from the cache image table */
    const char *missing_image; /* absent result only: first explicit reexport
                                  target that is not in the cache, else NULL */
    unsigned host_placeholder; /* phase 27g: target is zero-filled host code */
} ios27_cache_symbol;

/*
 * Resolve name as seen by clients of image index, the way dyld does for a
 * two-level-namespace lookup: a defined export wins; an explicit reexport
 * entry follows its 1-based dependency ordinal (and optional new name) and
 * does not fall back; otherwise each LC_REEXPORT_DYLIB dependency is searched
 * depth-first in load-command order. A (image, name) pair already on the
 * current path ends that branch, which makes cycles terminate.
 * Dependencies are matched to cache images by exact install path.
 * Regular, thread-local and resolver targets must lie inside a segment of
 * the provider. Returns 0 resolved, 1 absent, -1 malformed or a depth/step
 * bound exceeded. out is fully written on 0 and 1 (zeroed except requested
 * and missing_image on 1).
 */
int ios27_cache_resolve_symbol(const ios27_cache_info *info,
                               const ios27_cache_part_input *parts, size_t part_count,
                               uint32_t index, const char *name,
                               ios27_cache_symbol *out, char *error, size_t cap);

/*
 * Phase 27f: bind a standalone image's chained imports against the cache.
 *
 * Each chained import's two-level ordinal selects the image's dependency
 * (LC_LOAD/WEAK/REEXPORT/UPWARD/LAZY_LOAD_DYLIB, in load-command order);
 * that install path must be a cache image and the symbol is resolved with
 * ios27_cache_resolve_symbol. The bound value is the unslid address plus
 * slide (the slide the cache was, or will be, mapped with), or the raw value
 * of an absolute export. Planning reads metadata only; applying goes through
 * ios27_chained_apply on the caller's writable copy, all-or-nothing.
 *
 * Not supported (reported, never guessed): self/main-executable/flat/weak
 * lookup ordinals (<= 0) and thread-local exports, which need a TLV
 * descriptor rather than an address. A bound address is where the symbol
 * would be in this process's cache mapping; it is not executable and its
 * code may be a host placeholder.
 */
#include "ios27/chained.h"

enum {
    IOS27_CACHE_BIND_RESOLVED = 0,
    IOS27_CACHE_BIND_WEAK_MISSING = 1,  /* weak import, absent: binds to 0 */
    IOS27_CACHE_BIND_MISSING = 2,       /* required import, absent */
    IOS27_CACHE_BIND_UNSUPPORTED = 3,   /* main-exec ordinal in a dylib, self reexport/resolver */
    IOS27_CACHE_BIND_HOST_PLACEHOLDER = 4, /* exported, but the code is a
                                             zero-filled simulator host stub */
    IOS27_CACHE_BIND_OVERRIDDEN = 5     /* phase 27n: placeholder bound to a caller replacement */
};

typedef struct {
    uint32_t status;
    uint32_t provider;        /* cache image index when resolved */
    uint32_t hops;
    uint64_t flags;
    uint64_t unslid;          /* unslid VM address (absolute: the value) */
    uint64_t value;           /* what the slot receives before addends */
    const char *dependency;   /* borrowed from the image; NULL for ordinal <= 0 */
    const char *missing_image;/* absent: dependency or reexport target not in the cache */
    unsigned in_client;       /* phase 27i: defined by the client image itself */
} ios27_cache_import_binding;

typedef struct {
    const ios27_chained_plan *plan; /* borrowed; must outlive apply */
    uint64_t slide;
    uint64_t load_base;       /* client runtime base used for self-bound values */
    size_t import_count;
    size_t used;              /* imports referenced by at least one bind site */
    size_t resolved, weak_missing, missing, unsupported; /* over used imports */
    size_t host_placeholder;  /* used imports bound into placeholder code */
    size_t tlv;               /* phase 27j: resolved imports bound to a TLV descriptor */
    ios27_cache_import_binding imports[IOS27_CHAINED_MAX_IMPORTS];
    unsigned char is_used[IOS27_CHAINED_MAX_IMPORTS];
} ios27_cache_bindings;

/* Plan every import of plan (parsed from file). Returns 0 when every used
 * import is resolved or weak-missing, 1 when at least one used import is
 * missing, unsupported or a host placeholder (out is still complete, for a census), -1 when the
 * image, a dependency ordinal or cache metadata is malformed. */
int ios27_cache_bind_plan(const ios27_cache_info *info,
                          const ios27_cache_part_input *parts, size_t part_count,
                          const uint8_t *file, size_t size,
                          const ios27_chained_plan *plan, uint64_t slide,
                          ios27_cache_bindings *out, char *error, size_t cap);

/* ios27_bind_resolver over a planned ios27_cache_bindings (context). Only
 * RESOLVED imports succeed; ios27_chained_apply zeroes absent weak ones. */
int ios27_cache_bind_resolver(void *context, const char *symbol,
                              int32_t ordinal, uint64_t *address);

/* Plan, refuse unless the plan returned 0, then apply to copy (a writable
 * copy of file) at load_base. On any failure copy is unchanged. */
int ios27_cache_bind_apply(const ios27_cache_info *info,
                           const ios27_cache_part_input *parts, size_t part_count,
                           uint8_t *copy, size_t size, const ios27_macho_info *macho,
                           const ios27_chained_plan *plan, uint64_t slide,
                           uint64_t load_base, ios27_cache_bindings *out,
                           char *error, size_t cap);

/*
 * Phase 27g: Simulator caches are built against three macOS host libraries
 * (libsystem_kernel, libsystem_platform, libsystem_pthread). The cache keeps
 * their export tries but their instruction sections are zero-filled, so a
 * symbol can resolve while no implementation exists.
 *
 * For a cache image whose LC_ID_DYLIB is one of those three, every
 * instruction section (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS,
 * non-empty) must be a regular section in an r-x segment, 4-byte aligned,
 * inside its segment's VM and file spans with matching offsets, at most
 * 1 MiB in total; then, when all of those bytes are zero, those ranges are
 * placeholders. Any other image, or non-zero code, yields no ranges: that is
 * "unclassified", never evidence that the code works. A non-absolute,
 * non-TLV export is a placeholder when [address, address + 4) lies inside a
 * range (address = __TEXT vmaddr + offset). Matches
 * tools/apple-cache-audit.py Image.host_placeholder_ranges.
 */
#define IOS27_CACHE_MAX_PLACEHOLDER_RANGES 64u

typedef struct {
    size_t count;
    uint64_t zero_bytes;
    uint64_t start[IOS27_CACHE_MAX_PLACEHOLDER_RANGES]; /* unslid VM */
    uint64_t end[IOS27_CACHE_MAX_PLACEHOLDER_RANGES];
} ios27_cache_placeholders;

/* -1 when a host library's code sections are malformed. */
int ios27_cache_host_placeholders(const ios27_cache_info *info,
                                  const ios27_cache_part_input *parts, size_t part_count,
                                  uint32_t index, ios27_cache_placeholders *out,
                                  char *error, size_t cap);

/*
 * Phase 27h: arm64e clients and the live mapping.
 *
 * ios27_cache_bind_plan refuses an arm64e client against an arm64 cache
 * (arm64 clients may use either, as on arm64e devices). For an arm64e
 * client, parse with ios27_chained_parse_arm64e and apply with
 * ios27_cache_bind_apply_signed: authenticated bind slots are signed with
 * signer over the bound cache address and the slot's runtime address
 * (load_base + its image offset); absent weak imports stay an unsigned 0.
 *
 * ios27_cache_bind_check_mapped confirms a plan against a live
 * ios27_cache_map result: same slide, and every used, resolved, non-absolute
 * value inside one of the mapped regions. It reads no target bytes.
 */
int ios27_cache_bind_apply_signed(const ios27_cache_info *info,
                                  const ios27_cache_part_input *parts, size_t part_count,
                                  uint8_t *copy, size_t size, const ios27_macho_info *macho,
                                  const ios27_chained_plan *plan, uint64_t slide,
                                  uint64_t load_base,
                                  ios27_arm64e_signer signer, void *signer_context,
                                  ios27_cache_bindings *out, char *error, size_t cap);

int ios27_cache_bind_check_mapped(const ios27_cache_bindings *bindings,
                                  const ios27_cache_mapped *mapped,
                                  size_t *checked, char *error, size_t cap);

/*
 * Phase 27i: special two-level ordinals.
 *
 *  0  self          the client's own export trie (regular or absolute;
 *                   value = load_base + offset)
 * -1  main exec     as self when the client is MH_EXECUTE; otherwise there is
 *                   no main executable here and the import is unsupported
 * -2  flat lookup   first definition in search order: the client, then each
 *                   direct dependency in load-command order (each through its
 *                   cache re-exports)
 * -3  weak lookup   the same order, but the first non-weak definition wins
 *                   over earlier weak ones (weak-definition coalescing)
 *
 * The flat/weak search covers the client and its direct dependencies only,
 * not dyld's whole load order (inserted libraries, the full closure); it is
 * a bounded approximation and is documented as such. Self re-exports and
 * thread-local definitions stay unsupported. ios27_cache_bind_plan uses the
 * client's preferred base (lowest file-backed segment) as load_base;
 * ios27_cache_bind_plan_at takes it explicitly, and the apply calls plan with
 * their own load_base so self-bound values match the rebased image.
 */
int ios27_cache_bind_plan_at(const ios27_cache_info *info,
                             const ios27_cache_part_input *parts, size_t part_count,
                             const uint8_t *file, size_t size,
                             const ios27_chained_plan *plan, uint64_t slide,
                             uint64_t load_base,
                             ios27_cache_bindings *out, char *error, size_t cap);

/*
 * Phase 27j: thread-local imports. A thread-local export's value is the
 * offset of its 24-byte TLV descriptor ({thunk, key, offset}); dyld binds the
 * import slot to that descriptor's address, and the client calls the thunk
 * through it. Resolution now requires the descriptor to lie inside an
 * S_THREAD_LOCAL_VARIABLES section of the provider (cache image or the
 * client itself) and binds the slot to its address (slid for cache images).
 * The descriptors' thunk and key are NOT initialized here: that is dyld's
 * TLV runtime (tlv_get_addr, pthread keys), which this project does not
 * have, so a bound TLV import is an address, never usable thread storage.
 * bindings.tlv counts them.
 */

/*
 * Phase 27k: load a standalone client next to the live cache mapping
 * (Linux/Android only; elsewhere the call fails closed).
 *
 * The client's segments are mapped into one fresh anonymous private range
 * chosen by the kernel. Its chained fixups are applied at that runtime base:
 * imports go through ios27_cache_bind_plan_at, bound against the mapping's
 * slide and checked with ios27_cache_bind_check_mapped, and internal
 * rebases are applied. arm64e clients need signer. Each segment is then
 * sealed with its initprot minus PROT_EXEC, so nothing here is ever
 * executable. Code segments are mapped read-only and counted in
 * exec_withheld, and the result is confirmed in /proc/self/maps.
 *
 * Segments must be host-page aligned (their own protections need their own
 * pages), non-overlapping and span at most 64 MiB. Zero-size and
 * no-access (__PAGEZERO-style) segments are skipped. Every failure unmaps
 * everything and clears out; the client file bytes are never written.
 */
typedef struct {
    size_t imports;
    size_t resolved, weak_missing, missing, unsupported, host_placeholder, tlv;
    size_t classic_bind_bytes;
    size_t per_ordinal_special; /* imports with ordinal <= 0 */
    size_t overridden;          /* phase 27n: placeholders bound to a replacement */
} ios27_cache_census;

#define IOS27_CACHE_CLIENT_MAX_SPAN (64u * 1024u * 1024u)

typedef struct {
    void *base;              /* runtime address of the lowest mapped segment */
    size_t size;             /* whole reserved span */
    uint64_t preferred_base; /* that segment's vmaddr in the file */
    size_t segment_count;
    size_t exec_withheld;    /* segments whose PROT_EXEC was not granted */
    /* phase 27m: past the plan's 256-entry limits the loader binds through
     * ios27_cache_bind_image; bindings is then zeroed and census holds the
     * import classification. fixups counts applied chained fixups. */
    unsigned uncapped;
    size_t fixups;
    ios27_cache_census census;
    struct {
        void *address;
        size_t size;
        int prot;            /* final PROT_READ / PROT_WRITE bits */
        char name[17];
    } segments[IOS27_MAX_SEGMENTS];
} ios27_cache_client;

int ios27_cache_client_load(const ios27_cache_info *info,
                            const ios27_cache_part_input *parts, size_t part_count,
                            const ios27_cache_mapped *mapped,
                            const uint8_t *file, size_t size,
                            ios27_arm64e_signer signer, void *signer_context,
                            ios27_cache_client *out, ios27_cache_bindings *bindings,
                            char *error, size_t cap);

/* Unmap a loaded client; idempotent. */
void ios27_cache_client_unload(ios27_cache_client *client);

/*
 * Phase 27l: import census for real images. ios27_chained_plan holds at
 * most 256 imports and 256 patches, enough for fixtures but not for real
 * frameworks (SpringBoard.framework has thousands). The census reads the
 * LC_DYLD_CHAINED_FIXUPS import table directly (DYLD_CHAINED_IMPORT,
 * _ADDEND and _ADDEND64; uncompressed symbol names) with up to
 * IOS27_CACHE_CENSUS_MAX_IMPORTS entries, resolves every import with the
 * same rules as ios27_cache_bind_plan (re-exports, special ordinals, TLV,
 * host placeholders) at the client's preferred base, and reports counts.
 * It binds nothing and allocates O(1) memory beyond the resolver.
 *
 * Every import is counted, used or not (finding bind sites needs a chain
 * walk, which the Python census does); a classic LC_DYLD_INFO bind stream
 * is reported in classic_bind_bytes and not interpreted. row, when not
 * NULL, receives each import in table order; a nonzero return from it
 * stops the census with -1.
 */
#define IOS27_CACHE_CENSUS_MAX_IMPORTS (1u << 20)


typedef int (*ios27_cache_census_row)(void *context, size_t index, int32_t ordinal,
                                      unsigned weak, const char *name,
                                      const ios27_cache_import_binding *binding);

int ios27_cache_import_census(const ios27_cache_info *info,
                              const ios27_cache_part_input *parts, size_t part_count,
                              const uint8_t *file, size_t size, uint64_t slide,
                              ios27_cache_census_row row, void *context,
                              ios27_cache_census *out, char *error, size_t cap);

/*
 * Phase 27m: uncapped binding for real-sized images. Imports are classified
 * by the census (same rules as ios27_cache_bind_plan, at load_base) and every
 * chained fixup is applied through ios27_chained_apply_walk, with no
 * 256-entry limit. Refused unless the census finds no required-missing,
 * unsupported or host-placeholder import (the census counts every import,
 * used or not, so this is stricter than the plan binder). All-or-nothing:
 * on any failure copy is unchanged. arm64e images need signer.
 */
int ios27_cache_bind_image(const ios27_cache_info *info,
                           const ios27_cache_part_input *parts, size_t part_count,
                           uint8_t *copy, size_t size, const ios27_macho_info *macho,
                           uint64_t slide, uint64_t load_base,
                           ios27_arm64e_signer signer, void *signer_context,
                           ios27_cache_census *census, size_t *applied,
                           char *error, size_t cap);

/*
 * Phase 27n: explicit replacements for host-placeholder imports.
 *
 * A caller that HAS an implementation (for example the platform-memory
 * bridge's original memcpy/strlen code, loaded as its own image) lists it
 * here. An override applies to an import only when that import resolves to
 * a host placeholder (phase 27g) in exactly the named provider, by its
 * LC_ID_DYLIB install name (the key 27g classifies on), under exactly the
 * named symbol, as the provider defines
 * it after re-exports. Any other import is never retargeted, even when the
 * name matches. A matching import becomes IOS27_CACHE_BIND_OVERRIDDEN and
 * binds to the replacement address. That address must lie inside one of the
 * caller's declared regions, and it is never slid.
 *
 * The table is validated before use: every provider must be one of the
 * three simulator host libraries, names non-empty and bounded, no duplicate
 * (provider, symbol) pairs, every address inside a region, at most
 * IOS27_CACHE_MAX_OVERRIDES entries. Overrides that match nothing are
 * reported (unused), never an error. This is opt-in plumbing; the
 * replacements' correctness is the caller's responsibility.
 */
#define IOS27_CACHE_MAX_OVERRIDES 1024u
#define IOS27_CACHE_MAX_OVERRIDE_REGIONS 16u

typedef struct {
    const char *provider;   /* e.g. "/usr/lib/system/libsystem_platform.dylib" */
    const char *symbol;     /* as the provider defines it, e.g. "_memcpy" */
    uint64_t address;       /* absolute replacement address */
} ios27_cache_override;

typedef struct {
    uint64_t start, size;
} ios27_cache_override_region;

typedef struct {
    const ios27_cache_override *entries;
    size_t count;
    const ios27_cache_override_region *regions; /* replacement code/data */
    size_t region_count;
    /* written by the binder: per-entry hit counts, sized count (may be NULL) */
    size_t *hits;
} ios27_cache_overrides;

int ios27_cache_overrides_validate(const ios27_cache_overrides *o, char *error, size_t cap);

/* Census and uncapped binding with overrides. The census gains .overridden;
 * a host placeholder with no matching override still refuses binding. */
int ios27_cache_import_census_with(const ios27_cache_info *info,
                                   const ios27_cache_part_input *parts, size_t part_count,
                                   const uint8_t *file, size_t size, uint64_t slide,
                                   const ios27_cache_overrides *overrides,
                                   ios27_cache_census_row row, void *context,
                                   ios27_cache_census *out, char *error, size_t cap);

int ios27_cache_bind_image_with(const ios27_cache_info *info,
                                const ios27_cache_part_input *parts, size_t part_count,
                                uint8_t *copy, size_t size, const ios27_macho_info *macho,
                                uint64_t slide, uint64_t load_base,
                                const ios27_cache_overrides *overrides,
                                ios27_arm64e_signer signer, void *signer_context,
                                ios27_cache_census *census, size_t *applied,
                                char *error, size_t cap);

#endif

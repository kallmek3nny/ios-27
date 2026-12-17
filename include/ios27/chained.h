#ifndef IOS27_CHAINED_H
#define IOS27_CHAINED_H

#include "ios27/arm64e_auth.h"
#include "ios27/binds.h"
#include <stddef.h>
#include <stdint.h>

#define IOS27_CHAINED_MAX_PATCHES 256u
#define IOS27_CHAINED_MAX_IMPORTS 256u

typedef struct {
    char symbol[IOS27_BIND_SYMBOL_MAX];
    int32_t ordinal;
    int32_t addend; /* signed DYLD_CHAINED_IMPORT_ADDEND, zero for basic imports */
    unsigned weak_import : 1; /* chained import's documented weak bit */
} ios27_chained_import;

typedef struct {
    size_t segment_index;
    uint64_t segment_offset;
    uint64_t raw;
    uint64_t rebase_target;
    uint32_t import_index;
    int8_t addend;
    unsigned is_bind : 1;
    /* Phase 27c (arm64e formats only; zero for PTR_64/PTR_64_OFFSET). */
    unsigned is_auth : 1;
    uint16_t format;       /* DYLD_CHAINED_PTR_* that produced the patch */
    int32_t bind_addend;   /* signed 19-bit arm64e bind addend */
    uint8_t high8;         /* top byte of an unauthenticated arm64e rebase */
    ios27_arm64e_auth_fields auth; /* key/addr-div/diversity when is_auth */
} ios27_chained_patch;

typedef struct {
    size_t import_count;
    size_t count;
    ios27_chained_import imports[IOS27_CHAINED_MAX_IMPORTS];
    ios27_chained_patch patches[IOS27_CHAINED_MAX_PATCHES];
} ios27_chained_plan;

/*
 * Parse LC_DYLD_CHAINED_FIXUPS on a *synthetic*, thin, unencrypted ARM64
 * Mach-O file. Supports unauthenticated DYLD_CHAINED_PTR_64 (2)
 * and DYLD_CHAINED_PTR_64_OFFSET (6), plain 32-bit imports
 * (1) and signed-addend imports (2), including weak imports;
 * uncompressed symbols (0),
 * single-start pages and unauthenticated
 * bind/rebase pointers are supported. Every other layout fails closed.
 *
 * No host code or memory is modified by parsing.
 */
int ios27_chained_parse(const uint8_t *file, size_t size,
                        const ios27_macho_info *info,
                        ios27_chained_plan *out,
                        char *error, size_t error_size);

/*
 * Phase 27c: like ios27_chained_parse, but for arm64e images
 * (cpusubtype CPU_SUBTYPE_ARM64E) using DYLD_CHAINED_PTR_ARM64E (1),
 * DYLD_CHAINED_PTR_ARM64E_USERLAND (9) or DYLD_CHAINED_PTR_ARM64E_USERLAND24
 * (12) with 8-byte strides: plain and authenticated rebases and binds,
 * 19-bit signed bind addends and high8 rebase tags. The arm64 formats and
 * ARM64E_KERNEL/FIRMWARE/SHARED_CACHE are refused in this mode, and
 * ios27_chained_parse continues to refuse every arm64e format.
 */
int ios27_chained_parse_arm64e(const uint8_t *file, size_t size,
                               const ios27_macho_info *info,
                               ios27_chained_plan *out,
                               char *error, size_t error_size);

/* Native executable subset: only internal, unauthenticated data rebases.
 * No imports or bind pointers; duplicate/overlapping and zero-fill targets
 * are refused. Empty/absent chains produce an empty plan. Failure clears it.
 * Call executable_layout as well to validate complete image geometry. */
int ios27_chained_static_plan(const uint8_t *file, size_t size,
                               const ios27_macho_info *info,
                               ios27_chained_plan *out,
                               char *error, size_t error_size);

/*
 * Resolve all imports and relocations before writing a single byte. 'copy'
 * must be a caller-owned COPY of the original file bytes. 'load_base' is
 * the runtime mapping address of the image's lowest segment vmaddr (not a
 * kernel privilege or page mapping operation). No files, VM permissions,
 * executable memory, or device resources are changed by this function.
 */
int ios27_chained_apply(uint8_t *copy, size_t size,
                        const ios27_macho_info *info,
                        const ios27_chained_plan *plan,
                        uint64_t load_base,
                        ios27_bind_resolver resolver, void *context,
                        char *error, size_t error_size);

/*
 * As ios27_chained_apply, but authenticated arm64e patches are signed with
 * signer, using the slot's runtime address (load_base + its image offset)
 * for address diversity. ios27_chained_apply refuses authenticated patches.
 * All-or-nothing: on any failure the copy is unchanged.
 */
int ios27_chained_apply_signed(uint8_t *copy, size_t size,
                               const ios27_macho_info *info,
                               const ios27_chained_plan *plan,
                               uint64_t load_base,
                               ios27_bind_resolver resolver, void *context,
                               ios27_arm64e_signer signer, void *signer_context,
                               char *error, size_t error_size);

/*
 * Phase 27m: walk every chained fixup without the plan's 256-entry limits.
 * Same validation as ios27_chained_parse / _arm64e (arm64e selects the
 * formats), plus DYLD_CHAINED_IMPORT_ADDEND64 import tables. visit receives
 * each decoded patch and the slot's file offset in chain order; nothing is
 * stored. *import_count receives the import table length. At most 2^26
 * fixups. A nonzero visitor return stops the walk with -1. Read-only.
 */
typedef int (*ios27_chained_visit)(void *context, const ios27_chained_patch *patch,
                                   uint64_t slot_file_offset);

int ios27_chained_walk(const uint8_t *file, size_t size, const ios27_macho_info *info,
                       unsigned arm64e, ios27_chained_visit visit, void *context,
                       uint32_t *import_count, char *error, size_t error_size);

/* Bind value for import table index (any import format): 0 with *value
 * (the import's own addend already included), 1 for an absent weak import
 * (bound to 0, no addends), -1 to refuse the whole apply. */
typedef int (*ios27_chained_import_value)(void *context, uint32_t import_index,
                                          uint64_t *value);

/*
 * Uncapped all-or-nothing apply: ios27_chained_walk twice over copy (validate,
 * then write via a staging buffer). Same per-patch rules as
 * ios27_chained_apply_signed; signer may be NULL for unauthenticated images.
 * On any failure copy is unchanged.
 */
int ios27_chained_apply_walk(uint8_t *copy, size_t size, const ios27_macho_info *info,
                             unsigned arm64e, uint64_t load_base,
                             ios27_chained_import_value bind, void *bind_context,
                             ios27_arm64e_signer signer, void *signer_context,
                             size_t *applied, char *error, size_t error_size);

#endif

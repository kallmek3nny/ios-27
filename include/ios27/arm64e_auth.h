#ifndef IOS27_ARM64E_AUTH_H
#define IOS27_ARM64E_AUTH_H

#include "ios27/darwin_branch26.h"
#include <stddef.h>
#include <stdint.h>

/*
 * Phase 27a: arm64e pointer authentication for compiler-produced objects.
 *
 * Scope, deliberately narrow:
 *   - Input is genuine Clang arm64e MH_OBJECT files (CPU_SUBTYPE_ARM64E with
 *     the ptrauth-ABI flag, ABI version 0) using the same SDK-free section
 *     subset as the phase 19d linker.
 *   - ARM64_RELOC_AUTHENTICATED_POINTER (type 11) slots in __DATA sections
 *     are decoded from the object's implicit 64-bit encoding, resolved like
 *     ordinary UNSIGNED pointers, and recorded as signing requests.
 *   - Signing uses the *current process's* hardware keys through the
 *     architectural PACIA/PACIB/PACDA/PACDB instructions. No key material is
 *     read, forged, exported or chosen by this code. Signed pointers are only
 *     valid inside the process that signed them.
 *
 * Not provided: arm64e chained fixups (DYLD_CHAINED_PTR_ARM64E*), the dyld
 * shared cache's authenticated segments, PACGA, C++ vtable/type
 * discrimination policy, Apple's kernel-managed per-process keys, or any
 * claim that Apple-built arm64e binaries run. This is not a sandbox.
 */

#define IOS27_ARM64E_MAX_AUTH 1024u

enum {
    IOS27_ARM64E_KEY_IA = 0,
    IOS27_ARM64E_KEY_IB = 1,
    IOS27_ARM64E_KEY_DA = 2,
    IOS27_ARM64E_KEY_DB = 3
};

typedef struct {
    uint8_t key;               /* IOS27_ARM64E_KEY_* */
    uint8_t address_diversity; /* blend slot address into the modifier */
    uint16_t discriminator;
    int32_t addend;
} ios27_arm64e_auth_fields;

typedef struct {
    size_t offset;    /* image-relative offset of the 8-byte slot */
    uint64_t target;  /* unsigned runtime pointer written by the linker */
    ios27_arm64e_auth_fields auth;
} ios27_arm64e_sign_request;

typedef struct {
    size_t count;
    ios27_arm64e_sign_request requests[IOS27_ARM64E_MAX_AUTH];
} ios27_arm64e_auth_plan;

/*
 * Decode the implicit value Clang/LLVM and ld64 place in an MH_OBJECT slot
 * covered by ARM64_RELOC_AUTHENTICATED_POINTER:
 *   bit 63 = 1 (authenticated), bits 62..51 = 0, bits 50..49 = key,
 *   bit 48 = address diversity, bits 47..32 = discriminator,
 *   bits 31..0 = signed 32-bit addend.
 * Returns 0 and fills out, or -1 for any other bit pattern.
 */
int ios27_arm64e_decode_object_slot(uint64_t implicit,
                                    ios27_arm64e_auth_fields *out);

/* ptrauth_blend_discriminator: low 48 address bits, discriminator in 63..48. */
uint64_t ios27_arm64e_blend(uint64_t address, uint16_t discriminator);

/* Modifier the signer must use for a slot at runtime address slot_address. */
uint64_t ios27_arm64e_modifier(const ios27_arm64e_auth_fields *auth,
                               uint64_t slot_address);

/*
 * Link arm64e objects like ios27_darwin_link_objects (same limits, layout and
 * all-or-nothing guarantees), additionally accepting __DATA,__const and
 * AUTHENTICATED_POINTER relocations. Each authenticated slot is written with
 * its UNSIGNED resolved address and described in plan. Nothing is signed
 * here. On failure output is untouched and plan->count is 0.
 */
int ios27_arm64e_link_objects(const ios27_darwin_link_input *objects,
                              size_t object_count, const char *entry_name,
                              uint8_t *output, size_t output_cap,
                              uintptr_t load_address, size_t page_size,
                              ios27_darwin_link_layout *layout,
                              ios27_arm64e_auth_plan *plan,
                              char *error, size_t error_cap);

/* Signing primitive: return value signed with key under modifier. */
typedef uint64_t (*ios27_arm64e_signer)(uint64_t value, uint64_t modifier,
                                        unsigned key, void *context);

/*
 * Transactionally sign every planned slot in a staged image whose runtime
 * base is load_address. Every slot must be 8-byte aligned, in bounds,
 * distinct, currently hold exactly request.target, and that target must lie
 * inside [load_address, load_address + image_size). Either every slot is
 * signed or the image is left byte-for-byte unchanged.
 */
int ios27_arm64e_sign_image_with(uint8_t *image, size_t image_size,
                                 uintptr_t load_address,
                                 const ios27_arm64e_auth_plan *plan,
                                 ios27_arm64e_signer signer, void *context,
                                 char *error, size_t error_cap);

/* 1 when this process can execute PACIA/PACIB/PACDA/PACDB (Linux AArch64
 * HWCAP_PACA). Always 0 on other architectures. */
int ios27_arm64e_pac_available(void);

/* Hardware signer using this process's keys; fails closed without PAC. */
int ios27_arm64e_sign_image(uint8_t *image, size_t image_size,
                            uintptr_t load_address,
                            const ios27_arm64e_auth_plan *plan,
                            char *error, size_t error_cap);

/* Single hardware signature for tests and diagnostics; 0 without PAC. */
uint64_t ios27_arm64e_hw_sign(uint64_t value, uint64_t modifier, unsigned key);

#endif

#ifndef IOS27_DARWIN_LINK_INTERNAL_H
#define IOS27_DARWIN_LINK_INTERNAL_H

#include "ios27/arm64e_auth.h"

/* CPU_SUBTYPE_ARM64E (2) | CPU_SUBTYPE_PTRAUTH_ABI (bit 31), ABI version 0:
 * exactly what upstream Clang 20 emits for arm64e-apple-* objects. Other
 * ptrauth ABI versions fail closed. */
#define LINK_ARM64E_SUBTYPE_ABI0 0x80000002u

/* Shared phase 19d / phase 27a linker. auth == NULL: arm64 only. */
int ios27_darwin_link_objects_impl(const ios27_darwin_link_input *inputs,
                                   size_t count, const char *entry_name,
                                   uint8_t *output, size_t capacity,
                                   uintptr_t base, size_t page,
                                   ios27_darwin_link_layout *layout,
                                   ios27_arm64e_auth_plan *auth,
                                   char *error, size_t cap);

#endif

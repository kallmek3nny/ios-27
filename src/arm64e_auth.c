#include "ios27/arm64e_auth.h"
#include "darwin_link_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__aarch64__) && defined(__linux__)
#include <sys/auxv.h>
#ifndef HWCAP_PACA
#define HWCAP_PACA (1UL << 30)
#endif
#endif

static int fail(char *error, size_t cap, const char *reason) {
    if (error && cap) snprintf(error, cap, "%s", reason);
    return -1;
}

static uint64_t load64(const uint8_t *p) {
    uint64_t v = 0u;
    for (unsigned i = 0u; i < 8u; ++i) v |= (uint64_t)p[i] << (8u * i);
    return v;
}

static void store64(uint8_t *p, uint64_t v) {
    for (unsigned i = 0u; i < 8u; ++i) p[i] = (uint8_t)(v >> (8u * i));
}

int ios27_arm64e_decode_object_slot(uint64_t implicit,
                                    ios27_arm64e_auth_fields *out) {
    /* bit 63 auth marker; bits 62..51 must be clear. */
    if (!out || !(implicit >> 63u) ||
        ((implicit >> 51u) & UINT64_C(0xfff)) != 0u)
        return -1;
    out->addend = (int32_t)(uint32_t)(implicit & UINT64_C(0xffffffff));
    out->discriminator = (uint16_t)(implicit >> 32u);
    out->address_diversity = (uint8_t)((implicit >> 48u) & 1u);
    out->key = (uint8_t)((implicit >> 49u) & 3u);
    return 0;
}

uint64_t ios27_arm64e_blend(uint64_t address, uint16_t discriminator) {
    return (address & UINT64_C(0x0000ffffffffffff)) |
           ((uint64_t)discriminator << 48u);
}

uint64_t ios27_arm64e_modifier(const ios27_arm64e_auth_fields *auth,
                               uint64_t slot_address) {
    if (!auth) return 0u;
    return auth->address_diversity
               ? ios27_arm64e_blend(slot_address, auth->discriminator)
               : (uint64_t)auth->discriminator;
}

int ios27_arm64e_link_objects(const ios27_darwin_link_input *objects,
                              size_t object_count, const char *entry_name,
                              uint8_t *output, size_t output_cap,
                              uintptr_t load_address, size_t page_size,
                              ios27_darwin_link_layout *layout,
                              ios27_arm64e_auth_plan *plan,
                              char *error, size_t error_cap) {
    if (!plan) return fail(error, error_cap, "arm64e link requires a plan");
    return ios27_darwin_link_objects_impl(objects, object_count, entry_name,
                                          output, output_cap, load_address,
                                          page_size, layout, plan,
                                          error, error_cap);
}

int ios27_arm64e_sign_image_with(uint8_t *image, size_t size,
                                 uintptr_t base,
                                 const ios27_arm64e_auth_plan *plan,
                                 ios27_arm64e_signer signer, void *context,
                                 char *error, size_t cap) {
    uint64_t *signed_values = NULL;
    if (!image || !size || !plan || !signer || !base ||
        plan->count > IOS27_ARM64E_MAX_AUTH ||
        (uint64_t)base > UINT64_MAX - (uint64_t)size)
        return fail(error, cap, "invalid arm64e signing request");
    if (!plan->count) {
        if (error && cap) error[0] = '\0';
        return 0;
    }
    signed_values = calloc(plan->count, sizeof(*signed_values));
    if (!signed_values)
        return fail(error, cap, "arm64e signing allocation failed");
    /* Preflight every slot before the first write. */
    for (size_t i = 0u; i < plan->count; ++i) {
        const ios27_arm64e_sign_request *r = &plan->requests[i];
        uint64_t current;
        if (r->offset > size || size - r->offset < 8u || (r->offset & 7u) ||
            r->auth.key > IOS27_ARM64E_KEY_DB ||
            r->auth.address_diversity > 1u) {
            free(signed_values);
            return fail(error, cap, "arm64e slot bounds, alignment or key invalid");
        }
        for (size_t j = 0u; j < i; ++j) {
            if (plan->requests[j].offset == r->offset) {
                free(signed_values);
                return fail(error, cap, "duplicate arm64e signing slot");
            }
        }
        current = load64(image + r->offset);
        if (current != r->target || r->target < (uint64_t)base ||
            r->target - (uint64_t)base >= size) {
            free(signed_values);
            return fail(error, cap, "arm64e slot does not hold its unsigned image target");
        }
        signed_values[i] = signer(r->target,
                                  ios27_arm64e_modifier(
                                      &r->auth, (uint64_t)base + r->offset),
                                  r->auth.key, context);
    }
    for (size_t i = 0u; i < plan->count; ++i)
        store64(image + plan->requests[i].offset, signed_values[i]);
    free(signed_values);
    if (error && cap) error[0] = '\0';
    return 0;
}

int ios27_arm64e_pac_available(void) {
#if defined(__aarch64__) && defined(__linux__)
    return (getauxval(AT_HWCAP) & HWCAP_PACA) != 0u;
#else
    return 0;
#endif
}

uint64_t ios27_arm64e_hw_sign(uint64_t value, uint64_t modifier, unsigned key) {
#if defined(__aarch64__) && defined(__linux__)
    /* Fixed x16/x17 operands; instruction words are emitted with .inst so
     * the file builds without -march=armv8.3-a. Executing these requires
     * FEAT_PAuth, checked by every caller through pac_available(). */
    register uint64_t x16 __asm__("x16") = value;
    register uint64_t x17 __asm__("x17") = modifier;
    switch (key) {
    case IOS27_ARM64E_KEY_IA:
        __asm__ volatile(".inst 0xdac10230" : "+r"(x16) : "r"(x17)); /* pacia x16, x17 */
        break;
    case IOS27_ARM64E_KEY_IB:
        __asm__ volatile(".inst 0xdac10630" : "+r"(x16) : "r"(x17)); /* pacib x16, x17 */
        break;
    case IOS27_ARM64E_KEY_DA:
        __asm__ volatile(".inst 0xdac10a30" : "+r"(x16) : "r"(x17)); /* pacda x16, x17 */
        break;
    default:
        __asm__ volatile(".inst 0xdac10e30" : "+r"(x16) : "r"(x17)); /* pacdb x16, x17 */
        break;
    }
    return x16;
#else
    (void)value; (void)modifier; (void)key;
    return 0u;
#endif
}

#if defined(__aarch64__) && defined(__linux__)
static uint64_t hardware_signer(uint64_t value, uint64_t modifier,
                                unsigned key, void *context) {
    (void)context;
    return ios27_arm64e_hw_sign(value, modifier, key);
}
#endif

int ios27_arm64e_sign_image(uint8_t *image, size_t size, uintptr_t base,
                            const ios27_arm64e_auth_plan *plan,
                            char *error, size_t cap) {
#if defined(__aarch64__) && defined(__linux__)
    if (!ios27_arm64e_pac_available())
        return fail(error, cap, "FEAT_PAuth (HWCAP_PACA) is not available");
    return ios27_arm64e_sign_image_with(image, size, base, plan,
                                        hardware_signer, NULL, error, cap);
#else
    (void)image; (void)size; (void)base; (void)plan;
    return fail(error, cap, "arm64e signing requires AArch64 Linux with FEAT_PAuth");
#endif
}

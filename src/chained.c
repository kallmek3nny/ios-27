#include "ios27/chained.h"

#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define LC_DYLD_CHAINED_FIXUPS 0x80000034u
#define DYLD_CHAINED_PTR_ARM64E 1u
#define DYLD_CHAINED_PTR_64 2u
#define DYLD_CHAINED_PTR_64_OFFSET 6u
#define DYLD_CHAINED_PTR_ARM64E_USERLAND 9u
#define DYLD_CHAINED_PTR_ARM64E_USERLAND24 12u
#define CPU_SUBTYPE_ARM64E 2u
#define DYLD_CHAINED_IMPORT 1u
#define DYLD_CHAINED_IMPORT_ADDEND 2u
#define DYLD_CHAINED_PTR_START_NONE 0xffffu
#define DYLD_CHAINED_PTR_START_MULTI 0x8000u

static int fail(char *error, size_t cap, const char *why) {
    if (error && cap) (void)snprintf(error, cap, "%s", why);
    return -1;
}
static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}
static uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4u) << 32u);
}
static int fits(uint64_t off, uint64_t length, size_t size) {
    return off <= (uint64_t)size && length <= (uint64_t)size - off;
}
static int plus(uint64_t a, uint64_t b, uint64_t *out) {
    if (b > UINT64_MAX - a) return -1;
    *out = a + b;
    return 0;
}
static int same_segments(const ios27_macho_info *a,
                         const ios27_macho_info *b) {
    if (a->segment_count != b->segment_count ||
        a->segment_count > IOS27_MAX_SEGMENTS) return 0;
    for (size_t i = 0; i < a->segment_count; ++i) {
        const ios27_segment *x = &a->segments[i];
        const ios27_segment *y = &b->segments[i];
        if (x->fileoff != y->fileoff || x->filesize != y->filesize ||
            x->vmaddr != y->vmaddr || x->vmsize != y->vmsize ||
            x->initprot != y->initprot)
            return 0;
    }
    return 1;
}
static int vm_base(const ios27_macho_info *info, uint64_t *out) {
    int found = 0;
    for (size_t i = 0; i < info->segment_count; ++i) {
        const ios27_segment *s = &info->segments[i];
        if (s->filesize && (!found || s->vmaddr < *out)) {
            *out = s->vmaddr;
            found = 1;
        }
    }
    return found ? 0 : -1;
}
static int rebase_inside_image(const ios27_macho_info *info,
                               uint64_t base, uint64_t target) {
    for (size_t i = 0u; i < info->segment_count; ++i) {
        const ios27_segment *s = &info->segments[i];
        if (!strcmp(s->name, "__PAGEZERO") || !s->vmsize ||
            s->vmaddr < base || target < s->vmaddr - base)
            continue;
        if (target - (s->vmaddr - base) < s->vmsize)
            return 1;
    }
    return 0;
}
static int add_signed(uint64_t *value, int64_t addend) {
    uint64_t magnitude;
    if (addend >= 0) {
        magnitude = (uint64_t)addend;
        if (*value > UINT64_MAX - magnitude) return -1;
        *value += magnitude;
    } else {
        magnitude = (uint64_t)(-(addend + 1)) + 1u;
        if (*value < magnitude) return -1;
        *value -= magnitude;
    }
    return 0;
}
static int add_patch(const uint8_t *file, size_t size,
                     const ios27_macho_info *info,
                     uint32_t import_count, ios27_chained_patch *patch,
                     uint64_t *slot_file_offset, size_t seg_index,
                     uint64_t offset, uint64_t base,
                     uint16_t format, char *error, size_t cap,
                     uint32_t *next) {
    const ios27_segment *seg = &info->segments[seg_index];
    uint64_t file_off, raw;
    if (!(seg->maxprot & 2u) || !(seg->initprot & 1u) ||
            (seg->initprot & 4u) ||
        !fits(offset, 8u, (size_t)seg->filesize) ||
        plus(seg->fileoff, offset, &file_off) ||
        !fits(file_off, 8u, size))
        return fail(error, cap, "chain pointer outside writable file-backed segment");
    raw = rd64(file + (size_t)file_off);
    *slot_file_offset = file_off;
    memset(patch, 0, sizeof(*patch));
    patch->raw = raw;
    patch->segment_index = seg_index;
    patch->segment_offset = offset;
    patch->format = format;
    if (format == DYLD_CHAINED_PTR_ARM64E ||
        format == DYLD_CHAINED_PTR_ARM64E_USERLAND ||
        format == DYLD_CHAINED_PTR_ARM64E_USERLAND24) {
        /* dyld fixup-chains.h arm64e layouts; next is an 11-bit 8-byte
         * stride, bit 62 = bind, bit 63 = auth. */
        unsigned wide = format == DYLD_CHAINED_PTR_ARM64E_USERLAND24;
        uint64_t ordinal_mask = wide ? UINT64_C(0xffffff) : UINT64_C(0xffff);
        uint64_t zero_mask = wide ? UINT64_C(0xff000000) : UINT64_C(0xffff0000);
        patch->is_bind = (unsigned)((raw >> 62u) & 1u);
        patch->is_auth = (unsigned)(raw >> 63u);
        *next = (uint32_t)((raw >> 51u) & 0x7ffu);
        if (patch->is_auth) {
            patch->auth.discriminator = (uint16_t)(raw >> 32u);
            patch->auth.address_diversity = (uint8_t)((raw >> 48u) & 1u);
            patch->auth.key = (uint8_t)((raw >> 49u) & 3u);
        }
        if (patch->is_bind) {
            uint64_t ordinal = raw & ordinal_mask;
            if ((raw & zero_mask) || ordinal >= import_count)
                return fail(error, cap, "invalid arm64e chained bind ordinal/zero bits");
            patch->import_index = (uint32_t)ordinal;
            if (!patch->is_auth) {
                uint32_t a19 = (uint32_t)((raw >> 32u) & 0x7ffffu);
                patch->bind_addend = (int32_t)(a19 ^ 0x40000u) - 0x40000;
            }
        } else if (patch->is_auth) {
            patch->rebase_target = raw & UINT64_C(0xffffffff);
            if (!rebase_inside_image(info, base, patch->rebase_target))
                return fail(error, cap, "arm64e auth rebase outside mapped image");
        } else {
            patch->rebase_target = raw & ((UINT64_C(1) << 43u) - 1u);
            patch->high8 = (uint8_t)(raw >> 43u);
            /* ARM64E stores the preferred VM address; USERLAND formats
             * store the runtime offset from the image base. */
            if (format == DYLD_CHAINED_PTR_ARM64E) {
                if (patch->rebase_target < base)
                    return fail(error, cap, "arm64e rebase target precedes preferred base");
                patch->rebase_target -= base;
            }
            if (!rebase_inside_image(info, base, patch->rebase_target))
                return fail(error, cap, "arm64e rebase outside mapped image");
        }
        return 0;
    }
    patch->is_bind = (unsigned)(raw >> 63u);
    *next = (uint32_t)((raw >> 51u) & 0xfffu);
    if (patch->is_bind) {
        uint32_t ordinal = (uint32_t)(raw & 0xffffffu);
        uint8_t addend = (uint8_t)((raw >> 24u) & 0xffu);
        if (((raw >> 32u) & 0x7ffffu) != 0u ||
            ordinal >= import_count)
            return fail(error, cap, "invalid chained bind ordinal/reserved bits");
        patch->import_index = ordinal;
        patch->addend = (int8_t)addend;
    } else {
        /* Only a 36-bit image offset; high8/tagged addresses are not handled. */
        if (((raw >> 36u) & 0x7fffu) != 0u)
            return fail(error, cap, "unsupported tagged/reserved rebase bits");
        patch->rebase_target = raw & ((UINT64_C(1) << 36u) - 1u);
        /* PTR_64 stores the preferred VM address; PTR_64_OFFSET stores
         * an offset from the image's lowest file-backed segment. */
        if (format == DYLD_CHAINED_PTR_64) {
            if (patch->rebase_target < base)
                return fail(error, cap, "PTR_64 target precedes preferred base");
            patch->rebase_target -= base;
        }
        if (!rebase_inside_image(info, base, patch->rebase_target))
            return fail(error, cap, "chained rebase outside mapped image");
    }
    return 0;
}

static int chained_parse_impl(const uint8_t *file, size_t size,
                              const ios27_macho_info *info,
                              ios27_chained_plan *out,
                              unsigned arm64e, ios27_chained_visit visit, void *context,
                              uint32_t *import_count_out, char *error, size_t cap);

int ios27_chained_walk(const uint8_t *file, size_t size, const ios27_macho_info *info,
                       unsigned arm64e, ios27_chained_visit visit, void *context,
                       uint32_t *import_count, char *error, size_t cap) {
    if (!visit) return fail(error, cap, "chained walk requires a visitor");
    return chained_parse_impl(file, size, info, NULL, arm64e, visit, context,
                              import_count, error, cap);
}

int ios27_chained_parse(const uint8_t *file, size_t size,
                        const ios27_macho_info *info,
                        ios27_chained_plan *out,
                        char *error, size_t cap) {
    return chained_parse_impl(file, size, info, out, 0u, NULL, NULL, NULL, error, cap);
}

int ios27_chained_parse_arm64e(const uint8_t *file, size_t size,
                               const ios27_macho_info *info,
                               ios27_chained_plan *out,
                               char *error, size_t cap) {
    int rc = chained_parse_impl(file, size, info, out, 1u, NULL, NULL, NULL, error, cap);
    if (rc && out) memset(out, 0, sizeof(*out));
    return rc;
}

static int chained_parse_impl(const uint8_t *file, size_t size,
                              const ios27_macho_info *info,
                              ios27_chained_plan *out,
                              unsigned arm64e, ios27_chained_visit visit, void *context,
                              uint32_t *import_count_out, char *error, size_t cap) {
    size_t visited = 0u;
    ios27_macho_info verified;
    uint32_t dataoff = 0u, datasize = 0u;
    uint32_t starts_off, imports_off, symbols_off, imports_count;
    uint32_t import_format, symbol_format, seg_count;
    uint32_t import_stride;
    size_t cursor, cmd_end;
    unsigned seen = 0u;
    const uint8_t *payload;
    uint64_t base;

    if (!file || !info || (!out && !visit))
        return fail(error, cap, "null chained input");
    if (out) memset(out, 0, sizeof(*out));
    if (import_count_out) *import_count_out = 0u;
    if (ios27_macho_parse(file, size, &verified, error, cap))
        return -1;
    if (verified.encrypted || !same_segments(&verified, info) ||
        vm_base(&verified, &base))
        return fail(error, cap, "encrypted/invalid/mismatched image");
    if (arm64e && (verified.cpusubtype & 0xffu) != CPU_SUBTYPE_ARM64E)
        return fail(error, cap, "arm64e chained parse requires an arm64e image");
    cursor = 32u;
    cmd_end = cursor + (size_t)rd32(file + 20u);
    for (uint32_t i = 0u; i < rd32(file + 16u); ++i) {
        uint32_t cmd = rd32(file + cursor);
        uint32_t cmdsize = rd32(file + cursor + 4u);
        if (cmd == LC_DYLD_CHAINED_FIXUPS) {
            if (seen++ || cmdsize < 16u)
                return fail(error, cap, "duplicate/truncated chained command");
            dataoff = rd32(file + cursor + 8u);
            datasize = rd32(file + cursor + 12u);
        }
        cursor += cmdsize;
        if (cursor > cmd_end)
            return fail(error, cap, "invalid command range");
    }
    if (seen != 1u || datasize < 28u || !fits(dataoff, datasize, size))
        return fail(error, cap, "missing/truncated chained payload");
    payload = file + dataoff;
    if (rd32(payload) != 0u)
        return fail(error, cap, "unsupported chained fixups version");
    starts_off = rd32(payload + 4u);
    imports_off = rd32(payload + 8u);
    symbols_off = rd32(payload + 12u);
    imports_count = rd32(payload + 16u);
    import_format = rd32(payload + 20u);
    symbol_format = rd32(payload + 24u);
    import_stride = import_format == DYLD_CHAINED_IMPORT ? 4u :
                    import_format == DYLD_CHAINED_IMPORT_ADDEND ? 8u : 0u;
    if (import_format == 3u && !out) import_stride = 16u; /* ADDEND64: walk only */
    if (!import_stride || symbol_format != 0u ||
        (out && imports_count > IOS27_CHAINED_MAX_IMPORTS) ||
        !fits(starts_off, 4u, datasize) ||
        !fits(imports_off, (uint64_t)imports_count * import_stride, datasize) ||
        symbols_off > datasize ||
        (imports_count && symbols_off == datasize))
        return fail(error, cap, "unsupported or invalid chained header");
    if (import_count_out) *import_count_out = imports_count;
    if (out) out->import_count = imports_count;
    for (uint32_t i = 0u; out && i < imports_count; ++i) {
        uint32_t bits = rd32(payload + imports_off + (size_t)i * import_stride);
        uint32_t name_off = bits >> 9u;
        uint32_t name_start;
        size_t max_length, length;
        ios27_chained_import *entry = &out->imports[i];
        int32_t ordinal = (int32_t)(int8_t)(uint8_t)bits;
        if (ordinal < -3 || name_off > UINT32_MAX - symbols_off)
            return fail(error, cap, "unsupported chained import flags/ordinal");
        name_start = symbols_off + name_off;
        if (name_start >= datasize)
            return fail(error, cap, "import symbol offset outside pool");
        max_length = (size_t)(datasize - name_start);
        length = 0u;
        while (length < max_length && payload[name_start + length] != 0u)
            ++length;
        if (!length || length == max_length || length >= sizeof(entry->symbol))
            return fail(error, cap, "unterminated/oversized chained symbol");
        memcpy(entry->symbol, payload + name_start, length);
        entry->ordinal = ordinal;
        entry->weak_import = (bits & 0x100u) != 0u;
        if (import_stride == 8u)
            entry->addend = (int32_t)rd32(payload + imports_off + (size_t)i * 8u + 4u);
    }
    seg_count = rd32(payload + starts_off);
    if (seg_count != verified.segment_count ||
        !fits(starts_off, 4u + (uint64_t)seg_count * 4u, datasize))
        return fail(error, cap, "chained starts/segment count mismatch");
    for (uint32_t i = 0u; i < seg_count; ++i) {
        uint32_t rel = rd32(payload + starts_off + 4u + (size_t)i * 4u);
        const uint8_t *segdata;
        const ios27_segment *seg = &verified.segments[i];
        uint64_t soff;
        uint32_t segsize;
        uint16_t pagesize, format, pagecount;
        if (!rel) continue;
        if (plus(starts_off, rel, &soff) ||
            !fits(soff, 22u, datasize))
            return fail(error, cap, "chained segment info out of range");
        segdata = payload + (size_t)soff;
        segsize = rd32(segdata);
        pagesize = rd16(segdata + 4u);
        format = rd16(segdata + 6u);
        pagecount = rd16(segdata + 20u);
        if ((arm64e ? (format != DYLD_CHAINED_PTR_ARM64E &&
                       format != DYLD_CHAINED_PTR_ARM64E_USERLAND &&
                       format != DYLD_CHAINED_PTR_ARM64E_USERLAND24)
                    : (format != DYLD_CHAINED_PTR_64_OFFSET &&
                       format != DYLD_CHAINED_PTR_64)) ||
            (pagesize != 4096u && pagesize != 16384u) ||
            pagecount > 4096u ||
            (uint64_t)pagecount > seg->vmsize / pagesize +
                                  (seg->vmsize % pagesize != 0u) ||
            segsize < 22u + (uint32_t)pagecount * 2u ||
            !fits(soff, segsize, datasize) ||
            seg->vmaddr < base ||
            rd64(segdata + 8u) != seg->vmaddr - base)
            return fail(error, cap, "unsupported chained pointer format/page/segment");
        for (uint32_t page = 0u; page < pagecount; ++page) {
            uint16_t start = rd16(segdata + 22u + page * 2u);
            uint64_t pageoff;
            uint32_t chainoff, next;
            if (start == DYLD_CHAINED_PTR_START_NONE) continue;
            if ((start & DYLD_CHAINED_PTR_START_MULTI) ||
                start > (uint32_t)pagesize - 8u ||
                (start & 3u))
                return fail(error, cap, "unsupported chained page start");
            pageoff = (uint64_t)page * pagesize;
            chainoff = start;
            /* Monotonically increasing next strides (4 bytes for PTR_64,
             * 8 for arm64e) bound each walk to one page. */
            {
                uint32_t stride = arm64e ? 8u : 4u;
                if (arm64e && (start & 7u))
                    return fail(error, cap, "unsupported chained page start");
                for (uint32_t steps = 0u; steps < (uint32_t)pagesize / 4u; ++steps) {
                    uint64_t off, slot;
                    ios27_chained_patch patch;
                    if (out && out->count >= IOS27_CHAINED_MAX_PATCHES)
                        return fail(error, cap, "too many chained relocations");
                    if (plus(pageoff, chainoff, &off) ||
                        add_patch(file, size, &verified, imports_count, &patch, &slot, i, off,
                                  base, format, error, cap, &next))
                        return -1;
                    if (out) {
                        out->patches[out->count++] = patch;
                    } else {
                        if (++visited > (size_t)1 << 26)
                            return fail(error, cap, "chained walk fixup limit exceeded");
                        if (visit(context, &patch, slot))
                            return fail(error, cap, "chained walk stopped by its visitor");
                    }
                    if (!next) break;
                    if (next > ((uint32_t)pagesize - 8u - chainoff) / stride)
                        return fail(error, cap, "chained next escapes page");
                    chainoff += next * stride;
                }
            }
            if (out && out->count > IOS27_CHAINED_MAX_PATCHES)
                return fail(error, cap, "too many chained pointers");
        }
    }
    if (error && cap) error[0] = '\0';
    return 0;
}

int ios27_chained_static_plan(const uint8_t *file, size_t size,
                               const ios27_macho_info *info,
                               ios27_chained_plan *out, char *error, size_t cap) {
    ios27_macho_info verified;
    size_t cursor = 32u;
    unsigned commands = 0u, actual = 0u;
    if (!out) return fail(error, cap, "null static rebase plan");
    memset(out, 0, sizeof(*out));
    if (!file || !info || ios27_macho_parse(file, size, &verified, error, cap) ||
        memcmp(info, &verified, sizeof(verified)))
        return fail(error, cap, "invalid static rebase image/metadata");
    for (uint32_t i = 0; i < rd32(file + 16u); ++i) {
        const uint8_t *cmd = file + cursor;
        if (rd32(cmd) == LC_DYLD_CHAINED_FIXUPS) {
            uint32_t offset, length, starts, count;
            if (commands++ || rd32(cmd + 4u) != 16u) goto invalid;
            offset = rd32(cmd + 8u); length = rd32(cmd + 12u);
            if (length < 28u ||
                !fits(offset, length, size)) goto invalid;
            const uint8_t *p = file + offset;
            starts = rd32(p + 4u);
            if (rd32(p) || rd32(p + 16u) || rd32(p + 20u) > 3u || rd32(p + 24u) ||
                starts < 28u || starts > length ||
                rd32(p + 8u) < 28u || rd32(p + 8u) > length ||
                rd32(p + 12u) < 28u || rd32(p + 12u) > length) goto invalid;
            if (starts == length) { cursor += rd32(cmd + 4u); continue; }
            if (!fits(starts, 4u, length)) goto invalid;
            count = rd32(p + starts);
            if (count > IOS27_MAX_SEGMENTS || !fits(starts + 4u, (uint64_t)count * 4u, length)) goto invalid;
            for (uint32_t j = 0; j < count; ++j)
                actual |= rd32(p + starts + 4u + (size_t)j * 4u) != 0u;
        }
        cursor += rd32(cmd + 4u);
    }
    if (!actual) {
        if (error && cap) error[0] = '\0';
        return 0;
    }
    if (ios27_chained_parse(file, size, info, out, error, cap)) goto invalid;
    if (out->import_count) goto invalid;
    for (size_t i = 0; i < out->count; ++i) {
        const ios27_chained_patch *p = &out->patches[i];
        const ios27_segment *s = &info->segments[p->segment_index];
        uint64_t address;
        if (plus(s->vmaddr, p->segment_offset, &address) || address > UINT64_MAX - 8u) goto invalid;
        if (p->is_bind || !(s->initprot & 2u)) goto invalid;
        for (size_t j = 0; j < i; ++j) {
            const ios27_chained_patch *q = &out->patches[j];
            if (p->segment_index == q->segment_index &&
                p->segment_offset < q->segment_offset + 8u &&
                q->segment_offset < p->segment_offset + 8u) goto invalid;
        }
        cursor = 32u;
        for (uint32_t j = 0; j < rd32(file + 16u); ++j) {
            const uint8_t *cmd = file + cursor;
            if (rd32(cmd) == 0x19u) {
                if (rd32(cmd + 4u) < 72u || rd32(cmd + 64u) > (rd32(cmd + 4u) - 72u) / 80u) goto invalid;
                for (uint32_t k = 0; k < rd32(cmd + 64u); ++k) {
                    const uint8_t *section = cmd + 72u + (size_t)k * 80u;
                    uint64_t start = rd64(section + 32u), length = rd64(section + 40u);
                    if (start > UINT64_MAX - length) goto invalid;
                    if ((rd32(section + 64u) & 255u) == 1u && length &&
                        address < start + length && start < address + 8u) goto invalid;
                }
            }
            cursor += rd32(cmd + 4u);
        }
    }
    if (error && cap) error[0] = '\0';
    return 0;
invalid:
    memset(out, 0, sizeof(*out));
    return fail(error, cap, "unsupported or invalid static chained rebases");
}

static int chained_apply_impl(uint8_t *copy, size_t size,
                              const ios27_macho_info *info,
                              const ios27_chained_plan *plan,
                              uint64_t load_base,
                              ios27_bind_resolver resolver, void *context,
                              ios27_arm64e_signer signer, void *signer_context,
                              char *error, size_t cap);

int ios27_chained_apply(uint8_t *copy, size_t size,
                        const ios27_macho_info *info,
                        const ios27_chained_plan *plan,
                        uint64_t load_base,
                        ios27_bind_resolver resolver, void *context,
                        char *error, size_t cap) {
    return chained_apply_impl(copy, size, info, plan, load_base, resolver,
                              context, NULL, NULL, error, cap);
}

int ios27_chained_apply_signed(uint8_t *copy, size_t size,
                               const ios27_macho_info *info,
                               const ios27_chained_plan *plan,
                               uint64_t load_base,
                               ios27_bind_resolver resolver, void *context,
                               ios27_arm64e_signer signer, void *signer_context,
                               char *error, size_t cap) {
    if (!signer) return fail(error, cap, "arm64e chained apply requires a signer");
    return chained_apply_impl(copy, size, info, plan, load_base, resolver,
                              context, signer, signer_context, error, cap);
}

/* Value for one decoded patch, shared by the plan and walk appliers.
 * bind() returns 0 with *value, 1 for an absent weak import (bound to 0,
 * no addends), -1 to refuse. */
typedef int (*bind_value_fn)(void *context, const ios27_chained_patch *patch,
                             uint64_t *value);

static int patch_value(const uint8_t *copy, size_t size, const ios27_macho_info *info,
                       const ios27_macho_info *verified, uint64_t base,
                       const ios27_chained_patch *patch, uint64_t load_base,
                       bind_value_fn bind, void *bind_context,
                       ios27_arm64e_signer signer, void *signer_context,
                       uint64_t *file_offset, uint64_t *out, char *error, size_t cap) {
    const ios27_segment *seg;
    uint64_t off, value;
    if (patch->segment_index >= info->segment_count)
        return fail(error, cap, "invalid chained patch segment");
    seg = &info->segments[patch->segment_index];
    if (!(seg->initprot & 2u) || (seg->initprot & 4u) ||
        !fits(patch->segment_offset, 8u, (size_t)seg->filesize) ||
        plus(seg->fileoff, patch->segment_offset, &off) ||
        !fits(off, 8u, size) ||
        rd64(copy + (size_t)off) != patch->raw)
        return fail(error, cap, "chained patch outside original writable data");
    if (patch->is_bind) {
        int r = bind(bind_context, patch, &value);
        if (r < 0) {
            if (error && cap && error[0]) return -1; /* the binder explained why */
            return fail(error, cap, "unresolved chained import");
        }
        if (r == 1) {
            value = 0u; /* absent weak symbols never receive addends */
        } else if (add_signed(&value, patch->addend) ||
                   add_signed(&value, patch->bind_addend)) {
            return fail(error, cap, "chained bind addend overflow/underflow");
        }
    } else {
        if (!rebase_inside_image(verified, base, patch->rebase_target) ||
            plus(load_base, patch->rebase_target, &value))
            return fail(error, cap, "chained rebase outside image/overflow");
        if (patch->high8) {
            if (value >> 56u)
                return fail(error, cap, "tagged arm64e rebase overflows top byte");
            value |= (uint64_t)patch->high8 << 56u;
        }
    }
    if (patch->is_auth) {
        uint64_t slot;
        if (!signer)
            return fail(error, cap, "authenticated chained pointer requires a PAC signer");
        if (seg->vmaddr < base ||
            plus(load_base, seg->vmaddr - base, &slot) ||
            plus(slot, patch->segment_offset, &slot))
            return fail(error, cap, "authenticated chained slot address overflow");
        /* A missing weak authenticated import stays an unsigned NULL. */
        if (value)
            value = signer(value, ios27_arm64e_modifier(&patch->auth, slot),
                           patch->auth.key, signer_context);
    }
    *file_offset = off;
    *out = value;
    return 0;
}

typedef struct {
    const ios27_chained_plan *plan;
    ios27_bind_resolver resolver;
    void *context;
} plan_binder;

/* The plan applier's bind rule: import table entry plus its own addend. */
static int plan_bind(void *opaque, const ios27_chained_patch *patch, uint64_t *value) {
    const plan_binder *b = opaque;
    const ios27_chained_import *imp;
    if (patch->import_index >= b->plan->import_count || !b->resolver) return -1;
    imp = &b->plan->imports[patch->import_index];
    if (imp->ordinal < -3 || !imp->symbol[0] ||
        !memchr(imp->symbol, '\0', sizeof(imp->symbol)))
        return -1;
    if (b->resolver(b->context, imp->symbol, imp->ordinal, value))
        return imp->weak_import ? 1 : -1;
    return add_signed(value, imp->addend) ? -1 : 0;
}

static int chained_apply_impl(uint8_t *copy, size_t size,
                              const ios27_macho_info *info,
                              const ios27_chained_plan *plan,
                              uint64_t load_base,
                              ios27_bind_resolver resolver, void *context,
                              ios27_arm64e_signer signer, void *signer_context,
                              char *error, size_t cap) {
    struct staged_patch { size_t offset; uint64_t value; } staged[IOS27_CHAINED_MAX_PATCHES];
    ios27_macho_info verified;
    uint64_t base;
    if (!copy || !info || !plan ||
        plan->count > IOS27_CHAINED_MAX_PATCHES ||
        plan->import_count > IOS27_CHAINED_MAX_IMPORTS)
        return fail(error, cap, "invalid chained apply arguments");
    if (ios27_macho_parse(copy, size, &verified, error, cap) ||
        verified.encrypted || !same_segments(info, &verified) ||
        vm_base(&verified, &base))
        return fail(error, cap, "chained application image changed");
    for (size_t i = 0u; i < plan->count; ++i) {
        uint64_t off, value;
        plan_binder binder = {plan, resolver, context};
        if (error && cap) error[0] = '\0';
        if (patch_value(copy, size, info, &verified, base, &plan->patches[i], load_base,
                        plan_bind, &binder, signer, signer_context, &off, &value, error, cap))
            return -1;
        staged[i].offset = (size_t)off;
        staged[i].value = value;
        for (size_t j = 0u; j < i; ++j) {
            if (staged[j].offset < staged[i].offset + 8u &&
                staged[i].offset < staged[j].offset + 8u)
                return fail(error, cap, "overlapping chained patches");
        }
    }
    /* No partial modifications on validation or resolution failures. */
    for (size_t i = 0u; i < plan->count; ++i)
        for (unsigned byte = 0u; byte < 8u; ++byte)
            copy[staged[i].offset + byte] =
                (uint8_t)(staged[i].value >> (8u * byte));
    if (error && cap) error[0] = '\0';
    return 0;
}

/* ---- phase 27m: uncapped two-pass apply over the chain walk ------------- */

typedef struct {
    const uint8_t *copy;   /* pristine bytes: chain links and raw checks */
    uint8_t *target;       /* pass 2 writes here */
    size_t size;
    const ios27_macho_info *info;
    ios27_macho_info verified;
    uint64_t base, load_base;
    ios27_chained_import_value bind;
    void *bind_context;
    ios27_arm64e_signer signer;
    void *signer_context;
    unsigned write;
    size_t applied;
    char *error;
    size_t cap;
} walk_apply;

typedef struct {
    ios27_chained_import_value bind;
    void *context;
} walk_binder;

static int walk_bind(void *opaque, const ios27_chained_patch *patch, uint64_t *value) {
    const walk_binder *b = opaque;
    return b->bind(b->context, patch->import_index, value);
}

static int walk_apply_visit(void *opaque, const ios27_chained_patch *patch, uint64_t slot) {
    walk_apply *w = opaque;
    walk_binder binder = {w->bind, w->bind_context};
    uint64_t off, value;
    (void)slot;
    if (w->error && w->cap) w->error[0] = '\0';
    if (patch_value(w->copy, w->size, w->info, &w->verified, w->base, patch, w->load_base,
                    walk_bind, &binder, w->signer, w->signer_context, &off, &value,
                    w->error, w->cap))
        return -1;
    if (w->write)
        for (unsigned byte = 0u; byte < 8u; ++byte)
            w->target[off + byte] = (uint8_t)(value >> (8u * byte));
    ++w->applied;
    return 0;
}

int ios27_chained_apply_walk(uint8_t *copy, size_t size, const ios27_macho_info *info,
                             unsigned arm64e, uint64_t load_base,
                             ios27_chained_import_value bind, void *bind_context,
                             ios27_arm64e_signer signer, void *signer_context,
                             size_t *applied, char *error, size_t cap) {
    /* Pass 1 validates every patch and value without writing. Pass 2 walks
     * the same pristine bytes again and writes into a staging copy, so a
     * written slot is never re-read as a chain link; the caller's buffer
     * changes only once both passes have succeeded. */
    static walk_apply w;
    uint8_t *staging;
    uint32_t imports;
    if (applied) *applied = 0u;
    if (!copy || !info || !bind) return fail(error, cap, "invalid chained walk apply arguments");
    memset(&w, 0, sizeof(w));
    if (ios27_macho_parse(copy, size, &w.verified, error, cap) || w.verified.encrypted ||
        !same_segments(info, &w.verified) || vm_base(&w.verified, &w.base))
        return fail(error, cap, "chained application image changed");
    w.copy = copy; w.size = size; w.info = info; w.load_base = load_base;
    w.bind = bind; w.bind_context = bind_context;
    w.signer = signer; w.signer_context = signer_context;
    w.error = error; w.cap = cap;
    if (ios27_chained_walk(copy, size, info, arm64e, walk_apply_visit, &w, &imports, error, cap))
        return -1;
    staging = malloc(size);
    if (!staging) return fail(error, cap, "out of memory");
    memcpy(staging, copy, size);
    w.target = staging;
    w.write = 1u;
    w.applied = 0u;
    if (ios27_chained_walk(copy, size, info, arm64e, walk_apply_visit, &w, &imports,
                           error, cap)) {
        free(staging);
        return -1; /* a deterministic pass 1 succeeded; fail closed anyway */
    }
    memcpy(copy, staging, size);
    free(staging);
    if (applied) *applied = w.applied;
    if (error && cap) error[0] = '\0';
    return 0;
}

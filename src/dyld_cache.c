#include "ios27/dyld_cache.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* dyld_cache_header field offsets (dyld cache_format.h, dyld 1100+). */
#define H_MAPPING_OFFSET 0x10u
#define H_MAPPING_COUNT 0x14u
#define H_UUID 0x58u
#define H_PATCH_ADDRESS 0x98u
#define H_PATCH_SIZE 0xa0u
#define H_PLATFORM 0xd8u
#define H_FORMAT 0xdcu
#define H_REGION_START 0xe0u
#define H_REGION_SIZE 0xe8u
#define H_MAX_SLIDE 0xf0u
#define H_SLIDE_OFFSET 0x138u
#define H_SLIDE_COUNT 0x13cu
#define H_SUB_OFFSET 0x188u
#define H_SUB_COUNT 0x18cu
#define H_IMAGES_OFFSET 0x1c0u
#define H_IMAGES_COUNT 0x1c4u
#define H_MIN_SIZE 0x1c8u

#define MAPPING_BYTES 32u
#define SLIDE_MAPPING_BYTES 56u
#define SUBCACHE_BYTES 56u
#define IMAGE_BYTES 32u
#define MACH_HEADER_BYTES 32u
#define PART_MAX_MAPPINGS 64u
#define PATH_MAX_BYTES 4096u
#define MAX_PATCH_POOL_BYTES (128u * 1024u * 1024u)

#define V2_NO_REBASE 0x4000u
#define V2_EXTRA 0x8000u
#define V2_END 0x8000u
#define V2_INDEX 0x3fffu
#define V35_NO_REBASE 0xffffu

static const char MAGIC_ARM64[16] = "dyld_v1   arm64";
static const char MAGIC_ARM64E[16] = "dyld_v1  arm64e";

static int fail(char *error, size_t cap, const char *reason) {
    if (error && cap) snprintf(error, cap, "%s", reason);
    return -1;
}
static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8u));
}
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}
static uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4u) << 32u);
}
static void wr64(uint8_t *p, uint64_t v) {
    for (unsigned i = 0u; i < 8u; ++i) p[i] = (uint8_t)(v >> (8u * i));
}
/* [offset, offset + bytes) lies inside [0, limit). */
static int span(uint64_t offset, uint64_t bytes, uint64_t limit) {
    return offset <= limit && bytes <= limit - offset;
}

static int header_kind(const uint8_t *p, size_t size, unsigned *arm64e) {
    uint32_t header_size;
    if (!p || size < H_MIN_SIZE) return -1;
    if (!memcmp(p, MAGIC_ARM64, 16u)) *arm64e = 0u;
    else if (!memcmp(p, MAGIC_ARM64E, 16u)) *arm64e = 1u;
    else return -1;
    header_size = rd32(p + H_MAPPING_OFFSET);
    return header_size >= H_MIN_SIZE && header_size <= size ? 0 : -1;
}

/* Read one part's mappings and its mirrored slide table. */
static int read_part(const uint8_t *p, size_t size, uint32_t part,
                     uint64_t expected_base, ios27_cache_info *out,
                     char *error, size_t cap) {
    uint32_t offset = rd32(p + H_MAPPING_OFFSET);
    uint32_t count = rd32(p + H_MAPPING_COUNT);
    uint32_t slide_offset = rd32(p + H_SLIDE_OFFSET);
    uint32_t slide_count = rd32(p + H_SLIDE_COUNT);
    if (!count || count > PART_MAX_MAPPINGS ||
        !span(offset, (uint64_t)count * MAPPING_BYTES, size))
        return fail(error, cap, "invalid cache mapping table");
    if (count > IOS27_CACHE_MAX_MAPPINGS - out->mapping_count)
        return fail(error, cap, "too many cache mappings");
    if (slide_count != 0u && slide_count != count)
        return fail(error, cap, "slide mapping count mismatch");
    if (slide_count &&
        !span(slide_offset, (uint64_t)slide_count * SLIDE_MAPPING_BYTES, size))
        return fail(error, cap, "slide mapping table out of bounds");
    for (uint32_t i = 0u; i < count; ++i) {
        const uint8_t *row = p + offset + (size_t)i * MAPPING_BYTES;
        ios27_cache_mapping *m = &out->mappings[out->mapping_count];
        memset(m, 0, sizeof(*m));
        m->address = rd64(row);
        m->size = rd64(row + 8u);
        m->file_offset = rd64(row + 16u);
        m->max_prot = rd32(row + 24u);
        m->init_prot = rd32(row + 28u);
        m->part = part;
        if (!m->size || m->max_prot > 7u || (m->init_prot & ~m->max_prot) ||
            !span(m->file_offset, m->size, size))
            return fail(error, cap, "invalid cache mapping");
        if (m->address < out->shared_region_start ||
            !span(m->address - out->shared_region_start, m->size,
                  out->shared_region_size))
            return fail(error, cap, "cache mapping outside shared region");
        if (i == 0u && (m->address != expected_base || m->file_offset != 0u))
            return fail(error, cap, "cache part base mismatch");
        if (slide_count) {
            const uint8_t *s = p + slide_offset + (size_t)i * SLIDE_MAPPING_BYTES;
            if (rd64(s) != m->address || rd64(s + 8u) != m->size ||
                rd64(s + 16u) != m->file_offset ||
                rd32(s + 48u) != m->max_prot || rd32(s + 52u) != m->init_prot)
                return fail(error, cap, "slide mapping geometry mismatch");
            m->slide_offset = rd64(s + 24u);
            m->slide_size = rd64(s + 32u);
            m->flags = rd64(s + 40u);
            if (m->slide_size) {
                if (m->slide_size < 4u ||
                    !span(m->slide_offset, m->slide_size, size))
                    return fail(error, cap, "slide info out of bounds");
                m->slide_version = rd32(p + m->slide_offset);
                if (m->slide_version != 2u && m->slide_version != 3u &&
                    m->slide_version != 5u)
                    return fail(error, cap, "unsupported slide info version");
                if ((m->slide_version == 2u) == (out->arm64e != 0u))
                    return fail(error, cap, "slide info version does not match cache arch");
            } else if (m->slide_offset) {
                return fail(error, cap, "slide info offset without size");
            }
        }
        ++out->mapping_count;
    }
    return 0;
}

static int valid_suffix(const uint8_t *s) {
    size_t n = 0u;
    if (s[0] != '.') return 0;
    for (n = 1u; n < IOS27_CACHE_SUFFIX_MAX && s[n]; ++n) {
        uint8_t c = s[n];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return 0;
    }
    return n > 1u && n < IOS27_CACHE_SUFFIX_MAX;
}

static int cmp_path(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

int ios27_cache_parse_main(const uint8_t *p, size_t size,
                           ios27_cache_info *out, char *error, size_t cap) {
    unsigned arm64e = 0u;
    uint32_t sub_offset, sub_count, fmt;
    const char **paths = NULL;
    if (!out) return fail(error, cap, "invalid cache info output");
    memset(out, 0, sizeof(*out));
    if (header_kind(p, size, &arm64e))
        return fail(error, cap, "not a modern arm64/arm64e dyld cache header");
    out->arm64e = arm64e;
    memcpy(out->uuid, p + H_UUID, 16u);
    out->platform = rd32(p + H_PLATFORM);
    fmt = rd32(p + H_FORMAT);
    out->format_version = fmt & 0xffu;
    out->simulator = (fmt >> 9u) & 1u;
    out->shared_region_start = rd64(p + H_REGION_START);
    out->shared_region_size = rd64(p + H_REGION_SIZE);
    out->max_slide = rd64(p + H_MAX_SLIDE);
    if (!out->shared_region_size ||
        out->shared_region_start > UINT64_MAX - out->shared_region_size ||
        out->max_slide > out->shared_region_start)
        goto bad_region;
    sub_offset = rd32(p + H_SUB_OFFSET);
    sub_count = rd32(p + H_SUB_COUNT);
    if (sub_count >= IOS27_CACHE_MAX_PARTS ||
        (sub_count &&
         !span(sub_offset, (uint64_t)sub_count * SUBCACHE_BYTES, size))) {
        memset(out, 0, sizeof(*out));
        return fail(error, cap, "invalid subcache table");
    }
    out->part_count = 1u + sub_count;
    memcpy(out->part_uuid[0], out->uuid, 16u);
    for (uint32_t i = 0u; i < sub_count; ++i) {
        const uint8_t *e = p + sub_offset + (size_t)i * SUBCACHE_BYTES;
        uint64_t vm = rd64(e + 16u);
        if (!valid_suffix(e + 24u) || !vm || vm >= out->shared_region_size) {
            memset(out, 0, sizeof(*out));
            return fail(error, cap, "invalid subcache entry");
        }
        for (uint32_t j = 0u; j < i; ++j) {
            if (!strcmp(out->suffix[j + 1u], (const char *)e + 24u)) {
                memset(out, 0, sizeof(*out));
                return fail(error, cap, "duplicate subcache suffix");
            }
        }
        memcpy(out->part_uuid[i + 1u], e, 16u);
        out->part_vm_offset[i + 1u] = vm;
        memcpy(out->suffix[i + 1u], e + 24u, IOS27_CACHE_SUFFIX_MAX);
    }
    if (read_part(p, size, 0u, out->shared_region_start, out, error, cap)) {
        memset(out, 0, sizeof(*out));
        return -1;
    }
    out->images_offset = rd32(p + H_IMAGES_OFFSET);
    out->images_count = rd32(p + H_IMAGES_COUNT);
    if (!out->images_count || out->images_count > IOS27_CACHE_MAX_IMAGES ||
        !span(out->images_offset, (uint64_t)out->images_count * IMAGE_BYTES,
              size)) {
        memset(out, 0, sizeof(*out));
        return fail(error, cap, "invalid cache image table");
    }
    paths = calloc(out->images_count, sizeof(*paths));
    if (!paths) {
        memset(out, 0, sizeof(*out));
        return fail(error, cap, "cache image allocation failed");
    }
    for (uint32_t i = 0u; i < out->images_count; ++i) {
        const uint8_t *row = p + out->images_offset + (size_t)i * IMAGE_BYTES;
        uint32_t path = rd32(row + 24u);
        size_t limit = size - path < PATH_MAX_BYTES ? size - path : PATH_MAX_BYTES;
        if (path >= size || p[path] != '/' || !memchr(p + path, 0, limit)) {
            free(paths);
            memset(out, 0, sizeof(*out));
            return fail(error, cap, "invalid cache image path");
        }
        paths[i] = (const char *)p + path;
    }
    qsort(paths, out->images_count, sizeof(*paths), cmp_path);
    for (uint32_t i = 1u; i < out->images_count; ++i) {
        if (!strcmp(paths[i - 1u], paths[i])) {
            free(paths);
            memset(out, 0, sizeof(*out));
            return fail(error, cap, "duplicate cache image path");
        }
    }
    free(paths);
    return 0;
bad_region:
    memset(out, 0, sizeof(*out));
    return fail(error, cap, "invalid shared region geometry");
}

static int cmp_mapping(const void *a, const void *b) {
    const ios27_cache_mapping *x = a, *y = b;
    return (x->address > y->address) - (x->address < y->address);
}

int ios27_cache_parse(const ios27_cache_part_input *parts, size_t count,
                      ios27_cache_info *out, char *error, size_t cap) {
    if (!parts || !count || !out)
        return fail(error, cap, "invalid cache parse request");
    if (ios27_cache_parse_main(parts[0].bytes, parts[0].size, out, error, cap))
        return -1;
    if (count != out->part_count) {
        memset(out, 0, sizeof(*out));
        return fail(error, cap, "subcache file count mismatch");
    }
    for (size_t i = 1u; i < count; ++i) {
        unsigned arm64e = 0u;
        const uint8_t *p = parts[i].bytes;
        if (header_kind(p, parts[i].size, &arm64e) || arm64e != out->arm64e ||
            rd32(p + H_PLATFORM) != out->platform ||
            memcmp(p + H_UUID, out->part_uuid[i], 16u)) {
            memset(out, 0, sizeof(*out));
            return fail(error, cap, "subcache magic, platform or UUID mismatch");
        }
        if (read_part(p, parts[i].size, (uint32_t)i,
                      out->shared_region_start + out->part_vm_offset[i],
                      out, error, cap)) {
            memset(out, 0, sizeof(*out));
            return -1;
        }
    }
    qsort(out->mappings, out->mapping_count, sizeof(out->mappings[0]),
          cmp_mapping);
    for (size_t i = 1u; i < out->mapping_count; ++i) {
        const ios27_cache_mapping *l = &out->mappings[i - 1u];
        if (l->address + l->size > out->mappings[i].address) {
            memset(out, 0, sizeof(*out));
            return fail(error, cap, "overlapping cache VM mappings");
        }
    }
    return 0;
}

int ios27_cache_image(const ios27_cache_info *info, const uint8_t *main,
                      size_t size, uint32_t index, uint64_t *address,
                      const char **path, char *error, size_t cap) {
    const uint8_t *row;
    if (!info || !main || index >= info->images_count ||
        !span(info->images_offset, (uint64_t)info->images_count * IMAGE_BYTES,
              size))
        return fail(error, cap, "invalid cache image index");
    row = main + info->images_offset + (size_t)index * IMAGE_BYTES;
    if (rd32(row + 24u) >= size)
        return fail(error, cap, "cache image path out of bounds");
    if (address) *address = rd64(row);
    if (path) *path = (const char *)main + rd32(row + 24u);
    return 0;
}

int ios27_cache_find_image(const ios27_cache_info *info, const uint8_t *main,
                           size_t size, const char *path, uint32_t *index) {
    if (!info || !path) return -1;
    for (uint32_t i = 0u; i < info->images_count; ++i) {
        const char *candidate;
        if (ios27_cache_image(info, main, size, i, NULL, &candidate, NULL, 0u))
            return -1;
        if (!strcmp(candidate, path)) {
            if (index) *index = i;
            return 0;
        }
    }
    return -1;
}

int ios27_cache_locate(const ios27_cache_info *info, uint64_t address,
                       uint64_t size, size_t *mapping, uint64_t *file_offset) {
    if (!info || info->mapping_count > IOS27_CACHE_MAX_MAPPINGS) return -1;
    for (size_t i = 0u; i < info->mapping_count; ++i) {
        const ios27_cache_mapping *m = &info->mappings[i];
        if (address < m->address || address - m->address >= m->size) continue;
        uint64_t relative = address - m->address;
        if (!span(relative, size, m->size) || m->file_offset > UINT64_MAX - relative)
            return -1;
        if (mapping) *mapping = i;
        if (file_offset) *file_offset = m->file_offset + relative;
        return 0;
    }
    return -1;
}

int ios27_cache_inspect_image(const ios27_cache_info *info,
                              const ios27_cache_part_input *parts, size_t part_count,
                              uint32_t index, ios27_cache_image_view *out,
                              char *error, size_t cap) {
    ios27_cache_image_view image = {0};
    const ios27_cache_mapping *mapping;
    const ios27_cache_part_input *part;
    size_t mapping_index;
    uint64_t bytes;
    if (!out) return fail(error, cap, "invalid cache image output");
    memset(out, 0, sizeof(*out));
    if (!info || !parts || !part_count || part_count > IOS27_CACHE_MAX_PARTS ||
        part_count != info->part_count)
        return fail(error, cap, "invalid cache image request");
    if (ios27_cache_image(info, parts[0].bytes, parts[0].size, index,
                          &image.address, NULL, error, cap))
        return -1;
    if (ios27_cache_locate(info, image.address, MACH_HEADER_BYTES, &mapping_index,
                           &image.file_offset) || info->mappings[mapping_index].part >= part_count)
        return fail(error, cap, "cache image header is outside mapped data");
    mapping = &info->mappings[mapping_index];
    image.part = mapping->part;
    part = &parts[image.part];
    if (!part->bytes || !span(image.file_offset, MACH_HEADER_BYTES, part->size))
        return fail(error, cap, "cache image header is outside its cache part");
    image.bytes = part->bytes + image.file_offset;
    bytes = MACH_HEADER_BYTES + (uint64_t)rd32(image.bytes + 20u);
    if (!span(image.address - mapping->address, bytes, mapping->size) ||
        !span(image.file_offset, bytes, part->size))
        return fail(error, cap, "cache image load commands are outside their mapping");
    image.size = (size_t)bytes;
    if (ios27_macho_parse_commands(image.bytes, image.size, &image.macho, error, cap))
        return -1;
    image.load_commands = rd32(image.bytes + 16u);
    *out = image;
    return 0;
}

static const uint8_t *cache_vm_bytes(const ios27_cache_info *info,
                                     const ios27_cache_part_input *parts,
                                     uint64_t address, uint64_t size) {
    size_t mapping;
    uint64_t offset;
    const ios27_cache_part_input *part;
    if (ios27_cache_locate(info, address, size, &mapping, &offset) ||
        info->mappings[mapping].part >= info->part_count)
        return NULL;
    part = &parts[info->mappings[mapping].part];
    if (!part->bytes || !span(offset, size, part->size)) return NULL;
    return part->bytes + offset;
}

enum patch_array_kind {
    PATCH_IMAGES, PATCH_EXPORTS, PATCH_CLIENTS, PATCH_CLIENT_EXPORTS, PATCH_LOCATIONS,
    PATCH_NAMES, PATCH_GOT_CLIENTS, PATCH_GOT_EXPORTS, PATCH_GOT_LOCATIONS, PATCH_ARRAY_COUNT
};

/* v4 record widths in dyld CachePatching.h header order. */
static const unsigned patch_widths[PATCH_ARRAY_COUNT] = {16u, 8u, 12u, 12u, 8u, 1u, 8u, 12u, 16u};

typedef struct {
    const uint8_t *bytes;
    uint64_t count;
} cache_patch_array;

typedef struct {
    uint64_t address, size;
    cache_patch_array arrays[PATCH_ARRAY_COUNT];
} cache_patch_table;

static int read_patch_table(const ios27_cache_info *info,
                            const ios27_cache_part_input *parts, size_t part_count,
                            cache_patch_table *table, char *error, size_t cap) {
    const uint64_t header_size = 8u + 16u * PATCH_ARRAY_COUNT;
    struct { uint64_t start, end; } ranges[1u + PATCH_ARRAY_COUNT];
    size_t range_count = 1u;
    uint64_t base, size;
    const uint8_t *header;
    if (!info || !parts || !part_count || part_count > IOS27_CACHE_MAX_PARTS ||
        part_count != info->part_count || !info->mapping_count ||
        info->mapping_count > IOS27_CACHE_MAX_MAPPINGS ||
        !parts[0].bytes || parts[0].size < H_MIN_SIZE)
        return fail(error, cap, "invalid cache patch table request");

    base = rd64(parts[0].bytes + H_PATCH_ADDRESS);
    size = rd64(parts[0].bytes + H_PATCH_SIZE);
    if (!base && !size) return 0;
    if (!base || base < info->shared_region_start || size < header_size ||
        size > MAX_PATCH_POOL_BYTES || !span(base, size, UINT64_MAX) ||
        !span(base - info->shared_region_start, size, info->shared_region_size))
        return fail(error, cap, "invalid cache patch table extent");
    header = cache_vm_bytes(info, parts, base, header_size);
    if (!header) return fail(error, cap, "cache patch header is outside mapped data");
    if (rd32(header) != 4u || rd32(header + 4u) != 0u)
        return fail(error, cap, "unsupported cache patch table version");

    ranges[0].start = base;
    ranges[0].end = base + header_size;
    for (size_t i = 0u; i < PATCH_ARRAY_COUNT; ++i) {
        cache_patch_array *array = &table->arrays[i];
        const uint8_t *entry = header + 8u + 16u * i;
        uint64_t start = rd64(entry);
        uint64_t bytes;
        array->count = rd64(entry + 8u);
        if (!array->count) continue;
        if (start < base || array->count > size / patch_widths[i])
            return fail(error, cap, "cache patch array is outside its table");
        bytes = array->count * patch_widths[i];
        if (!span(start - base, bytes, size))
            return fail(error, cap, "cache patch array is outside its table");
        if (i != PATCH_NAMES && start % 4u)
            return fail(error, cap, "unaligned cache patch array");
        array->bytes = cache_vm_bytes(info, parts, start, bytes);
        if (!array->bytes)
            return fail(error, cap, "cache patch array is outside mapped data");
        for (size_t j = 0u; j < range_count; ++j) {
            if (start < ranges[j].end && ranges[j].start < start + bytes)
                return fail(error, cap, "overlapping cache patch arrays");
        }
        ranges[range_count].start = start;
        ranges[range_count].end = start + bytes;
        ++range_count;
    }
    if (table->arrays[PATCH_IMAGES].count != info->images_count ||
        table->arrays[PATCH_GOT_CLIENTS].count != info->images_count)
        return fail(error, cap, "cache patch image count mismatch");
    table->address = base;
    table->size = size;
    return 0;
}

static const uint8_t *patch_record(const cache_patch_table *table,
                                   enum patch_array_kind kind, uint64_t index) {
    return table->arrays[kind].bytes + index * patch_widths[kind];
}

static int patch_slice_fits(const uint8_t *slice, const cache_patch_array *array) {
    return span(rd32(slice), rd32(slice + 4u), array->count);
}

static int check_patch_image_ranges(const cache_patch_array *arrays,
                                    const uint8_t *image, const uint8_t *got,
                                    char *error, size_t cap) {
    if (!patch_slice_fits(image, &arrays[PATCH_CLIENTS]) ||
        !patch_slice_fits(image + 8u, &arrays[PATCH_EXPORTS]))
        return fail(error, cap, "cache patch image has an invalid client or export range");
    if (!patch_slice_fits(got, &arrays[PATCH_GOT_EXPORTS]))
        return fail(error, cap, "cache patch image has an invalid GOT export range");
    return 0;
}

static int patch_client_fits(const cache_patch_array *arrays, const uint8_t *client) {
    return rd32(client) < arrays[PATCH_IMAGES].count &&
           patch_slice_fits(client + 4u, &arrays[PATCH_CLIENT_EXPORTS]);
}

static int patch_export_refs_fit(const cache_patch_table *table,
                                 enum patch_array_kind references,
                                 enum patch_array_kind locations) {
    for (uint64_t i = 0u; i < table->arrays[references].count; ++i) {
        const uint8_t *row = patch_record(table, references, i);
        if (rd32(row) >= table->arrays[PATCH_EXPORTS].count ||
            !patch_slice_fits(row + 4u, &table->arrays[locations]))
            return 0;
    }
    return 1;
}

static int validate_patch_records(const ios27_cache_info *info, const cache_patch_table *table,
                                  char *error, size_t cap) {
    const cache_patch_array *arrays = table->arrays;
    const cache_patch_array *names = &arrays[PATCH_NAMES];
    uint64_t name_end = names->count;

    for (uint64_t i = 0u; i < arrays[PATCH_IMAGES].count; ++i) {
        if (check_patch_image_ranges(arrays, patch_record(table, PATCH_IMAGES, i),
                                     patch_record(table, PATCH_GOT_CLIENTS, i), error, cap))
            return -1;
    }
    /* Find the last terminator once. Names can share offsets or suffixes. */
    while (name_end && names->bytes[name_end - 1u]) --name_end;
    for (uint64_t i = 0u; i < arrays[PATCH_EXPORTS].count; ++i) {
        uint32_t name = rd32(patch_record(table, PATCH_EXPORTS, i) + 4u) & 0x0fffffffu;
        if (name >= name_end || !names->bytes[name])
            return fail(error, cap, "cache patch export name is empty or out of bounds");
    }
    for (uint64_t i = 0u; i < arrays[PATCH_CLIENTS].count; ++i) {
        if (!patch_client_fits(arrays, patch_record(table, PATCH_CLIENTS, i)))
            return fail(error, cap, "cache patch client has an invalid image or export range");
    }
    if (!patch_export_refs_fit(table, PATCH_CLIENT_EXPORTS, PATCH_LOCATIONS))
        return fail(error, cap, "cache patch client export has an invalid export or location reference");
    if (!patch_export_refs_fit(table, PATCH_GOT_EXPORTS, PATCH_GOT_LOCATIONS))
        return fail(error, cap, "cache patch GOT export has an invalid export or location reference");
    for (uint64_t i = 0u; i < arrays[PATCH_GOT_LOCATIONS].count; ++i) {
        uint64_t offset = rd64(patch_record(table, PATCH_GOT_LOCATIONS, i));
        if (!span(offset, sizeof(uint64_t), info->shared_region_size))
            return fail(error, cap, "cache patch GOT location is outside the shared region");
    }
    return 0;
}

static int inspect_patch_table(const ios27_cache_info *info,
                               const ios27_cache_part_input *parts, size_t part_count,
                               int validate, ios27_cache_patch_summary *out,
                               char *error, size_t cap) {
    cache_patch_table table = {0};
    const cache_patch_array *arrays = table.arrays;
    if (!out) return fail(error, cap, "invalid cache patch summary output");
    memset(out, 0, sizeof(*out));
    if (error && cap) error[0] = '\0';
    if (read_patch_table(info, parts, part_count, &table, error, cap)) return -1;
    if (!table.size) return 0;
    if (validate && validate_patch_records(info, &table, error, cap)) return -1;
    *out = (ios27_cache_patch_summary){
        .address = table.address, .size = table.size, .version = 4u, .location_version = 0u,
        .images = arrays[PATCH_IMAGES].count,
        .exports = arrays[PATCH_EXPORTS].count,
        .clients = arrays[PATCH_CLIENTS].count,
        .client_exports = arrays[PATCH_CLIENT_EXPORTS].count,
        .locations = arrays[PATCH_LOCATIONS].count,
        .name_bytes = arrays[PATCH_NAMES].count,
        .got_clients = arrays[PATCH_GOT_CLIENTS].count,
        .got_exports = arrays[PATCH_GOT_EXPORTS].count,
        .got_locations = arrays[PATCH_GOT_LOCATIONS].count,
    };
    return 0;
}

int ios27_cache_inspect_patch_table(const ios27_cache_info *info,
                                    const ios27_cache_part_input *parts,
                                    size_t part_count, ios27_cache_patch_summary *out,
                                    char *error, size_t cap) {
    return inspect_patch_table(info, parts, part_count, 0, out, error, cap);
}

int ios27_cache_validate_patch_records(const ios27_cache_info *info,
                                       const ios27_cache_part_input *parts,
                                       size_t part_count, ios27_cache_patch_summary *out,
                                       char *error, size_t cap) {
    return inspect_patch_table(info, parts, part_count, 1, out, error, cap);
}

int ios27_cache_inspect_patch_image(const ios27_cache_info *info,
                                    const ios27_cache_part_input *parts, size_t part_count,
                                    uint32_t index, ios27_cache_patch_image_summary *out,
                                    char *error, size_t cap) {
    cache_patch_table table = {0};
    ios27_cache_patch_image_summary summary = {0};
    const uint8_t *image, *got;
    uint64_t client_start, export_start, got_start;
    if (!out) return fail(error, cap, "invalid cache patch image output");
    memset(out, 0, sizeof(*out));
    if (error && cap) error[0] = '\0';
    if (read_patch_table(info, parts, part_count, &table, error, cap)) return -1;
    if (index >= info->images_count)
        return fail(error, cap, "cache patch image index is out of bounds");
    if (!table.size) return 0;
    image = patch_record(&table, PATCH_IMAGES, index);
    got = patch_record(&table, PATCH_GOT_CLIENTS, index);
    if (check_patch_image_ranges(table.arrays, image, got, error, cap)) return -1;

    summary.version = 4u;
    client_start = rd32(image);
    summary.clients = rd32(image + 4u);
    export_start = rd32(image + 8u);
    summary.exports = rd32(image + 12u);
    got_start = rd32(got);
    summary.got_exports = rd32(got + 4u);
    for (uint64_t i = client_start; i < client_start + summary.clients; ++i) {
        const uint8_t *client = patch_record(&table, PATCH_CLIENTS, i);
        if (!patch_client_fits(table.arrays, client))
            return fail(error, cap, "cache patch client has an invalid image or export range");
        summary.client_export_refs += rd32(client + 8u);
    }
    for (uint64_t i = got_start; i < got_start + summary.got_exports; ++i) {
        const uint8_t *ref = patch_record(&table, PATCH_GOT_EXPORTS, i);
        uint64_t export_index = rd32(ref);
        if (export_index < export_start || export_index - export_start >= summary.exports)
            return fail(error, cap, "cache patch GOT export is outside the selected image's export range");
        if (!patch_slice_fits(ref + 4u, &table.arrays[PATCH_GOT_LOCATIONS]))
            return fail(error, cap, "cache patch GOT export has an invalid location range");
        summary.got_location_refs += rd32(ref + 8u);
    }
    *out = summary;
    return 0;
}

/* ---- slide info ------------------------------------------------------ */

typedef struct {
    const ios27_cache_info *info;
    const ios27_cache_mapping *m;
    const uint8_t *source;   /* original mapping bytes in its part */
    uint8_t *data;           /* writable copy, NULL for validation only */
    uint64_t slide;
    ios27_arm64e_signer signer;
    void *context;
    int apply;
    size_t rebased;
    uint8_t *visited;        /* one byte per 4-byte unit of a page */
    uint32_t page_size;
    /* v2 */
    uint64_t delta_mask, value_add;
    unsigned delta_shift;
    /* v3/v5 */
    uint64_t base_add;
    char *error;
    size_t cap;
} slider;

static int in_region(const slider *s, uint64_t unslid) {
    return unslid >= s->info->shared_region_start &&
           unslid - s->info->shared_region_start <= s->info->shared_region_size;
}

static int visit(slider *s, uint64_t page_base, uint64_t offset) {
    if (offset + 8u > s->page_size || page_base + offset > s->m->size ||
        s->m->size - (page_base + offset) < 8u)
        return fail(s->error, s->cap, "slide chain leaves its page");
    if (offset & 3u)
        return fail(s->error, s->cap, "misaligned slide chain entry");
    if (s->visited[offset >> 2u])
        return fail(s->error, s->cap, "slide chains overlap or loop");
    s->visited[offset >> 2u] = 1u;
    return 0;
}

static void store(slider *s, uint64_t at, uint64_t value) {
    if (s->apply && s->data) wr64(s->data + at, value);
}

static int chain_v2(slider *s, uint64_t page_base, uint64_t offset) {
    for (;;) {
        uint64_t raw, delta, value;
        if (visit(s, page_base, offset)) return -1;
        raw = rd64(s->source + page_base + offset);
        delta = (raw & s->delta_mask) >> s->delta_shift;
        value = raw & ~s->delta_mask;
        if (value) {
            /* the top byte may carry a tag; the address bits must be ours */
            if (value > UINT64_MAX - s->value_add ||
                !in_region(s, (value + s->value_add) &
                                  UINT64_C(0x00ffffffffffffff)) ||
                value + s->value_add > UINT64_MAX - s->slide)
                return fail(s->error, s->cap, "v2 rebase target outside shared region");
            value += s->value_add + s->slide;
        }
        store(s, page_base + offset, value);
        ++s->rebased;
        if (!delta) return 0;
        offset += delta;
    }
}

static int sign_auth(slider *s, uint64_t at, uint64_t target, unsigned key,
                     unsigned addr_div, uint16_t diversity, uint64_t *out) {
    ios27_arm64e_auth_fields f;
    if (s->data && !s->signer)
        return fail(s->error, s->cap, "authenticated rebase requires a PAC signer");
    if (!s->apply) { *out = 0u; return 0; }
    f.key = (uint8_t)key;
    f.address_diversity = (uint8_t)addr_div;
    f.discriminator = diversity;
    f.addend = 0;
    *out = s->signer(target,
                     ios27_arm64e_modifier(&f, s->m->address + s->slide + at),
                     key, s->context);
    return 0;
}

static int chain_v3(slider *s, uint64_t page_base, uint64_t offset) {
    for (;;) {
        uint64_t raw, next, value;
        if (visit(s, page_base, offset)) return -1;
        raw = rd64(s->source + page_base + offset);
        next = (raw >> 51u) & 0x7ffu;
        if ((raw >> 62u) & 1u)
            return fail(s->error, s->cap, "v3 reserved bit set");
        if (raw >> 63u) {
            uint64_t off = raw & UINT64_C(0xffffffff);
            if (s->base_add > UINT64_MAX - off ||
                !in_region(s, s->base_add + off))
                return fail(s->error, s->cap, "v3 auth target outside shared region");
            if (sign_auth(s, page_base + offset, s->base_add + off + s->slide,
                          (unsigned)((raw >> 49u) & 3u),
                          (unsigned)((raw >> 48u) & 1u),
                          (uint16_t)(raw >> 32u), &value))
                return -1;
        } else {
            uint64_t v51 = raw & ((UINT64_C(1) << 51u) - 1u);
            uint64_t top8 = v51 & UINT64_C(0x0007f80000000000);
            uint64_t low43 = v51 & UINT64_C(0x000007ffffffffff);
            if (!in_region(s, low43))
                return fail(s->error, s->cap, "v3 rebase target outside shared region");
            value = ((top8 << 13u) | low43) + s->slide;
        }
        store(s, page_base + offset, value);
        ++s->rebased;
        if (!next) return 0;
        offset += next * 8u;
    }
}

static int chain_v5(slider *s, uint64_t page_base, uint64_t offset) {
    for (;;) {
        uint64_t raw, next, runtime, value;
        if (visit(s, page_base, offset)) return -1;
        raw = rd64(s->source + page_base + offset);
        next = (raw >> 52u) & 0x7ffu;
        runtime = raw & ((UINT64_C(1) << 34u) - 1u);
        if (s->base_add > UINT64_MAX - runtime || !in_region(s, s->base_add + runtime))
            return fail(s->error, s->cap, "v5 rebase target outside shared region");
        if (raw >> 63u) {
            unsigned key = ((raw >> 51u) & 1u) ? IOS27_ARM64E_KEY_DA
                                               : IOS27_ARM64E_KEY_IA;
            if (sign_auth(s, page_base + offset, s->base_add + runtime + s->slide,
                          key, (unsigned)((raw >> 50u) & 1u),
                          (uint16_t)(raw >> 34u), &value))
                return -1;
        } else {
            if ((raw >> 42u) & 0x3ffu)
                return fail(s->error, s->cap, "v5 reserved bits set");
            value = (s->base_add + runtime + s->slide) |
                    (((raw >> 34u) & 0xffu) << 56u);
        }
        store(s, page_base + offset, value);
        ++s->rebased;
        if (!next) return 0;
        offset += next * 8u;
    }
}

static int walk(slider *s, const uint8_t *slide, uint64_t slide_size) {
    uint32_t version = rd32(slide), page_count;
    const uint8_t *starts;
    const uint8_t *extras = NULL;
    uint32_t extras_count = 0u;
    s->page_size = rd32(slide + 4u);
    if (s->page_size != 4096u && s->page_size != 16384u)
        return fail(s->error, s->cap, "unsupported slide page size");
    if (version == 2u) {
        uint32_t starts_off, extras_off;
        if (slide_size < 40u) return fail(s->error, s->cap, "truncated v2 slide info");
        starts_off = rd32(slide + 8u);
        page_count = rd32(slide + 12u);
        extras_off = rd32(slide + 16u);
        extras_count = rd32(slide + 20u);
        s->delta_mask = rd64(slide + 24u);
        s->value_add = rd64(slide + 32u);
        if (!span(starts_off, (uint64_t)page_count * 2u, slide_size) ||
            !span(extras_off, (uint64_t)extras_count * 2u, slide_size))
            return fail(s->error, s->cap, "v2 slide arrays out of bounds");
        if (!s->delta_mask)
            return fail(s->error, s->cap, "v2 delta mask is empty");
        {
            uint64_t m = s->delta_mask;
            unsigned low = 0u;
            while (!(m & 1u)) { m >>= 1u; ++low; }
            if ((m & (m + 1u)) || low < 2u)
                return fail(s->error, s->cap, "v2 delta mask is not contiguous");
            s->delta_shift = low - 2u;
        }
        starts = slide + starts_off;
        extras = slide + extras_off;
    } else if (version == 3u || version == 5u) {
        if (slide_size < 24u) return fail(s->error, s->cap, "truncated slide info");
        page_count = rd32(slide + 8u);
        s->base_add = rd64(slide + 16u);
        if (!span(24u, (uint64_t)page_count * 2u, slide_size))
            return fail(s->error, s->cap, "slide page starts out of bounds");
        starts = slide + 24u;
    } else {
        return fail(s->error, s->cap, "unsupported slide info version");
    }
    if (!page_count || (uint64_t)page_count * s->page_size < s->m->size ||
        (uint64_t)(page_count - 1u) * s->page_size >= s->m->size)
        return fail(s->error, s->cap, "slide page count does not cover mapping");
    for (uint32_t i = 0u; i < page_count; ++i) {
        uint16_t entry = rd16(starts + (size_t)i * 2u);
        uint64_t base = (uint64_t)i * s->page_size;
        memset(s->visited, 0, s->page_size / 4u);
        if (version == 2u) {
            if (entry == V2_NO_REBASE) continue;
            if (entry & V2_EXTRA) {
                uint32_t index = entry & V2_INDEX;
                for (;;) {
                    uint16_t extra;
                    if (index >= extras_count)
                        return fail(s->error, s->cap, "v2 extras index out of bounds");
                    extra = rd16(extras + (size_t)index * 2u);
                    if (chain_v2(s, base, (uint64_t)(extra & V2_INDEX) * 4u))
                        return -1;
                    if (extra & V2_END) break;
                    ++index;
                }
            } else if (entry & V2_NO_REBASE) {
                return fail(s->error, s->cap, "v2 page start has reserved attributes");
            } else if (chain_v2(s, base, (uint64_t)entry * 4u)) {
                return -1;
            }
        } else {
            if (entry == V35_NO_REBASE) continue;
            if (entry & 7u)
                return fail(s->error, s->cap, "misaligned slide page start");
            if (version == 3u ? chain_v3(s, base, entry)
                              : chain_v5(s, base, entry))
                return -1;
        }
    }
    return 0;
}

int ios27_cache_slide_mapping(const ios27_cache_info *info,
                              const ios27_cache_part_input *parts,
                              size_t part_count, size_t mapping,
                              uint8_t *data, uint64_t slide,
                              ios27_arm64e_signer signer, void *context,
                              size_t *rebased, char *error, size_t cap) {
    slider s;
    const ios27_cache_mapping *m;
    const ios27_cache_part_input *part;
    if (rebased) *rebased = 0u;
    if (!info || !parts || mapping >= info->mapping_count)
        return fail(error, cap, "invalid slide request");
    m = &info->mappings[mapping];
    if (m->part >= part_count || part_count != info->part_count)
        return fail(error, cap, "slide request part mismatch");
    part = &parts[m->part];
    if (!m->slide_version || !m->slide_size)
        return fail(error, cap, "mapping has no slide info");
    if (!part->bytes || !span(m->file_offset, m->size, part->size) ||
        !span(m->slide_offset, m->slide_size, part->size))
        return fail(error, cap, "slide request does not match its part");
    if ((slide & 4095u) || slide > info->max_slide ||
        m->address > UINT64_MAX - slide - m->size)
        return fail(error, cap, "slide must be page aligned and within max_slide");
    memset(&s, 0, sizeof(s));
    s.info = info;
    s.m = m;
    s.source = part->bytes + m->file_offset;
    s.data = data;
    s.slide = slide;
    s.signer = signer;
    s.context = context;
    s.error = error;
    s.cap = cap;
    if (data && data == s.source)
        return fail(error, cap, "slide output must be a separate copy");
    s.visited = malloc(16384u / 4u);
    if (!s.visited) return fail(error, cap, "slide allocation failed");
    /* Pass 0 validates every chain without writing. Pass 1 applies. Each
     * location is read from the original part bytes, never from data, so
     * the second walk follows exactly the chains the first one checked. */
    if (walk(&s, part->bytes + m->slide_offset, m->slide_size)) {
        free(s.visited);
        return -1;
    }
    if (data) {
        s.apply = 1;
        s.rebased = 0u;
        if (walk(&s, part->bytes + m->slide_offset, m->slide_size)) {
            free(s.visited);
            return -1; /* unreachable after a successful preflight */
        }
    }
    if (rebased) *rebased = s.rebased;
    free(s.visited);
    if (error && cap) error[0] = '\0';
    return 0;
}

/* ---- phase 27d: native mapping (Linux/Android) ------------------------ */

#if defined(__linux__)
#include <errno.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

void ios27_cache_unmap(ios27_cache_mapped *m) {
    if (!m) return;
    for (size_t i = 0u; i < m->count && i < IOS27_CACHE_MAX_MAPPINGS; ++i)
        (void)munmap(m->regions[i].address, m->regions[i].size);
    memset(m, 0, sizeof(*m));
}

static int map_part_matches(const ios27_cache_part_input *part, int fd,
                            const uint8_t uuid[16]) {
    struct stat st;
    uint8_t header[H_MIN_SIZE];
    ssize_t n;
    if (fd < 0 || !part->bytes || part->size < sizeof(header) ||
        fstat(fd, &st) || !S_ISREG(st.st_mode) ||
        (uint64_t)st.st_size != part->size)
        return 0;
    do {
        n = pread(fd, header, sizeof(header), 0);
    } while (n < 0 && errno == EINTR);
    return n == (ssize_t)sizeof(header) &&
           !memcmp(header + H_UUID, uuid, 16u) &&
           !memcmp(header, part->bytes, sizeof(header));
}

/* Confirm [start, start+size) is covered by /proc/self/maps lines with
 * exactly the expected r/w bits and never x. */
static int maps_confirm(uintptr_t start, size_t size, int prot) {
    FILE *f = fopen("/proc/self/maps", "re");
    char line[512];
    uintptr_t cursor = start, end = start + size;
    if (!f) return -1;
    while (cursor < end && fgets(line, sizeof(line), f)) {
        unsigned long lo, hi;
        char perms[5] = "";
        if (sscanf(line, "%lx-%lx %4s", &lo, &hi, perms) != 3) continue;
        if ((uintptr_t)hi <= cursor || (uintptr_t)lo > cursor) continue;
        if ((perms[0] == 'r') != ((prot & PROT_READ) != 0) ||
            (perms[1] == 'w') != ((prot & PROT_WRITE) != 0) ||
            perms[2] != '-') {
            fclose(f);
            return -1;
        }
        cursor = (uintptr_t)hi;
    }
    fclose(f);
    return cursor >= end ? 0 : -1;
}

int ios27_cache_map(const ios27_cache_info *info,
                    const ios27_cache_part_input *parts, const int *fds,
                    size_t part_count, uint64_t slide,
                    ios27_arm64e_signer signer, void *context,
                    ios27_cache_mapped *out, char *error, size_t cap) {
    long host_page = sysconf(_SC_PAGESIZE);
    size_t page;
    unsigned any_slide = 0u;
    if (!out) return fail(error, cap, "invalid cache map output");
    memset(out, 0, sizeof(*out));
    if (!info || !parts || !fds || !part_count ||
        part_count > IOS27_CACHE_MAX_PARTS || part_count != info->part_count ||
        !info->mapping_count || info->mapping_count > IOS27_CACHE_MAX_MAPPINGS ||
        host_page <= 0)
        return fail(error, cap, "invalid cache map request");
    page = (size_t)host_page;
    if (slide % page || slide > info->max_slide)
        return fail(error, cap, "slide must be host-page aligned and within max_slide");
    for (size_t i = 0u; i < info->mapping_count; ++i) {
        const ios27_cache_mapping *m = &info->mappings[i];
        if (m->part >= part_count || !m->size ||
            !span(m->file_offset, m->size, parts[m->part].size) ||
            !span(m->address, slide, UINTPTR_MAX) ||
            !span(m->address + slide, m->size, UINTPTR_MAX))
            return fail(error, cap, "invalid cache mapping geometry");
        if (m->address % page || m->file_offset % page || m->size % page)
            return fail(error, cap, "cache mapping is not host-page aligned");
        any_slide |= m->slide_version != 0u;
    }
    if (slide && !any_slide)
        return fail(error, cap, "cache has no slide info; only slide 0 is possible");
    for (size_t i = 0u; i < part_count; ++i) {
        if (!map_part_matches(&parts[i], fds[i], info->part_uuid[i]))
            return fail(error, cap, "cache file descriptor does not match its parsed part");
    }
    out->slide = slide;
    for (size_t i = 0u; i < info->mapping_count; ++i) {
        const ios27_cache_mapping *m = &info->mappings[i];
        void *want = (void *)(uintptr_t)(m->address + slide);
        int final_prot = (int)(m->init_prot & 3u); /* never PROT_EXEC */
        int initial = m->slide_version ? (PROT_READ | PROT_WRITE)
                                       : (final_prot ? final_prot : PROT_NONE);
        void *got = mmap(want, (size_t)m->size, initial,
                         MAP_PRIVATE | MAP_FIXED_NOREPLACE, fds[m->part],
                         (off_t)m->file_offset);
        if (got == MAP_FAILED) {
            const char *why = errno == EEXIST
                ? "cache address range already occupied (MAP_FIXED_NOREPLACE)"
                : "cache mmap failed";
            ios27_cache_unmap(out);
            return fail(error, cap, why);
        }
        out->regions[out->count].address = got;
        out->regions[out->count].size = (size_t)m->size;
        out->regions[out->count].prot = final_prot;
        ++out->count;
        if (got != want) { /* pre-4.17 kernels treat the flag as a hint */
            ios27_cache_unmap(out);
            return fail(error, cap, "kernel did not honor the fixed cache address");
        }
        if (m->slide_version) {
            size_t rebased = 0u;
            if (ios27_cache_slide_mapping(info, parts, part_count, i, got, slide,
                                          signer, context, &rebased, error, cap)) {
                ios27_cache_unmap(out);
                return -1;
            }
            out->rebased += rebased;
        }
        if ((m->slide_version || initial != final_prot) &&
            mprotect(got, (size_t)m->size, final_prot ? final_prot : PROT_NONE)) {
            ios27_cache_unmap(out);
            return fail(error, cap, "cache mprotect failed");
        }
    }
    for (size_t i = 0u; i < out->count; ++i) {
        if (maps_confirm((uintptr_t)out->regions[i].address, out->regions[i].size,
                         out->regions[i].prot)) {
            ios27_cache_unmap(out);
            return fail(error, cap, "/proc/self/maps does not match the cache mapping plan");
        }
    }
    if (error && cap) error[0] = '\0';
    return 0;
}
#else
void ios27_cache_unmap(ios27_cache_mapped *m) {
    if (m) memset(m, 0, sizeof(*m));
}
int ios27_cache_map(const ios27_cache_info *info,
                    const ios27_cache_part_input *parts, const int *fds,
                    size_t part_count, uint64_t slide,
                    ios27_arm64e_signer signer, void *context,
                    ios27_cache_mapped *out, char *error, size_t cap) {
    (void)info; (void)parts; (void)fds; (void)part_count; (void)slide;
    (void)signer; (void)context;
    if (out) memset(out, 0, sizeof(*out));
    return fail(error, cap, "native cache mapping requires Linux/Android");
}
#endif

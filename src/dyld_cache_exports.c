/* Phase 27e: export lookup and re-export resolution over cached images.
 *
 * Read-only. The trie bytes are read in place from the caller's view of the
 * cache parts; nothing is mapped, bound, written or executed. */
#include "ios27/dyld_cache.h"
#include "ios27/dyld_paths.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LC_SEGMENT_64 0x19u
#define LC_DYLD_INFO 0x22u
#define LC_DYLD_INFO_ONLY 0x80000022u
#define LC_DYLD_EXPORTS_TRIE 0x80000033u

#define EXPORT_KIND_MASK 0x03u
#define EXPORT_KIND_REGULAR 0x00u
#define EXPORT_KIND_ABSOLUTE 0x02u
#define EXPORT_REEXPORT 0x08u
#define EXPORT_STUB_RESOLVER 0x10u
#define EXPORT_KNOWN_FLAGS 0x1fu

#define MAX_TRIE_BYTES (64u * 1024u * 1024u)
#define S_THREAD_LOCAL_VARIABLES 0x13u
#define TLV_DESCRIPTOR_BYTES 24u

static int fail(char *error, size_t cap, const char *reason) {
    if (error && cap) snprintf(error, cap, "%s", reason);
    return -1;
}
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}
/* [offset, offset + bytes) lies inside [0, limit). */
static int span(uint64_t offset, uint64_t bytes, uint64_t limit) {
    return offset <= limit && bytes <= limit - offset;
}

/* Bounded ULEB128: at most 10 bytes, no bits past 64. Non-minimal encodings
 * are accepted because linkers may pad child offsets while sizing a trie. */
static int uleb(const uint8_t *data, size_t end, size_t *cursor, uint64_t *value) {
    uint64_t out = 0u;
    for (unsigned shift = 0u; shift < 70u; shift += 7u) {
        uint8_t byte;
        uint64_t part;
        if (*cursor >= end) return -1;
        byte = data[(*cursor)++];
        part = (uint64_t)(byte & 0x7fu);
        if (shift == 63u && part > 1u) return -1;
        out |= part << shift;
        if (!(byte & 0x80u)) {
            *value = out;
            return 0;
        }
    }
    return -1;
}

typedef struct {
    const uint8_t *bytes;
    uint64_t size;
} trie_view;

/* Find the export trie of an inspected cached image. Returns 1 when the
 * image declares no trie (or an empty one). */
static int find_trie(const ios27_cache_info *info, const ios27_cache_part_input *parts,
                     const ios27_cache_image_view *image, trie_view *out,
                     char *error, size_t cap) {
    const ios27_segment *linkedit = NULL;
    uint32_t modern_off = 0u, modern_len = 0u, legacy_off = 0u, legacy_len = 0u;
    unsigned seen_modern = 0u, seen_legacy = 0u;
    uint64_t off, len, vm, file_offset;
    size_t cursor = 32u, mapping;
    memset(out, 0, sizeof(*out));
    for (uint32_t i = 0u; i < image->load_commands; ++i) {
        /* ios27_macho_parse_commands already bounded every command. */
        uint32_t cmd = rd32(image->bytes + cursor);
        uint32_t size = rd32(image->bytes + cursor + 4u);
        if (cmd == LC_DYLD_EXPORTS_TRIE) {
            if (seen_modern++ || size < 16u)
                return fail(error, cap, "invalid or duplicate exports trie command");
            modern_off = rd32(image->bytes + cursor + 8u);
            modern_len = rd32(image->bytes + cursor + 12u);
        } else if (cmd == LC_DYLD_INFO || cmd == LC_DYLD_INFO_ONLY) {
            if (seen_legacy++ || size < 48u)
                return fail(error, cap, "invalid or duplicate dyld info command");
            legacy_off = rd32(image->bytes + cursor + 40u);
            legacy_len = rd32(image->bytes + cursor + 44u);
        }
        cursor += size;
    }
    off = seen_modern ? modern_off : legacy_off;
    len = seen_modern ? modern_len : legacy_len;
    if (!len) return 1;
    if (len > MAX_TRIE_BYTES) return fail(error, cap, "exports trie exceeds the inspection limit");
    for (size_t i = 0u; i < image->macho.segment_count; ++i) {
        if (!strcmp(image->macho.segments[i].name, "__LINKEDIT")) {
            if (linkedit) return fail(error, cap, "duplicate __LINKEDIT segment");
            linkedit = &image->macho.segments[i];
        }
    }
    if (!linkedit) return fail(error, cap, "cached image has an exports trie but no __LINKEDIT");
    if (off < linkedit->fileoff || !span(off - linkedit->fileoff, len, linkedit->filesize))
        return fail(error, cap, "exports trie is outside the image's __LINKEDIT");
    vm = linkedit->vmaddr + (off - linkedit->fileoff); /* no overflow: filesize <= vmsize */
    if (ios27_cache_locate(info, vm, len, &mapping, &file_offset) ||
        info->mappings[mapping].part >= info->part_count ||
        !parts[info->mappings[mapping].part].bytes ||
        !span(file_offset, len, parts[info->mappings[mapping].part].size))
        return fail(error, cap, "exports trie is not inside one file-backed cache mapping");
    out->bytes = parts[info->mappings[mapping].part].bytes + file_offset;
    out->size = len;
    return 0;
}

/* Walk only the path spelled by name. Every edge is non-empty and consumes
 * at least one character, so the walk ends after at most strlen(name) + 1
 * nodes; a cycle in the child offsets cannot loop. */
static int trie_lookup(const trie_view *trie, const char *name,
                       ios27_cache_export *out, char *error, size_t cap) {
    const uint8_t *t = trie->bytes;
    const size_t size = (size_t)trie->size;
    const char *rest = name;
    size_t node = 0u;
    for (;;) {
        size_t pos = node, terminal_end, children;
        uint64_t terminal;
        size_t next = 0u, matched = 0u;
        unsigned matches = 0u;
        if (node >= size || uleb(t, size, &pos, &terminal) || terminal > size - pos)
            return fail(error, cap, "malformed exports trie node");
        terminal_end = pos + (size_t)terminal;
        if (!*rest) {
            uint64_t flags;
            if (!terminal) return 1;
            memset(out, 0, sizeof(*out));
            if (uleb(t, terminal_end, &pos, &flags) || (flags & ~(uint64_t)EXPORT_KNOWN_FLAGS) ||
                (flags & EXPORT_KIND_MASK) == 3u ||
                ((flags & (EXPORT_REEXPORT | EXPORT_STUB_RESOLVER)) &&
                 (flags & EXPORT_KIND_MASK) != EXPORT_KIND_REGULAR) ||
                ((flags & EXPORT_REEXPORT) && (flags & EXPORT_STUB_RESOLVER)))
                return fail(error, cap, "malformed exports trie terminal flags");
            out->flags = flags;
            if (uleb(t, terminal_end, &pos, &out->value))
                return fail(error, cap, "malformed exports trie terminal");
            if (flags & EXPORT_REEXPORT) {
                const uint8_t *nul;
                if (!out->value)
                    return fail(error, cap, "exports trie reexport ordinal is zero");
                nul = pos < terminal_end ? memchr(t + pos, 0, terminal_end - pos) : NULL;
                if (!nul || (size_t)(nul - (t + pos)) >= IOS27_CACHE_SYMBOL_NAME_MAX)
                    return fail(error, cap, "unterminated exports trie reexport name");
                out->imported = (const char *)(t + pos);
                pos = (size_t)(nul - t) + 1u;
            } else if ((flags & EXPORT_STUB_RESOLVER) &&
                       uleb(t, terminal_end, &pos, &out->resolver)) {
                return fail(error, cap, "malformed exports trie resolver");
            }
            if (pos != terminal_end) {
                memset(out, 0, sizeof(*out));
                return fail(error, cap, "exports trie terminal has trailing bytes");
            }
            return 0;
        }
        pos = terminal_end;
        if (pos >= size) return fail(error, cap, "exports trie node has no child count");
        children = t[pos++];
        for (size_t i = 0u; i < children; ++i) {
            const uint8_t *edge = t + pos;
            const uint8_t *nul = memchr(edge, 0, size - pos);
            size_t length;
            uint64_t child;
            if (!nul || nul == edge) return fail(error, cap, "malformed exports trie edge");
            length = (size_t)(nul - edge);
            pos += length + 1u;
            if (uleb(t, size, &pos, &child) || !child || child >= size)
                return fail(error, cap, "exports trie child is outside the trie");
            if (!strncmp(rest, (const char *)edge, length)) {
                ++matches;
                next = (size_t)child;
                matched = length;
            }
        }
        if (matches > 1u) return fail(error, cap, "ambiguous exports trie edges");
        if (!matches) return 1;
        rest += matched;
        node = next;
    }
}

static int valid_name(const char *name) {
    return name && *name && memchr(name, 0, IOS27_CACHE_SYMBOL_NAME_MAX) != NULL;
}

static int lookup_in_view(const ios27_cache_info *info, const ios27_cache_part_input *parts,
                          const ios27_cache_image_view *image, const char *name,
                          ios27_cache_export *out, char *error, size_t cap) {
    trie_view trie;
    int found = find_trie(info, parts, image, &trie, error, cap);
    if (found) return found;
    found = trie_lookup(&trie, name, out, error, cap);
    if (found) memset(out, 0, sizeof(*out));
    return found;
}

int ios27_cache_lookup_export(const ios27_cache_info *info,
                              const ios27_cache_part_input *parts, size_t part_count,
                              uint32_t index, const char *name,
                              ios27_cache_export *out, char *error, size_t cap) {
    ios27_cache_image_view *image;
    int result;
    if (!out) return fail(error, cap, "invalid cache export output");
    memset(out, 0, sizeof(*out));
    if (!valid_name(name)) return fail(error, cap, "invalid export name");
    image = malloc(sizeof(*image));
    if (!image) return fail(error, cap, "out of memory");
    result = ios27_cache_inspect_image(info, parts, part_count, index, image, error, cap);
    if (!result) result = lookup_in_view(info, parts, image, name, out, error, cap);
    free(image);
    if (result == 1 && error && cap) error[0] = '\0';
    return result;
}

/* ---- phase 27g: zero-filled simulator host placeholders ------------------- */

#define LC_ID_DYLIB 0x0du
#define SECTION_ATTR_INSTRUCTIONS 0x80000400u
#define MAX_PLACEHOLDER_SCAN (1024u * 1024u)

static const char *const HOST_LIBRARIES[] = {
    "/usr/lib/system/libsystem_kernel.dylib",
    "/usr/lib/system/libsystem_platform.dylib",
    "/usr/lib/system/libsystem_pthread.dylib",
};

static uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4u) << 32u);
}

static int view_placeholders(const ios27_cache_info *info, const ios27_cache_part_input *parts,
                             const ios27_cache_image_view *image,
                             ios27_cache_placeholders *out, char *error, size_t cap) {
    const char *id = NULL;
    size_t cursor = 32u;
    unsigned host = 0u, all_zero = 1u;
    memset(out, 0, sizeof(*out));
    for (uint32_t i = 0u; i < image->load_commands; ++i) {
        const uint8_t *cmd = image->bytes + cursor;
        uint32_t size = rd32(cmd + 4u);
        if (rd32(cmd) == LC_ID_DYLIB) {
            uint32_t name = size >= 24u ? rd32(cmd + 8u) : 0u;
            if (id || name < 24u || name >= size || !memchr(cmd + name, 0, size - name))
                return fail(error, cap, "invalid or duplicate LC_ID_DYLIB");
            id = (const char *)(cmd + name);
        }
        cursor += size;
    }
    for (size_t i = 0u; id && i < sizeof(HOST_LIBRARIES) / sizeof(HOST_LIBRARIES[0]); ++i)
        host |= !strcmp(id, HOST_LIBRARIES[i]);
    if (!host) return 0;
    cursor = 32u;
    for (uint32_t i = 0u; i < image->load_commands; ++i) {
        const uint8_t *cmd = image->bytes + cursor;
        uint32_t size = rd32(cmd + 4u);
        cursor += size;
        if (rd32(cmd) != LC_SEGMENT_64) continue;
        {
            uint64_t seg_vm = rd64(cmd + 24u), seg_off = rd64(cmd + 40u), seg_file = rd64(cmd + 48u);
            uint32_t prot = rd32(cmd + 60u), sections = rd32(cmd + 64u);
            for (uint32_t k = 0u; k < sections; ++k) {
                const uint8_t *sec = cmd + 72u + (size_t)k * 80u; /* bounded by macho parse */
                uint64_t addr = rd64(sec + 32u), length = rd64(sec + 40u);
                uint64_t file = rd32(sec + 48u);
                uint32_t flags = rd32(sec + 64u);
                size_t mapping;
                uint64_t at;
                const ios27_cache_part_input *part;
                if (!(flags & SECTION_ATTR_INSTRUCTIONS) || !length) continue;
                if ((flags & 0xffu) || prot != 5u || addr % 4u || length % 4u ||
                    addr < seg_vm || !span(addr - seg_vm, length, seg_file) ||
                    file < seg_off || !span(file - seg_off, length, seg_file) ||
                    addr - seg_vm != file - seg_off)
                    return fail(error, cap, "invalid simulator host code section");
                if (out->count == IOS27_CACHE_MAX_PLACEHOLDER_RANGES ||
                    length > MAX_PLACEHOLDER_SCAN - out->zero_bytes)
                    return fail(error, cap, "simulator host code inspection limit exceeded");
                if (ios27_cache_locate(info, addr, length, &mapping, &at) ||
                    info->mappings[mapping].part >= info->part_count)
                    return fail(error, cap, "simulator host code is outside the cache mappings");
                part = &parts[info->mappings[mapping].part];
                if (!part->bytes || !span(at, length, part->size))
                    return fail(error, cap, "simulator host code is outside its cache part");
                for (uint64_t b = 0u; b < length && all_zero; ++b)
                    all_zero = part->bytes[at + b] == 0u;
                out->start[out->count] = addr;
                out->end[out->count++] = addr + length;
                out->zero_bytes += length;
            }
        }
    }
    if (!all_zero) memset(out, 0, sizeof(*out));
    return 0;
}


/* Phase 27j: does [address, address + bytes) lie inside one section of the
 * given S_* type? Load commands were bounded by ios27_macho_parse_commands. */
static int in_section_type(const uint8_t *bytes, uint32_t commands, uint64_t address,
                           uint64_t length, uint32_t type) {
    size_t cursor = 32u;
    for (uint32_t i = 0u; i < commands; ++i) {
        const uint8_t *cmd = bytes + cursor;
        uint32_t size = rd32(cmd + 4u);
        cursor += size;
        if (rd32(cmd) != LC_SEGMENT_64) continue;
        for (uint32_t k = 0u, n = rd32(cmd + 64u); k < n; ++k) {
            const uint8_t *sec = cmd + 72u + (size_t)k * 80u;
            uint64_t start = rd64(sec + 32u), size64 = rd64(sec + 40u);
            if ((rd32(sec + 64u) & 0xffu) == type && address >= start &&
                address - start <= size64 && length <= size64 - (address - start))
                return 1;
        }
    }
    return 0;
}

static int in_placeholder(const ios27_cache_placeholders *p, uint64_t address) {
    for (size_t i = 0u; i < p->count; ++i)
        if (address >= p->start[i] && address <= UINT64_MAX - 4u && address + 4u <= p->end[i])
            return 1;
    return 0;
}

int ios27_cache_host_placeholders(const ios27_cache_info *info,
                                  const ios27_cache_part_input *parts, size_t part_count,
                                  uint32_t index, ios27_cache_placeholders *out,
                                  char *error, size_t cap) {
    ios27_cache_image_view *image;
    int result;
    if (!out) return fail(error, cap, "invalid placeholder output");
    memset(out, 0, sizeof(*out));
    image = malloc(sizeof(*image));
    if (!image) return fail(error, cap, "out of memory");
    result = ios27_cache_inspect_image(info, parts, part_count, index, image, error, cap);
    if (!result) result = view_placeholders(info, parts, image, out, error, cap);
    free(image);
    if (result) memset(out, 0, sizeof(*out));
    else if (error && cap) error[0] = '\0';
    return result;
}

typedef struct {
    uint32_t index;
    const char *name;
} frame;

typedef struct {
    const ios27_cache_info *info;
    const ios27_cache_part_input *parts;
    size_t part_count;
    ios27_cache_image_view scratch;
    ios27_cache_placeholders placeholders;
    size_t steps;
    frame path[IOS27_CACHE_RESOLVE_MAX_DEPTH];
    ios27_cache_symbol *out;
    char *error;
    size_t cap;
} resolver;

static int is_dependency(uint32_t cmd) {
    return cmd == IOS27_DYLD_LC_LOAD_DYLIB || cmd == IOS27_DYLD_LC_LOAD_WEAK_DYLIB ||
           cmd == IOS27_DYLD_LC_REEXPORT_DYLIB || cmd == IOS27_DYLD_LC_LOAD_UPWARD_DYLIB ||
           cmd == IOS27_DYLD_LC_LAZY_LOAD_DYLIB;
}

/* Next dependency command at or after *cursor (command index *seen). The
 * image bytes were bounded by ios27_macho_parse_commands. */
static int next_dependency(const uint8_t *bytes, uint32_t commands, size_t *cursor,
                           uint32_t *seen, uint32_t *kind, const char **path) {
    while (*seen < commands) {
        uint32_t cmd = rd32(bytes + *cursor), size = rd32(bytes + *cursor + 4u);
        size_t at = *cursor;
        *cursor += size;
        ++*seen;
        if (!is_dependency(cmd)) continue;
        {
            uint32_t name = rd32(bytes + at + 8u);
            if (size < 24u || name < 24u || name >= size ||
                !memchr(bytes + at + name, 0, size - name) || !bytes[at + name])
                return -1;
            *kind = cmd;
            *path = (const char *)(bytes + at + name);
            return 1;
        }
    }
    return 0;
}

static int resolve_at(resolver *r, uint32_t index, const char *name, uint32_t depth);

static int follow(resolver *r, const char *path, const char *name, uint32_t depth) {
    uint32_t target;
    if (ios27_cache_find_image(r->info, r->parts[0].bytes, r->parts[0].size, path, &target)) {
        if (!r->out->missing_image) r->out->missing_image = path;
        return 1;
    }
    return resolve_at(r, target, name, depth + 1u);
}

static int resolve_at(resolver *r, uint32_t index, const char *name, uint32_t depth) {
    ios27_cache_export entry;
    const uint8_t *bytes;
    uint32_t commands, seen = 0u, kind;
    size_t cursor = 32u;
    const char *path;
    int found;
    if (depth >= IOS27_CACHE_RESOLVE_MAX_DEPTH)
        return fail(r->error, r->cap, "reexport depth limit exceeded");
    if (++r->steps > IOS27_CACHE_RESOLVE_MAX_STEPS)
        return fail(r->error, r->cap, "reexport search step limit exceeded");
    for (uint32_t i = 0u; i < depth; ++i)
        if (r->path[i].index == index && !strcmp(r->path[i].name, name)) return 1;
    r->path[depth].index = index;
    r->path[depth].name = name;
    if (ios27_cache_inspect_image(r->info, r->parts, r->part_count, index, &r->scratch,
                                  r->error, r->cap))
        return -1;
    bytes = r->scratch.bytes;
    commands = r->scratch.load_commands;
    found = lookup_in_view(r->info, r->parts, &r->scratch, name, &entry, r->error, r->cap);
    if (found < 0) return -1;
    if (!found && (entry.flags & EXPORT_REEXPORT)) {
        /* An explicit reexport names its provider; dyld does not fall back. */
        for (uint64_t ordinal = 0u;;) {
            int more = next_dependency(bytes, commands, &cursor, &seen, &kind, &path);
            if (more < 0) return fail(r->error, r->cap, "invalid cached dependency command");
            if (!more) return fail(r->error, r->cap, "exports trie reexport ordinal outside dylib table");
            if (++ordinal == entry.value) break;
        }
        return follow(r, path, *entry.imported ? entry.imported : name, depth);
    }
    if (!found) {
        ios27_cache_symbol *out = r->out;
        const ios27_segment *segments = r->scratch.macho.segments;
        uint64_t base = r->scratch.address;
        unsigned absolute = (entry.flags & EXPORT_KIND_MASK) == EXPORT_KIND_ABSOLUTE;
        uint64_t checks[2];
        unsigned count = 0u;
        out->provider = index;
        out->hops = depth;
        out->flags = entry.flags;
        out->offset = entry.value;
        out->name = name;
        if (absolute) {
            out->address = entry.value;
        } else {
            if (entry.value > UINT64_MAX - base)
                return fail(r->error, r->cap, "export offset overflows the image address");
            out->address = base + entry.value;
            checks[count++] = out->address;
            if (entry.flags & EXPORT_STUB_RESOLVER) {
                if (entry.resolver > UINT64_MAX - base)
                    return fail(r->error, r->cap, "export resolver overflows the image address");
                out->resolver_address = base + entry.resolver;
                checks[count++] = out->resolver_address;
            }
        }
        /* A thread-local export names its 24-byte TLV descriptor. */
        if ((entry.flags & EXPORT_KIND_MASK) == 1u &&
            !in_section_type(bytes, commands, out->address, TLV_DESCRIPTOR_BYTES,
                             S_THREAD_LOCAL_VARIABLES))
            return fail(r->error, r->cap, "thread-local export is not a TLV descriptor");
        for (unsigned c = 0u; c < count; ++c) {
            unsigned inside = 0u;
            for (size_t s = 0u; s < r->scratch.macho.segment_count && !inside; ++s)
                inside = checks[c] >= segments[s].vmaddr &&
                         checks[c] - segments[s].vmaddr < segments[s].vmsize;
            if (!inside)
                return fail(r->error, r->cap, "export target is outside the provider's segments");
        }
        if (ios27_cache_image(r->info, r->parts[0].bytes, r->parts[0].size, index, NULL,
                              &out->provider_path, r->error, r->cap))
            return -1;
        if ((entry.flags & EXPORT_KIND_MASK) == EXPORT_KIND_REGULAR) {
            if (view_placeholders(r->info, r->parts, &r->scratch, &r->placeholders,
                                  r->error, r->cap))
                return -1;
            /* Same test as the Python audit: the exported (stub) address. */
            out->host_placeholder = (unsigned)in_placeholder(&r->placeholders, out->address);
        }
        return 0;
    }
    /* Not exported here: search re-exported dylibs in load-command order. */
    for (;;) {
        int more = next_dependency(bytes, commands, &cursor, &seen, &kind, &path);
        if (more < 0) return fail(r->error, r->cap, "invalid cached dependency command");
        if (!more) return 1;
        if (kind != IOS27_DYLD_LC_REEXPORT_DYLIB) continue;
        /* The recursion reuses scratch; bytes/cursor stay valid because they
         * borrow the caller's part buffers, not the scratch view. */
        found = follow(r, path, name, depth);
        if (found != 1) return found;
    }
}

int ios27_cache_resolve_symbol(const ios27_cache_info *info,
                               const ios27_cache_part_input *parts, size_t part_count,
                               uint32_t index, const char *name,
                               ios27_cache_symbol *out, char *error, size_t cap) {
    resolver *r;
    int result;
    if (!out) return fail(error, cap, "invalid cache symbol output");
    memset(out, 0, sizeof(*out));
    out->requested = index;
    if (!info || !parts || part_count != info->part_count || !valid_name(name))
        return fail(error, cap, "invalid cache symbol request");
    r = calloc(1u, sizeof(*r));
    if (!r) return fail(error, cap, "out of memory");
    r->info = info;
    r->parts = parts;
    r->part_count = part_count;
    r->out = out;
    r->error = error;
    r->cap = cap;
    result = resolve_at(r, index, name, 0u);
    free(r);
    if (result) {
        const char *missing = result == 1 ? out->missing_image : NULL;
        memset(out, 0, sizeof(*out));
        out->requested = index;
        out->missing_image = missing;
        if (result == 1 && error && cap) error[0] = '\0';
    } else {
        out->requested = index;
        if (error && cap) error[0] = '\0';
    }
    return result;
}

/* ---- phase 27f: binding chained imports against the cache ---------------- */

#include "ios27/macho.h"

#define MAX_DEPENDENCIES 4096u

static int dependency_table(const uint8_t *file, size_t size,
                            const char *paths[MAX_DEPENDENCIES],
                            size_t *count, unsigned *arm64e, char *error, size_t cap) {
    ios27_macho_info macho;
    size_t cursor = 32u;
    uint32_t seen = 0u, kind;
    const char *path;
    int more;
    *count = 0u;
    if (ios27_macho_parse(file, size, &macho, error, cap)) return -1;
    *arm64e = (macho.cpusubtype & 0xffu) == 2u;
    while ((more = next_dependency(file, rd32(file + 16u), &cursor, &seen, &kind, &path)) == 1) {
        if (*count == MAX_DEPENDENCIES)
            return fail(error, cap, "too many image dependencies");
        paths[(*count)++] = path;
    }
    return more < 0 ? fail(error, cap, "invalid image dependency command") : 0;
}

#include "ios27/exports.h" /* IOS27_EXPORT_WEAK_DEFINITION */

/* One definition found during a self/flat/weak search. */
typedef struct {
    unsigned found, in_client, weak;
    uint32_t provider, hops;
    uint64_t flags, unslid, value;
    unsigned placeholder;
    const char *dependency;
    const char *defined_name;
} candidate;

/* Locate a standalone client's export trie by file offset. 1: none. */
static int client_trie(const uint8_t *file, size_t size, trie_view *out, char *error, size_t cap) {
    size_t cursor = 32u;
    uint32_t off = 0u, len = 0u;
    unsigned seen_modern = 0u, seen_legacy = 0u;
    uint32_t legacy_off = 0u, legacy_len = 0u;
    memset(out, 0, sizeof(*out));
    for (uint32_t i = 0u; i < rd32(file + 16u); ++i) { /* bounded by ios27_macho_parse */
        uint32_t cmd = rd32(file + cursor), cmdsize = rd32(file + cursor + 4u);
        if (cmd == LC_DYLD_EXPORTS_TRIE) {
            if (seen_modern++ || cmdsize < 16u)
                return fail(error, cap, "invalid or duplicate client exports trie command");
            off = rd32(file + cursor + 8u);
            len = rd32(file + cursor + 12u);
        } else if (cmd == LC_DYLD_INFO || cmd == LC_DYLD_INFO_ONLY) {
            if (seen_legacy++ || cmdsize < 48u)
                return fail(error, cap, "invalid or duplicate client dyld info command");
            legacy_off = rd32(file + cursor + 40u);
            legacy_len = rd32(file + cursor + 44u);
        }
        cursor += cmdsize;
    }
    if (!seen_modern) { off = legacy_off; len = legacy_len; }
    if (!len) return 1;
    if (len > MAX_TRIE_BYTES || !span(off, len, size))
        return fail(error, cap, "client exports trie exceeds the image");
    out->bytes = file + off;
    out->size = len;
    return 0;
}

/* Client's own definition. 0 found, 1 absent, 2 unsupported, -1 malformed. */
static int lookup_client(const uint8_t *file, const trie_view *trie, const char *name,
                         uint64_t load_base, uint64_t text_base, candidate *c,
                         char *error, size_t cap) {
    ios27_cache_export e;
    int r;
    memset(c, 0, sizeof(*c));
    if (!trie->size) return 1;
    r = trie_lookup(trie, name, &e, error, cap);
    if (r) return r;
    if (e.flags & (EXPORT_REEXPORT | EXPORT_STUB_RESOLVER)) return 2;
    c->found = c->in_client = 1u;
    c->weak = (e.flags & IOS27_EXPORT_WEAK_DEFINITION) != 0u;
    c->flags = e.flags;
    if ((e.flags & EXPORT_KIND_MASK) == EXPORT_KIND_ABSOLUTE) {
        c->unslid = c->value = e.value;
        return 0;
    }
    /* Trie offsets are relative to the Mach-O header (__TEXT), which is the
     * lowest file-backed segment; load_base is its runtime address. */
    if (e.value > UINT64_MAX - text_base || e.value > UINT64_MAX - load_base)
        return fail(error, cap, "client export address overflows");
    c->unslid = text_base + e.value;
    c->value = load_base + e.value;
    if ((e.flags & EXPORT_KIND_MASK) == 1u &&
        !in_section_type(file, rd32(file + 16u), c->unslid, TLV_DESCRIPTOR_BYTES,
                         S_THREAD_LOCAL_VARIABLES))
        return fail(error, cap, "client thread-local export is not a TLV descriptor");
    return 0;
}

static int lookup_dependency(const ios27_cache_info *info, const ios27_cache_part_input *parts,
                             size_t part_count, const char *path, const char *name,
                             uint64_t slide, ios27_cache_symbol *sym, candidate *c,
                             char *error, size_t cap) {
    uint32_t index;
    int found;
    memset(c, 0, sizeof(*c));
    c->dependency = path;
    if (ios27_cache_find_image(info, parts[0].bytes, parts[0].size, path, &index)) return 1;
    found = ios27_cache_resolve_symbol(info, parts, part_count, index, name, sym, error, cap);
    if (found) return found;
    c->found = 1u;
    c->provider = sym->provider;
    c->hops = sym->hops;
    c->flags = sym->flags;
    c->unslid = sym->address;
    c->placeholder = sym->host_placeholder;
    c->defined_name = sym->name;
    c->weak = (sym->flags & IOS27_EXPORT_WEAK_DEFINITION) != 0u;
    if ((sym->flags & 3u) == 2u) {
        c->value = sym->address;
    } else if (sym->address > UINT64_MAX - slide) {
        return fail(error, cap, "slid cache address overflows");
    } else {
        c->value = sym->address + slide;
    }
    return 0;
}

static int client_bases(const uint8_t *file, size_t size, uint64_t *preferred,
                        uint64_t *text, uint32_t *filetype, char *error, size_t cap) {
    ios27_macho_info m;
    unsigned have = 0u, have_text = 0u;
    if (ios27_macho_parse(file, size, &m, error, cap)) return -1;
    for (size_t i = 0u; i < m.segment_count; ++i) {
        if (m.segments[i].filesize && (!have || m.segments[i].vmaddr < *preferred)) {
            *preferred = m.segments[i].vmaddr;
            have = 1u;
        }
        if (!strcmp(m.segments[i].name, "__TEXT")) {
            *text = m.segments[i].vmaddr;
            have_text = 1u;
        }
    }
    if (!have || !have_text || *text != *preferred)
        return fail(error, cap, "client __TEXT must be its lowest file-backed segment");
    *filetype = m.filetype;
    return 0;
}

/* Resolve one import (two-level ordinal, name, weak bit) for a client.
 * 0 on success with b filled (any status), -1 on malformed input. */
typedef struct {
    const ios27_cache_info *info;
    const ios27_cache_part_input *parts;
    size_t part_count;
    const uint8_t *file;
    const trie_view *own;
    const char *const *paths;
    size_t dependencies;
    uint64_t slide, load_base, text;
    uint32_t filetype;
    ios27_cache_symbol *sym;
    const ios27_cache_overrides *overrides; /* phase 27n, may be NULL */
} import_context;

/* LC_ID_DYLIB of an inspected cached image, or NULL. Commands were bounded
 * by ios27_macho_parse_commands. */
static const char *image_install_name(const ios27_cache_image_view *image) {
    size_t cursor = 32u;
    for (uint32_t i = 0u; i < image->load_commands; ++i) {
        const uint8_t *cmd = image->bytes + cursor;
        uint32_t size = rd32(cmd + 4u);
        if (rd32(cmd) == LC_ID_DYLIB && size >= 24u) {
            uint32_t name = rd32(cmd + 8u);
            if (name >= 24u && name < size && memchr(cmd + name, 0, size - name))
                return (const char *)(cmd + name);
        }
        cursor += size;
    }
    return NULL;
}

/* Phase 27n: retarget a placeholder result whose provider install name
 * (LC_ID_DYLIB, the key 27g classifies on) and defined name match. */
static int apply_override(const import_context *x, ios27_cache_import_binding *b,
                          const char *defined_name, char *error, size_t cap) {
    static ios27_cache_image_view image;
    const char *install;
    if (!x->overrides || b->status != IOS27_CACHE_BIND_HOST_PLACEHOLDER || b->in_client)
        return 0;
    if (ios27_cache_inspect_image(x->info, x->parts, x->part_count, b->provider, &image,
                                  error, cap))
        return -1;
    install = image_install_name(&image);
    if (!install) return 0;
    for (size_t i = 0u; i < x->overrides->count; ++i) {
        const ios27_cache_override *o = &x->overrides->entries[i];
        if (strcmp(o->provider, install) || strcmp(o->symbol, defined_name)) continue;
        b->status = IOS27_CACHE_BIND_OVERRIDDEN;
        b->value = o->address;
        if (x->overrides->hits) ++x->overrides->hits[i];
        return 0;
    }
    return 0;
}

static int resolve_import(const import_context *x, int32_t ordinal, const char *name,
                          unsigned weak, ios27_cache_import_binding *b,
                          char *error, size_t cap) {
    const ios27_cache_info *info = x->info;
    const ios27_cache_part_input *parts = x->parts;
    size_t part_count = x->part_count, dependencies = x->dependencies;
    const uint8_t *file = x->file;
    const trie_view own = *x->own;
    const char *const *paths = x->paths;
    uint64_t slide = x->slide, load_base = x->load_base, text = x->text;
    uint32_t filetype = x->filetype;
    ios27_cache_symbol *sym = x->sym;
    uint32_t index;
    int found;
    memset(b, 0, sizeof(*b));
    if (ordinal <= 0) {
        candidate best, c;
        int r = 0;
        unsigned self_only = ordinal == 0 || ordinal == -1;
        memset(&best, 0, sizeof(best));
        if (ordinal == -1 && filetype != 2u) {
            r = 2; /* no main executable to search */
        } else {
            r = lookup_client(file, &own, name, load_base, text, &c, error, cap);
            if (r == 0) best = c;
            for (size_t d = 0u; !self_only && r != -1 && r != 2 && d < dependencies &&
                                !(best.found && (ordinal == -2 || !best.weak)); ++d) {
                r = lookup_dependency(info, parts, part_count, paths[d], name, slide,
                                      sym, &c, error, cap);
                if (r == 0 && (!best.found || (best.weak && !c.weak))) best = c;
            }
            if (r == 1 || (r == 0 && !best.found)) r = 1;
            if (best.found && r != -1 && r != 2) r = 0;
        }
        if (r < 0) return -1;
        if (r == 2) {
            b->status = IOS27_CACHE_BIND_UNSUPPORTED;
        } else if (r == 1) {
            b->status = IOS27_CACHE_BIND_MISSING;
        } else {
            b->status = best.placeholder ? IOS27_CACHE_BIND_HOST_PLACEHOLDER
                                         : IOS27_CACHE_BIND_RESOLVED;
            b->in_client = best.in_client;
            b->provider = best.provider;
            b->hops = best.hops;
            b->flags = best.flags;
            b->unslid = best.unslid;
            b->value = best.value;
            b->dependency = best.dependency;
            if (apply_override(x, b, best.defined_name ? best.defined_name : name, error, cap))
                return -1;
        }
    } else if ((size_t)ordinal > dependencies) {
        return fail(error, cap, "chained import ordinal outside the dependency table");
    } else {
        b->dependency = paths[ordinal - 1];
        if (ios27_cache_find_image(info, parts[0].bytes, parts[0].size, b->dependency, &index)) {
            b->status = IOS27_CACHE_BIND_MISSING;
            b->missing_image = b->dependency;
        } else if ((found = ios27_cache_resolve_symbol(info, parts, part_count, index,
                                                       name, sym, error, cap)) < 0) {
            return -1;
        } else if (found) {
            b->status = IOS27_CACHE_BIND_MISSING;
            b->missing_image = sym->missing_image;
        } else {
            b->status = sym->host_placeholder ? IOS27_CACHE_BIND_HOST_PLACEHOLDER
                                              : IOS27_CACHE_BIND_RESOLVED;
            b->provider = sym->provider;
            b->hops = sym->hops;
            b->flags = sym->flags;
            b->unslid = sym->address;
            if ((sym->flags & 3u) == 2u) {
                b->value = sym->address;
            } else if (sym->address > UINT64_MAX - slide) {
                return fail(error, cap, "slid cache address overflows");
            } else {
                b->value = sym->address + slide;
            }
            if (apply_override(x, b, sym->name, error, cap)) return -1;
        }
    }
    if (b->status == IOS27_CACHE_BIND_MISSING && weak)
        b->status = IOS27_CACHE_BIND_WEAK_MISSING;
    return 0;
}

int ios27_cache_overrides_validate(const ios27_cache_overrides *o, char *error, size_t cap) {
    if (!o || (o->count && !o->entries) || o->count > IOS27_CACHE_MAX_OVERRIDES ||
        o->region_count > IOS27_CACHE_MAX_OVERRIDE_REGIONS || (o->region_count && !o->regions) ||
        (o->count && !o->region_count))
        return fail(error, cap, "invalid override table");
    for (size_t r = 0u; r < o->region_count; ++r)
        if (!o->regions[r].size || o->regions[r].start > UINT64_MAX - o->regions[r].size)
            return fail(error, cap, "invalid override region");
    for (size_t i = 0u; i < o->count; ++i) {
        const ios27_cache_override *e = &o->entries[i];
        unsigned host = 0u, inside = 0u;
        if (!e->provider || !e->symbol || !valid_name(e->symbol))
            return fail(error, cap, "override names are empty or too long");
        for (size_t h = 0u; h < sizeof(HOST_LIBRARIES) / sizeof(HOST_LIBRARIES[0]); ++h)
            host |= !strcmp(e->provider, HOST_LIBRARIES[h]);
        if (!host) return fail(error, cap, "override provider is not a simulator host library");
        for (size_t r = 0u; r < o->region_count && !inside; ++r)
            inside = e->address >= o->regions[r].start &&
                     e->address - o->regions[r].start < o->regions[r].size;
        if (!inside) return fail(error, cap, "override address is outside every declared region");
        for (size_t j = 0u; j < i; ++j)
            if (!strcmp(o->entries[j].provider, e->provider) &&
                !strcmp(o->entries[j].symbol, e->symbol))
                return fail(error, cap, "duplicate override");
    }
    if (o->hits) memset(o->hits, 0, o->count * sizeof(*o->hits));
    if (error && cap) error[0] = '\0';
    return 0;
}

int ios27_cache_bind_plan(const ios27_cache_info *info,
                          const ios27_cache_part_input *parts, size_t part_count,
                          const uint8_t *file, size_t size,
                          const ios27_chained_plan *plan, uint64_t slide,
                          ios27_cache_bindings *out, char *error, size_t cap) {
    uint64_t preferred = 0u, text = 0u;
    uint32_t filetype;
    if (!out) return fail(error, cap, "invalid cache binding output");
    memset(out, 0, sizeof(*out));
    if (!file || client_bases(file, size, &preferred, &text, &filetype, error, cap)) {
        if (!file) return fail(error, cap, "invalid cache binding request");
        return -1;
    }
    return ios27_cache_bind_plan_at(info, parts, part_count, file, size, plan, slide,
                                    preferred, out, error, cap);
}

int ios27_cache_bind_plan_at(const ios27_cache_info *info,
                             const ios27_cache_part_input *parts, size_t part_count,
                             const uint8_t *file, size_t size,
                             const ios27_chained_plan *plan, uint64_t slide,
                             uint64_t load_base,
                             ios27_cache_bindings *out, char *error, size_t cap) {
    const char *paths[MAX_DEPENDENCIES]; /* 32 KiB of stack */
    size_t dependencies;
    unsigned arm64e_client = 0u, need_exports = 0u;
    uint64_t preferred = 0u, text = 0u;
    uint32_t filetype = 0u;
    ios27_cache_symbol *sym;
    trie_view own;
    int result = 0;
    if (!out) return fail(error, cap, "invalid cache binding output");
    memset(out, 0, sizeof(*out));
    if (!info || !parts || part_count != info->part_count || !file || !plan ||
        plan->import_count > IOS27_CHAINED_MAX_IMPORTS || plan->count > IOS27_CHAINED_MAX_PATCHES)
        return fail(error, cap, "invalid cache binding request");
    if (slide > info->max_slide) return fail(error, cap, "slide exceeds the cache max_slide");
    if (dependency_table(file, size, paths, &dependencies, &arm64e_client, error, cap) ||
        client_bases(file, size, &preferred, &text, &filetype, error, cap))
        return -1;
    if (arm64e_client && !info->arm64e)
        return fail(error, cap, "an arm64e image cannot bind against an arm64 cache");
    for (size_t i = 0u; i < plan->count; ++i) {
        if (!plan->patches[i].is_bind) continue;
        if (plan->patches[i].import_index >= plan->import_count)
            return fail(error, cap, "chained bind names an import outside the table");
        out->is_used[plan->patches[i].import_index] = 1u;
    }
    for (size_t i = 0u; i < plan->import_count; ++i)
        need_exports |= plan->imports[i].ordinal <= 0;
    memset(&own, 0, sizeof(own));
    if (need_exports && client_trie(file, size, &own, error, cap) < 0) return -1;
    sym = malloc(sizeof(*sym));
    if (!sym) return fail(error, cap, "out of memory");
    out->plan = plan;
    out->slide = slide;
    out->load_base = load_base;
    out->import_count = plan->import_count;
    for (size_t i = 0u; i < plan->import_count; ++i) {
        const ios27_chained_import *imp = &plan->imports[i];
        ios27_cache_import_binding *b = &out->imports[i];
        if (!imp->symbol[0] || !memchr(imp->symbol, 0, sizeof(imp->symbol))) {
            free(sym);
            memset(out, 0, sizeof(*out));
            return fail(error, cap, "invalid chained import name");
        }
        {
            import_context x = {info, parts, part_count, file, &own, paths, dependencies,
                                slide, load_base, text, filetype, sym, NULL};
            if (resolve_import(&x, imp->ordinal, imp->symbol, imp->weak_import, b, error, cap)) {
                free(sym);
                memset(out, 0, sizeof(*out));
                return -1;
            }
        }
        if (!out->is_used[i]) continue;
        ++out->used;
        switch (b->status) {
        case IOS27_CACHE_BIND_RESOLVED:
            ++out->resolved;
            out->tlv += (b->flags & 3u) == 1u;
            break;
        case IOS27_CACHE_BIND_WEAK_MISSING: ++out->weak_missing; break;
        case IOS27_CACHE_BIND_MISSING: ++out->missing; result = 1; break;
        case IOS27_CACHE_BIND_HOST_PLACEHOLDER: ++out->host_placeholder; result = 1; break;
        default: ++out->unsupported; result = 1; break;
        }
    }
    free(sym);
    if (error && cap) error[0] = '\0';
    return result;
}

#define LC_DYLD_CHAINED_FIXUPS 0x80000034u

typedef int (*census_value_fn)(void *context, uint32_t index, int64_t addend,
                               const ios27_cache_import_binding *binding);

static int census_impl(const ios27_cache_info *info,
                       const ios27_cache_part_input *parts, size_t part_count,
                       const uint8_t *file, size_t size, uint64_t slide,
                       int have_base, uint64_t load_base,
                       const ios27_cache_overrides *overrides,
                       ios27_cache_census_row row, void *context,
                       census_value_fn value_fn, void *value_context,
                       ios27_cache_census *out, char *error, size_t cap);

int ios27_cache_import_census(const ios27_cache_info *info,
                              const ios27_cache_part_input *parts, size_t part_count,
                              const uint8_t *file, size_t size, uint64_t slide,
                              ios27_cache_census_row row, void *context,
                              ios27_cache_census *out, char *error, size_t cap) {
    return census_impl(info, parts, part_count, file, size, slide, 0, 0u, NULL, row, context,
                       NULL, NULL, out, error, cap);
}

int ios27_cache_import_census_with(const ios27_cache_info *info,
                                   const ios27_cache_part_input *parts, size_t part_count,
                                   const uint8_t *file, size_t size, uint64_t slide,
                                   const ios27_cache_overrides *overrides,
                                   ios27_cache_census_row row, void *context,
                                   ios27_cache_census *out, char *error, size_t cap) {
    if (out) memset(out, 0, sizeof(*out));
    if (overrides && ios27_cache_overrides_validate(overrides, error, cap)) return -1;
    return census_impl(info, parts, part_count, file, size, slide, 0, 0u, overrides, row,
                       context, NULL, NULL, out, error, cap);
}

static int census_impl(const ios27_cache_info *info,
                       const ios27_cache_part_input *parts, size_t part_count,
                       const uint8_t *file, size_t size, uint64_t slide,
                       int have_base, uint64_t load_base,
                       const ios27_cache_overrides *overrides,
                       ios27_cache_census_row row, void *context,
                       census_value_fn value_fn, void *value_context,
                       ios27_cache_census *out, char *error, size_t cap) {
    const char *paths[MAX_DEPENDENCIES]; /* 32 KiB of stack */
    size_t dependencies, cursor = 32u;
    unsigned arm64e_client = 0u, seen = 0u;
    uint64_t preferred = 0u, text = 0u;
    uint32_t filetype = 0u, dataoff = 0u, datasize = 0u;
    const uint8_t *payload;
    uint32_t imports_off, symbols_off, count, format, width;
    ios27_cache_symbol *sym;
    trie_view own;
    if (!out) return fail(error, cap, "invalid census output");
    memset(out, 0, sizeof(*out));
    if (!info || !parts || part_count != info->part_count || !file)
        return fail(error, cap, "invalid census request");
    if (slide > info->max_slide) return fail(error, cap, "slide exceeds the cache max_slide");
    if (dependency_table(file, size, paths, &dependencies, &arm64e_client, error, cap) ||
        client_bases(file, size, &preferred, &text, &filetype, error, cap))
        return -1;
    if (arm64e_client && !info->arm64e)
        return fail(error, cap, "an arm64e image cannot bind against an arm64 cache");
    if (have_base) preferred = load_base;
    for (uint32_t i = 0u; i < rd32(file + 16u); ++i) { /* bounded by ios27_macho_parse */
        uint32_t cmd = rd32(file + cursor), cmdsize = rd32(file + cursor + 4u);
        if (cmd == LC_DYLD_CHAINED_FIXUPS) {
            if (seen++ || cmdsize < 16u) return fail(error, cap, "duplicate chained fixups command");
            dataoff = rd32(file + cursor + 8u);
            datasize = rd32(file + cursor + 12u);
        } else if ((cmd == LC_DYLD_INFO || cmd == LC_DYLD_INFO_ONLY) && cmdsize >= 48u) {
            out->classic_bind_bytes = (size_t)rd32(file + cursor + 20u) +
                                      rd32(file + cursor + 28u) + rd32(file + cursor + 36u);
        }
        cursor += cmdsize;
    }
    if (!seen) {
        if (error && cap) error[0] = '\0';
        return 0;
    }
    if (datasize < 28u || !span(dataoff, datasize, size))
        return fail(error, cap, "chained fixups payload outside the image");
    payload = file + dataoff;
    imports_off = rd32(payload + 8u);
    symbols_off = rd32(payload + 12u);
    count = rd32(payload + 16u);
    format = rd32(payload + 20u);
    width = format == 1u ? 4u : format == 2u ? 8u : format == 3u ? 16u : 0u;
    if (rd32(payload) || !width || rd32(payload + 24u) || count > IOS27_CACHE_CENSUS_MAX_IMPORTS ||
        !span(imports_off, (uint64_t)count * width, datasize) || symbols_off > datasize ||
        (count && symbols_off == datasize))
        return fail(error, cap, "unsupported or invalid chained import table");
    memset(&own, 0, sizeof(own));
    if (client_trie(file, size, &own, error, cap) < 0) return -1;
    sym = malloc(sizeof(*sym));
    if (!sym) return fail(error, cap, "out of memory");
    for (uint32_t i = 0u; i < count; ++i) {
        const uint8_t *entry = payload + imports_off + (size_t)i * width;
        uint64_t raw = width == 16u ? ((uint64_t)rd32(entry) | ((uint64_t)rd32(entry + 4u) << 32u))
                                    : rd32(entry);
        int32_t ordinal;
        unsigned weak;
        uint64_t name_off;
        int64_t addend = 0;
        const char *name;
        const uint8_t *nul;
        ios27_cache_import_binding b;
        if (width == 16u) {
            uint32_t o = (uint32_t)(raw & 0xffffu);
            if ((raw >> 17u) & 0x7fffu) goto malformed;
            ordinal = o > 0xfff0u ? (int32_t)o - 0x10000 : (int32_t)o;
            weak = (unsigned)((raw >> 16u) & 1u);
            name_off = raw >> 32u;
            addend = (int64_t)((uint64_t)rd32(entry + 8u) | ((uint64_t)rd32(entry + 12u) << 32u));
        } else {
            uint32_t o = (uint32_t)(raw & 0xffu);
            ordinal = o > 0xf0u ? (int32_t)o - 0x100 : (int32_t)o;
            weak = (unsigned)((raw >> 8u) & 1u);
            name_off = raw >> 9u;
            if (width == 8u) addend = (int32_t)rd32(entry + 4u);
        }
        if (ordinal < -3 || name_off >= datasize - symbols_off) goto malformed;
        name = (const char *)payload + symbols_off + name_off;
        nul = memchr(name, 0, datasize - symbols_off - name_off);
        if (!nul || nul == (const uint8_t *)name ||
            (size_t)(nul - (const uint8_t *)name) >= IOS27_CACHE_SYMBOL_NAME_MAX)
            goto malformed;
        {
            import_context x = {info, parts, part_count, file, &own, paths, dependencies,
                                slide, preferred, text, filetype, sym, overrides};
            if (resolve_import(&x, ordinal, name, weak, &b, error, cap)) {
                free(sym);
                memset(out, 0, sizeof(*out));
                return -1;
            }
        }
        ++out->imports;
        out->per_ordinal_special += ordinal <= 0;
        switch (b.status) {
        case IOS27_CACHE_BIND_RESOLVED:
            ++out->resolved;
            out->tlv += (b.flags & 3u) == 1u;
            break;
        case IOS27_CACHE_BIND_WEAK_MISSING: ++out->weak_missing; break;
        case IOS27_CACHE_BIND_MISSING: ++out->missing; break;
        case IOS27_CACHE_BIND_HOST_PLACEHOLDER: ++out->host_placeholder; break;
        case IOS27_CACHE_BIND_OVERRIDDEN: ++out->overridden; break;
        default: ++out->unsupported; break;
        }
        if (value_fn && value_fn(value_context, i, addend, &b)) {
            free(sym);
            memset(out, 0, sizeof(*out));
            return fail(error, cap, "census value table refused an import");
        }
        if (row && row(context, i, ordinal, weak, name, &b)) {
            free(sym);
            memset(out, 0, sizeof(*out));
            return fail(error, cap, "census stopped by the row callback");
        }
    }
    free(sym);
    if (error && cap) error[0] = '\0';
    return 0;
malformed:
    free(sym);
    memset(out, 0, sizeof(*out));
    return fail(error, cap, "malformed chained import entry");
}

int ios27_cache_bind_resolver(void *context, const char *symbol,
                              int32_t ordinal, uint64_t *address) {
    const ios27_cache_bindings *b = context;
    if (!b || !b->plan || !symbol || !address || b->import_count != b->plan->import_count)
        return -1;
    for (size_t i = 0u; i < b->import_count; ++i) {
        const ios27_chained_import *imp = &b->plan->imports[i];
        if (imp->ordinal != ordinal || strcmp(imp->symbol, symbol)) continue;
        if (b->imports[i].status != IOS27_CACHE_BIND_RESOLVED) return -1;
        *address = b->imports[i].value;
        return 0;
    }
    return -1;
}

static int bind_apply_common(const ios27_cache_info *info,
                             const ios27_cache_part_input *parts, size_t part_count,
                             uint8_t *copy, size_t size, const ios27_macho_info *macho,
                             const ios27_chained_plan *plan, uint64_t slide,
                             uint64_t load_base, ios27_arm64e_signer signer,
                             void *signer_context, ios27_cache_bindings *out,
                             char *error, size_t cap);

int ios27_cache_bind_apply(const ios27_cache_info *info,
                           const ios27_cache_part_input *parts, size_t part_count,
                           uint8_t *copy, size_t size, const ios27_macho_info *macho,
                           const ios27_chained_plan *plan, uint64_t slide,
                           uint64_t load_base, ios27_cache_bindings *out,
                           char *error, size_t cap) {
    return bind_apply_common(info, parts, part_count, copy, size, macho, plan, slide,
                             load_base, NULL, NULL, out, error, cap);
}

static int bind_apply_common(const ios27_cache_info *info,
                             const ios27_cache_part_input *parts, size_t part_count,
                             uint8_t *copy, size_t size, const ios27_macho_info *macho,
                             const ios27_chained_plan *plan, uint64_t slide,
                             uint64_t load_base, ios27_arm64e_signer signer,
                             void *signer_context, ios27_cache_bindings *out,
                             char *error, size_t cap) {
    int planned = ios27_cache_bind_plan_at(info, parts, part_count, copy, size, plan, slide,
                                           load_base, out, error, cap);
    if (planned < 0) return -1;
    if (planned) return fail(error, cap, out->missing
                             ? "a required import is not provided by the cache"
                             : out->host_placeholder
                             ? "an import resolves into zero-filled simulator host code"
                             : "an import needs an unsupported self re-export or resolver");
    if (!signer)
        return ios27_chained_apply(copy, size, macho, plan, load_base,
                                   ios27_cache_bind_resolver, out, error, cap);
    return ios27_chained_apply_signed(copy, size, macho, plan, load_base,
                                      ios27_cache_bind_resolver, out, signer,
                                      signer_context, error, cap);
}

int ios27_cache_bind_apply_signed(const ios27_cache_info *info,
                                  const ios27_cache_part_input *parts, size_t part_count,
                                  uint8_t *copy, size_t size, const ios27_macho_info *macho,
                                  const ios27_chained_plan *plan, uint64_t slide,
                                  uint64_t load_base,
                                  ios27_arm64e_signer signer, void *signer_context,
                                  ios27_cache_bindings *out, char *error, size_t cap) {
    if (!signer) {
        if (out) memset(out, 0, sizeof(*out));
        return fail(error, cap, "arm64e cache binding requires a signer");
    }
    return bind_apply_common(info, parts, part_count, copy, size, macho, plan, slide,
                             load_base, signer, signer_context, out, error, cap);
}

int ios27_cache_bind_check_mapped(const ios27_cache_bindings *b,
                                  const ios27_cache_mapped *m,
                                  size_t *checked, char *error, size_t cap) {
    size_t n = 0u;
    if (checked) *checked = 0u;
    if (!b || !m || !m->count || m->count > IOS27_CACHE_MAX_MAPPINGS ||
        b->import_count > IOS27_CHAINED_MAX_IMPORTS)
        return fail(error, cap, "invalid live binding check");
    if (m->slide != b->slide)
        return fail(error, cap, "bindings were planned for a different slide than the mapping");
    for (size_t i = 0u; i < b->import_count; ++i) {
        const ios27_cache_import_binding *x = &b->imports[i];
        unsigned inside = 0u;
        if (!b->is_used[i] || x->status != IOS27_CACHE_BIND_RESOLVED || x->in_client ||
            (x->flags & EXPORT_KIND_MASK) == EXPORT_KIND_ABSOLUTE)
            continue;
        for (size_t r = 0u; r < m->count && !inside; ++r) {
            uint64_t start = (uint64_t)(uintptr_t)m->regions[r].address;
            inside = x->value >= start && x->value - start < m->regions[r].size;
        }
        if (!inside) return fail(error, cap, "a bound address is outside the live cache mapping");
        ++n;
    }
    if (checked) *checked = n;
    if (error && cap) error[0] = '\0';
    return 0;
}

static int bind_image_impl(const ios27_cache_info *info,
                           const ios27_cache_part_input *parts, size_t part_count,
                           uint8_t *copy, size_t size, const ios27_macho_info *macho,
                           uint64_t slide, uint64_t load_base,
                           ios27_arm64e_signer signer, void *signer_context,
                           const ios27_cache_mapped *mapped, size_t *checked,
                           const ios27_cache_overrides *overrides,
                           ios27_cache_census *census, size_t *applied,
                           char *error, size_t cap);

/* ---- phase 27k: loading a client next to the live cache mapping ---------- */

#if defined(__linux__)
#include <sys/mman.h>
#include <unistd.h>

static int count_fixup(void *context, const ios27_chained_patch *patch, uint64_t slot) {
    (void)patch; (void)slot;
    ++*(size_t *)context;
    return 0;
}

void ios27_cache_client_unload(ios27_cache_client *c) {
    if (!c) return;
    if (c->base && c->size) (void)munmap(c->base, c->size);
    memset(c, 0, sizeof(*c));
}

/* Same /proc/self/maps rule as the cache mapping: exact r/w bits, never x. */
static int client_maps_confirm(uintptr_t start, size_t size, int prot) {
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
            (perms[1] == 'w') != ((prot & PROT_WRITE) != 0) || perms[2] != '-') {
            fclose(f);
            return -1;
        }
        cursor = (uintptr_t)hi;
    }
    fclose(f);
    return cursor >= end ? 0 : -1;
}

int ios27_cache_client_load(const ios27_cache_info *info,
                            const ios27_cache_part_input *parts, size_t part_count,
                            const ios27_cache_mapped *mapped,
                            const uint8_t *file, size_t size,
                            ios27_arm64e_signer signer, void *signer_context,
                            ios27_cache_client *out, ios27_cache_bindings *bindings,
                            char *error, size_t cap) {
    static ios27_chained_plan plan;
    ios27_macho_info macho;
    long host_page = sysconf(_SC_PAGESIZE);
    uint64_t low = UINT64_MAX, high = 0u, page;
    uint8_t *copy = NULL, *base;
    unsigned arm64e;
    int rc;
    size_t checked = 0u;
    if (!out || !bindings) return fail(error, cap, "invalid client load output");
    memset(out, 0, sizeof(*out));
    if (!info || !parts || !mapped || !mapped->count || !file || host_page <= 0)
        return fail(error, cap, "invalid client load request");
    page = (uint64_t)host_page;
    if (ios27_macho_parse(file, size, &macho, error, cap)) return -1;
    if (macho.encrypted) return fail(error, cap, "encrypted client image");
    for (size_t i = 0u; i < macho.segment_count; ++i) {
        const ios27_segment *s = &macho.segments[i];
        if (!s->vmsize || (!s->initprot && !s->filesize)) continue;
        if (s->vmaddr % page || s->vmsize % page || s->fileoff % page)
            return fail(error, cap, "client segments must be host-page aligned");
        for (size_t j = 0u; j < i; ++j) {
            const ios27_segment *t = &macho.segments[j];
            if (!t->vmsize || (!t->initprot && !t->filesize)) continue;
            if (s->vmaddr < t->vmaddr + t->vmsize && t->vmaddr < s->vmaddr + s->vmsize)
                return fail(error, cap, "client segments overlap");
        }
        if (s->vmaddr < low) low = s->vmaddr;
        if (s->vmaddr + s->vmsize > high) high = s->vmaddr + s->vmsize;
    }
    if (low == UINT64_MAX || high - low > IOS27_CACHE_CLIENT_MAX_SPAN)
        return fail(error, cap, "client has no mappable segments or exceeds the span limit");
    /* The chained applier's load_base is relative to the lowest file-backed
     * segment; the fixture rules (27i) already require that to be __TEXT. */
    arm64e = (macho.cpusubtype & 0xffu) == 2u;
    /* Phase 27m: images past the 256-entry plan (or with ADDEND64 imports)
     * take the uncapped walk + census path instead. */
    out->uncapped = (arm64e ? ios27_chained_parse_arm64e : ios27_chained_parse)(
                        file, size, &macho, &plan, error, cap) != 0;
    if (out->uncapped) {
        uint32_t imports;
        static char walk_error[192];
        if (ios27_chained_walk(file, size, &macho, arm64e, count_fixup, &out->fixups, &imports,
                               walk_error, sizeof(walk_error))) {
            if (error && cap) snprintf(error, cap, "%s", walk_error);
            memset(out, 0, sizeof(*out));
            return -1;
        }
    }
    copy = malloc(size);
    if (!copy) return fail(error, cap, "out of memory");
    memcpy(copy, file, size);
    base = mmap(NULL, (size_t)(high - low), PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) {
        free(copy);
        return fail(error, cap, "client reservation failed");
    }
    out->base = base;
    out->size = (size_t)(high - low);
    out->preferred_base = low;
    memset(bindings, 0, sizeof(*bindings));
    if (out->uncapped) {
        size_t fixups = 0u;
        rc = arm64e && !signer ? fail(error, cap, "arm64e client load requires a signer")
                               : bind_image_impl(info, parts, part_count, copy, size, &macho,
                                                 mapped->slide, (uint64_t)(uintptr_t)base,
                                                 signer, signer_context, mapped, &checked,
                                                 NULL, &out->census, &fixups, error, cap);
        if (!rc && fixups != out->fixups) rc = fail(error, cap, "fixup count changed between walks");
    } else
    rc = arm64e ? (signer ? ios27_cache_bind_apply_signed(info, parts, part_count, copy, size,
                                                          &macho, &plan, mapped->slide,
                                                          (uint64_t)(uintptr_t)base, signer,
                                                          signer_context, bindings, error, cap)
                          : fail(error, cap, "arm64e client load requires a signer"))
                : ios27_cache_bind_apply(info, parts, part_count, copy, size, &macho, &plan,
                                         mapped->slide, (uint64_t)(uintptr_t)base, bindings,
                                         error, cap);
    if (!rc && !out->uncapped) {
        rc = ios27_cache_bind_check_mapped(bindings, mapped, &checked, error, cap);
        out->fixups = plan.count;
    }
    for (size_t i = 0u; !rc && i < macho.segment_count; ++i) {
        const ios27_segment *s = &macho.segments[i];
        uint8_t *at;
        int prot;
        if (!s->vmsize || (!s->initprot && !s->filesize)) continue;
        at = base + (s->vmaddr - low);
        memcpy(at, copy + s->fileoff, (size_t)s->filesize); /* bounded by macho parse */
        prot = (int)(s->initprot & 3u);
        out->exec_withheld += (s->initprot & 4u) != 0u;
        memcpy(out->segments[out->segment_count].name, s->name, sizeof(s->name));
        out->segments[out->segment_count].address = at;
        out->segments[out->segment_count].size = (size_t)s->vmsize;
        out->segments[out->segment_count++].prot = prot;
    }
    for (size_t i = 0u; !rc && i < out->segment_count; ++i)
        if (mprotect(out->segments[i].address, out->segments[i].size,
                     out->segments[i].prot ? out->segments[i].prot : PROT_NONE))
            rc = fail(error, cap, "client mprotect failed");
    for (size_t i = 0u; !rc && i < out->segment_count; ++i)
        if (out->segments[i].prot &&
            client_maps_confirm((uintptr_t)out->segments[i].address, out->segments[i].size,
                                out->segments[i].prot))
            rc = fail(error, cap, "/proc/self/maps does not match the client mapping plan");
    free(copy);
    if (rc) {
        ios27_cache_client_unload(out);
        memset(bindings, 0, sizeof(*bindings));
        return -1;
    }
    if (error && cap) error[0] = '\0';
    return 0;
}
#else
void ios27_cache_client_unload(ios27_cache_client *c) {
    if (c) memset(c, 0, sizeof(*c));
}
int ios27_cache_client_load(const ios27_cache_info *info,
                            const ios27_cache_part_input *parts, size_t part_count,
                            const ios27_cache_mapped *mapped,
                            const uint8_t *file, size_t size,
                            ios27_arm64e_signer signer, void *signer_context,
                            ios27_cache_client *out, ios27_cache_bindings *bindings,
                            char *error, size_t cap) {
    (void)info; (void)parts; (void)part_count; (void)mapped; (void)file; (void)size;
    (void)signer; (void)signer_context; (void)bindings;
    if (out) memset(out, 0, sizeof(*out));
    return fail(error, cap, "client loading requires Linux");
}
#endif

/* ---- phase 27m: uncapped binding (walk + census values) ------------------ */

typedef struct {
    uint32_t count;
    uint8_t *state;    /* 0 bind value, 1 weak-missing, 2 refuse */
    uint64_t *value;
    const ios27_cache_mapped *mapped; /* when set, cache targets must be inside it */
    size_t checked;
} value_table;

static int record_value(void *opaque, uint32_t index, int64_t addend,
                        const ios27_cache_import_binding *b) {
    value_table *t = opaque;
    if (index >= t->count) return -1;
    if (b->status == IOS27_CACHE_BIND_RESOLVED || b->status == IOS27_CACHE_BIND_OVERRIDDEN) {
        uint64_t v = b->value;
        if (t->mapped && b->status == IOS27_CACHE_BIND_RESOLVED && !b->in_client && (b->flags & EXPORT_KIND_MASK) != EXPORT_KIND_ABSOLUTE) {
            unsigned inside = 0u;
            for (size_t r = 0u; r < t->mapped->count && !inside; ++r) {
                uint64_t start = (uint64_t)(uintptr_t)t->mapped->regions[r].address;
                inside = v >= start && v - start < t->mapped->regions[r].size;
            }
            if (!inside) return -1;
            ++t->checked;
        }
        uint64_t magnitude = addend >= 0 ? (uint64_t)addend : (uint64_t)(-(addend + 1)) + 1u;
        if (addend >= 0 ? v > UINT64_MAX - magnitude : v < magnitude) return -1;
        t->value[index] = addend >= 0 ? v + magnitude : v - magnitude;
        t->state[index] = 0u;
    } else {
        t->state[index] = b->status == IOS27_CACHE_BIND_WEAK_MISSING ? 1u : 2u;
    }
    return 0;
}

static int table_bind(void *opaque, uint32_t import_index, uint64_t *value) {
    const value_table *t = opaque;
    if (import_index >= t->count || t->state[import_index] == 2u) return -1;
    if (t->state[import_index] == 1u) return 1;
    *value = t->value[import_index];
    return 0;
}

static int bind_image_impl(const ios27_cache_info *info,
                           const ios27_cache_part_input *parts, size_t part_count,
                           uint8_t *copy, size_t size, const ios27_macho_info *macho,
                           uint64_t slide, uint64_t load_base,
                           ios27_arm64e_signer signer, void *signer_context,
                           const ios27_cache_mapped *mapped, size_t *checked,
                           const ios27_cache_overrides *overrides,
                           ios27_cache_census *census, size_t *applied,
                           char *error, size_t cap);

int ios27_cache_bind_image(const ios27_cache_info *info,
                           const ios27_cache_part_input *parts, size_t part_count,
                           uint8_t *copy, size_t size, const ios27_macho_info *macho,
                           uint64_t slide, uint64_t load_base,
                           ios27_arm64e_signer signer, void *signer_context,
                           ios27_cache_census *census, size_t *applied,
                           char *error, size_t cap) {
    return bind_image_impl(info, parts, part_count, copy, size, macho, slide, load_base,
                           signer, signer_context, NULL, NULL, NULL, census, applied, error, cap);
}

static int bind_image_impl(const ios27_cache_info *info,
                           const ios27_cache_part_input *parts, size_t part_count,
                           uint8_t *copy, size_t size, const ios27_macho_info *macho,
                           uint64_t slide, uint64_t load_base,
                           ios27_arm64e_signer signer, void *signer_context,
                           const ios27_cache_mapped *mapped, size_t *checked,
                           const ios27_cache_overrides *overrides,
                           ios27_cache_census *census, size_t *applied,
                           char *error, size_t cap) {
    value_table t = {0u, NULL, NULL, mapped, 0u};
    uint8_t *pristine;
    unsigned arm64e;
    uint32_t imports = 0u;
    int rc;
    if (applied) *applied = 0u;
    if (!census) return fail(error, cap, "invalid census output");
    memset(census, 0, sizeof(*census));
    if (!copy || !macho) return fail(error, cap, "invalid image bind request");
    arm64e = (macho->cpusubtype & 0xffu) == 2u;
    if (arm64e && !signer) return fail(error, cap, "arm64e image binding requires a signer");
    /* The census reads names and the trie from the bytes the walk will see;
     * work from a pristine snapshot so a failure leaves copy untouched. */
    pristine = malloc(size);
    if (!pristine) return fail(error, cap, "out of memory");
    memcpy(pristine, copy, size);
    {
        size_t cursor = 32u;
        for (uint32_t i = 0u; i < rd32(pristine + 16u) && cursor + 16u <= size; ++i) {
            if (rd32(pristine + cursor) == LC_DYLD_CHAINED_FIXUPS) {
                uint32_t off = rd32(pristine + cursor + 8u), len = rd32(pristine + cursor + 12u);
                if (len >= 28u && span(off, len, size)) imports = rd32(pristine + off + 16u);
            }
            cursor += rd32(pristine + cursor + 4u);
        }
    }
    if (imports > IOS27_CACHE_CENSUS_MAX_IMPORTS) {
        free(pristine);
        return fail(error, cap, "too many chained imports");
    }
    t.count = imports;
    t.state = calloc(imports ? imports : 1u, 1u);
    t.value = calloc(imports ? imports : 1u, sizeof(*t.value));
    if (!t.state || !t.value) {
        rc = fail(error, cap, "out of memory");
        goto out;
    }
    if (overrides && ios27_cache_overrides_validate(overrides, error, cap)) {
        rc = -1;
        goto out;
    }
    rc = census_impl(info, parts, part_count, pristine, size, slide, 1, load_base, overrides,
                     NULL, NULL, record_value, &t, census, error, cap);
    if (rc && mapped && error && strstr(error, "census value table refused"))
        rc = fail(error, cap, "a bound address is outside the live cache mapping");
    if (!rc && census->imports != imports)
        rc = fail(error, cap, "census and import table disagree");
    if (checked) *checked = t.checked;
    if (!rc && (census->missing || census->unsupported || census->host_placeholder))
        rc = fail(error, cap, census->missing ? "a required import is not provided by the cache"
                              : census->host_placeholder
                              ? "an import resolves into zero-filled simulator host code"
                              : "an import needs an unsupported self re-export or resolver");
    if (!rc)
        rc = ios27_chained_apply_walk(copy, size, macho, arm64e, load_base, table_bind, &t,
                                      signer, signer_context, applied, error, cap);
out:
    free(t.state);
    free(t.value);
    free(pristine);
    if (rc) memset(census, 0, sizeof(*census));
    return rc;
}

int ios27_cache_bind_image_with(const ios27_cache_info *info,
                                const ios27_cache_part_input *parts, size_t part_count,
                                uint8_t *copy, size_t size, const ios27_macho_info *macho,
                                uint64_t slide, uint64_t load_base,
                                const ios27_cache_overrides *overrides,
                                ios27_arm64e_signer signer, void *signer_context,
                                ios27_cache_census *census, size_t *applied,
                                char *error, size_t cap) {
    return bind_image_impl(info, parts, part_count, copy, size, macho, slide, load_base,
                           signer, signer_context, NULL, NULL, overrides, census, applied,
                           error, cap);
}

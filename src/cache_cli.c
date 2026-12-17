/* `ios27 cache-info`: read-only dyld shared cache summary (phase 27b).
 * Files are mapped PROT_READ/MAP_PRIVATE; nothing is executed or written. */
#include "cache_cli.h"
#include "ios27/dyld_cache.h"
#include "ios27/dyld_paths.h"
#include "ios27/inventory.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    void *map;
    size_t size;
    int fd;
} mapped_file;

static int map_file(const char *path, mapped_file *out) {
    struct stat st;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    out->map = NULL;
    out->size = 0u;
    out->fd = -1;
    if (fd < 0) return -1;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        (uint64_t)st.st_size > (uint64_t)SIZE_MAX) {
        close(fd);
        return -1;
    }
    out->size = (size_t)st.st_size;
    out->map = mmap(NULL, out->size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (out->map == MAP_FAILED) {
        out->map = NULL;
        close(fd);
        return -1;
    }
    out->fd = fd; /* kept open for --map */
    return 0;
}

static void hex(const uint8_t *p, size_t n) {
    for (size_t i = 0u; i < n; ++i) printf("%02x", p[i]);
}

static const char *prot(uint32_t p, char *buf) {
    buf[0] = (p & 1u) ? 'r' : '-';
    buf[1] = (p & 2u) ? 'w' : '-';
    buf[2] = (p & 4u) ? 'x' : '-';
    buf[3] = '\0';
    return buf;
}

static const char *dependency_kind(uint32_t command) {
    switch (command) {
    case IOS27_DYLD_LC_LOAD_DYLIB: return "load";
    case IOS27_DYLD_LC_LOAD_WEAK_DYLIB: return "weak";
    case IOS27_DYLD_LC_REEXPORT_DYLIB: return "reexport";
    case IOS27_DYLD_LC_LOAD_UPWARD_DYLIB: return "upward";
    case IOS27_DYLD_LC_LAZY_LOAD_DYLIB: return "lazy";
    default: return "unknown";
    }
}

static void report_dependency_path(const char *path) {
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p) {
        if (*p < 0x20u || *p > 0x7eu || *p == '\\')
            printf("\\x%02x", (unsigned)*p);
        else
            putchar(*p);
    }
}

static int report_dependencies(const ios27_cache_info *info,
                                const ios27_cache_part_input *parts,
                                const ios27_cache_image_view *image,
                                uint32_t index, const char *path) {
    ios27_inventory inventory;
    char error[192];
    size_t cached = 0u;
    if (ios27_inventory_parse_commands(image->bytes, image->size, &inventory,
                                        error, sizeof(error))) {
        fprintf(stderr, "invalid cached Mach-O dependencies: %s\n", error);
        return -1;
    }
    for (size_t i = 0u; i < inventory.imports_count; ++i) {
        const ios27_import *import = &inventory.imports[i];
        uint32_t match;
        printf("image-dep: ordinal=%zu kind=%s", i + 1u, dependency_kind(import->command));
        if (!ios27_cache_find_image(info, parts[0].bytes, parts[0].size, import->path, &match)) {
            ++cached;
            printf(" cache=present index=%u", match);
        } else {
            printf(" cache=unmatched");
        }
        fputs(" path=", stdout);
        report_dependency_path(import->path);
        putchar('\n');
    }
    printf("image-deps: index=%u total=%zu cached=%zu unmatched=%zu path=%s\n",
           index, inventory.imports_count, cached, inventory.imports_count - cached, path);
    return 0;
}

static const char *export_kind(uint64_t flags) {
    if (flags & 0x10u) return "resolver";
    switch (flags & 3u) {
    case 1u: return "thread-local";
    case 2u: return "absolute";
    default: return "regular";
    }
}

/* `--resolve IMAGE SYMBOL`: metadata only, unslid addresses, nothing called. */
static int report_symbol(const ios27_cache_info *info,
                         const ios27_cache_part_input *parts, const char *path,
                         const char *symbol) {
    ios27_cache_symbol found;
    char error[192];
    uint32_t index;
    int result;
    if (ios27_cache_find_image(info, parts[0].bytes, parts[0].size, path, &index)) {
        fprintf(stderr, "cache image not found: %s\n", path);
        return -1;
    }
    result = ios27_cache_resolve_symbol(info, parts, info->part_count, index, symbol,
                                        &found, error, sizeof(error));
    if (result < 0) {
        fprintf(stderr, "invalid cached exports: %s\n", error);
        return -1;
    }
    if (result == 1) {
        printf("symbol: status=absent from=%u name=%s", index, symbol);
        if (found.missing_image) {
            fputs(" missing_image=", stdout);
            report_dependency_path(found.missing_image);
        }
        putchar('\n');
        return 0;
    }
    printf("symbol: status=resolved from=%u provider=%u hops=%u kind=%s address=0x%" PRIx64,
           index, found.provider, found.hops, export_kind(found.flags), found.address);
    if (found.resolver_address)
        printf(" resolver=0x%" PRIx64, found.resolver_address);
    printf(" defined_as=%s provider_path=%s\n", found.name, found.provider_path);
    return 0;
}

static const char *bind_status(uint32_t status) {
    switch (status) {
    case IOS27_CACHE_BIND_RESOLVED: return "resolved";
    case IOS27_CACHE_BIND_WEAK_MISSING: return "weak-missing";
    case IOS27_CACHE_BIND_MISSING: return "missing";
    case IOS27_CACHE_BIND_HOST_PLACEHOLDER: return "host-placeholder";
    case IOS27_CACHE_BIND_OVERRIDDEN: return "overridden";
    default: return "unsupported";
    }
}

/* `--bind-image FILE`: plan a standalone image's chained imports against the
 * cache and apply them to a private heap copy. The file is never written. */
static uint64_t process_signer(uint64_t value, uint64_t modifier, unsigned key, void *context) {
    (void)context;
    return ios27_arm64e_hw_sign(value, modifier, key);
}

static ios27_cache_bindings bindings;

static int report_binds(const ios27_cache_info *info,
                        const ios27_cache_part_input *parts, const char *path,
                        uint64_t slide) {
    static ios27_chained_plan plan;
    unsigned arm64e;
    ios27_macho_info macho;
    mapped_file file;
    uint8_t *copy = NULL;
    char error[192];
    int status = -1, planned, have_base = 0;
    size_t written = 0u;
    uint64_t load_base = 0u;
    if (map_file(path, &file)) {
        fprintf(stderr, "could not map image: %s\n", path);
        return -1;
    }
    if (ios27_macho_parse(file.map, file.size, &macho, error, sizeof(error))) {
        fprintf(stderr, "invalid chained image: %s\n", error);
        goto out;
    }
    arm64e = (macho.cpusubtype & 0xffu) == 2u;
    if ((arm64e ? ios27_chained_parse_arm64e : ios27_chained_parse)(
            file.map, file.size, &macho, &plan, error, sizeof(error))) {
        fprintf(stderr, "invalid chained image: %s\n", error);
        goto out;
    }
    planned = ios27_cache_bind_plan(info, parts, info->part_count, file.map, file.size,
                                    &plan, slide, &bindings, error, sizeof(error));
    if (planned < 0) {
        fprintf(stderr, "invalid cache binding: %s\n", error);
        goto out;
    }
    for (size_t i = 0u; i < plan.import_count; ++i) {
        const ios27_cache_import_binding *b = &bindings.imports[i];
        printf("bind-import: index=%zu used=%u status=%s ordinal=%d", i,
               (unsigned)bindings.is_used[i], bind_status(b->status), plan.imports[i].ordinal);
        if ((b->status == IOS27_CACHE_BIND_RESOLVED ||
             b->status == IOS27_CACHE_BIND_HOST_PLACEHOLDER) && b->in_client)
            printf(" provider=self value=0x%" PRIx64, b->value);
        else if (b->status == IOS27_CACHE_BIND_RESOLVED ||
                 b->status == IOS27_CACHE_BIND_HOST_PLACEHOLDER)
            printf(" provider=%u hops=%u value=0x%" PRIx64, b->provider, b->hops, b->value);
        if (b->missing_image) {
            fputs(" missing_image=", stdout);
            report_dependency_path(b->missing_image);
        }
        printf(" name=%s\n", plan.imports[i].symbol);
    }
    printf("bind-plan: imports=%zu used=%zu resolved=%zu weak_missing=%zu missing=%zu "
           "unsupported=%zu host_placeholder=%zu slide=0x%" PRIx64 "\n", bindings.import_count,
           bindings.used, bindings.resolved, bindings.weak_missing, bindings.missing,
           bindings.unsupported, bindings.host_placeholder, slide);
    if (planned) {
        puts(bindings.missing || bindings.unsupported
             ? "bind-apply: refused, the cache does not provide every required import"
             : "bind-apply: refused, imports resolve into zero-filled simulator host code");
        status = 0;
        goto out;
    }
    for (size_t i = 0u; i < macho.segment_count; ++i) {
        const ios27_segment *seg = &macho.segments[i];
        if (seg->filesize && (!have_base || seg->vmaddr < load_base)) {
            load_base = seg->vmaddr;
            have_base = 1;
        }
    }
    copy = malloc(file.size);
    if (!copy) goto out;
    memcpy(copy, file.map, file.size);
    if (arm64e && !ios27_arm64e_pac_available()) {
        /* Never sign with forged keys: report the plan and stop. */
        puts("bind-apply: refused, arm64e authenticated binds need hardware PAC");
        status = 0;
        goto out;
    }
    if (arm64e ? ios27_cache_bind_apply_signed(info, parts, info->part_count, copy, file.size,
                                               &macho, &plan, slide, load_base, process_signer,
                                               NULL, &bindings, error, sizeof(error))
               : ios27_cache_bind_apply(info, parts, info->part_count, copy, file.size, &macho,
                                        &plan, slide, load_base, &bindings, error, sizeof(error))) {
        fprintf(stderr, "cache bind apply failed: %s\n", error);
        goto out;
    }
    for (size_t i = 0u; i < file.size; ++i) written += copy[i] != ((const uint8_t *)file.map)[i];
    printf("bind-apply: %zu chained slots in a private copy at preferred base 0x%" PRIx64
           " (%zu bytes changed), image file unchanged\n", plan.count, load_base, written);
    status = 0;
out:
    free(copy);
    munmap(file.map, file.size);
    close(file.fd);
    return status;
}

/* `--map --load-client FILE`: map the client next to the live cache with
 * its fixups applied and no executable pages, report, then unload. Only
 * hardware PAC keys sign arm64e clients. */
static int report_client(const ios27_cache_info *info, const ios27_cache_part_input *parts,
                         const ios27_cache_mapped *mapped, const char *path) {
    static ios27_cache_client client;
    static ios27_cache_bindings loaded;
    mapped_file file;
    char error[192];
    int arm64e, status = -1;
    if (map_file(path, &file)) {
        fprintf(stderr, "could not map image: %s\n", path);
        return -1;
    }
    arm64e = file.size >= 12u && (((const uint8_t *)file.map)[8] & 0xffu) == 2u;
    if (arm64e && !ios27_arm64e_pac_available()) {
        puts("client-load: refused, arm64e authenticated binds need hardware PAC");
        status = 0;
        goto out;
    }
    if (ios27_cache_client_load(info, parts, info->part_count, mapped, file.map, file.size,
                                arm64e ? process_signer : NULL, NULL, &client, &loaded,
                                error, sizeof(error))) {
        fprintf(stderr, "client load failed: %s\n", error);
        goto out;
    }
    printf("client-load: %zu segments, %zu bytes at %p (preferred 0x%" PRIx64 "), "
           "%zu imports bound, %zu fixups%s, exec withheld from %zu segments, "
           "/proc/self/maps verified\n",
           client.segment_count, client.size, client.base, client.preferred_base,
           client.uncapped ? client.census.resolved : loaded.resolved, client.fixups,
           client.uncapped ? " (uncapped)" : "", client.exec_withheld);
    ios27_cache_client_unload(&client);
    puts("client-load: client released");
    status = 0;
out:
    munmap(file.map, file.size);
    close(file.fd);
    return status;
}

typedef struct {
    FILE *out;
    size_t limit, shown;
} census_rows;

static int census_row(void *context, size_t index, int32_t ordinal, unsigned weak,
                      const char *name, const ios27_cache_import_binding *b) {
    census_rows *rows = context;
    if (b->status == IOS27_CACHE_BIND_RESOLVED || rows->shown >= rows->limit) return 0;
    ++rows->shown;
    fprintf(rows->out, "census-import: index=%zu ordinal=%d weak=%u status=%s", index, ordinal,
            weak, bind_status(b->status));
    if (b->missing_image) {
        fputs(" missing_image=", rows->out);
        report_dependency_path(b->missing_image);
    }
    fprintf(rows->out, " name=%s\n", name);
    return 0;
}

/* `--census FILE`: classify every chained import of a (possibly large, real)
 * image against the cache. Prints unresolved rows (up to --census-rows) and
 * one summary line. Binds nothing. */
/* `--override-names FILE`: one "provider symbol" pair per line. A census run
 * with it answers "how many host placeholders would these replacements
 * cover?" without loading any replacement: every listed pair gets a
 * placeholder address in a reserved, never-mapped range, so nothing can be
 * bound or called through it. Lines starting with '#' are comments. */
#define OVERRIDE_PROBE_BASE UINT64_C(0xfff0000000000000)

static ios27_cache_override probe_entries[IOS27_CACHE_MAX_OVERRIDES];
static size_t probe_hits[IOS27_CACHE_MAX_OVERRIDES];
static char probe_text[IOS27_CACHE_MAX_OVERRIDES][2][IOS27_CACHE_SYMBOL_NAME_MAX];

static int load_override_names(const char *path, ios27_cache_overrides *o,
                               ios27_cache_override_region *region) {
    FILE *f = fopen(path, "r");
    char line[2 * IOS27_CACHE_SYMBOL_NAME_MAX + 8];
    size_t n = 0u;
    if (!f) {
        fprintf(stderr, "could not open override names: %s\n", path);
        return -1;
    }
    while (fgets(line, sizeof(line), f)) {
        char *provider = strtok(line, " \t\r\n"), *symbol;
        if (!provider || provider[0] == '#') continue;
        symbol = strtok(NULL, " \t\r\n");
        if (!symbol || strtok(NULL, " \t\r\n") || n == IOS27_CACHE_MAX_OVERRIDES ||
            strlen(provider) >= IOS27_CACHE_SYMBOL_NAME_MAX ||
            strlen(symbol) >= IOS27_CACHE_SYMBOL_NAME_MAX) {
            fprintf(stderr, "invalid override names line %zu\n", n + 1u);
            fclose(f);
            return -1;
        }
        strcpy(probe_text[n][0], provider);
        strcpy(probe_text[n][1], symbol);
        probe_entries[n].provider = probe_text[n][0];
        probe_entries[n].symbol = probe_text[n][1];
        probe_entries[n].address = OVERRIDE_PROBE_BASE + 16u * n;
        ++n;
    }
    fclose(f);
    region->start = OVERRIDE_PROBE_BASE;
    region->size = 16u * (n ? n : 1u);
    o->entries = probe_entries;
    o->count = n;
    o->regions = region;
    o->region_count = 1u;
    o->hits = probe_hits;
    return 0;
}

static int report_census(const ios27_cache_info *info, const ios27_cache_part_input *parts,
                         const char *path, uint64_t slide, size_t limit,
                         const char *override_names) {
    ios27_cache_overrides overrides;
    ios27_cache_override_region region;
    ios27_cache_census census;
    census_rows rows = {stdout, limit, 0u};
    mapped_file file;
    char error[192];
    int status = -1;
    if (map_file(path, &file)) {
        fprintf(stderr, "could not map image: %s\n", path);
        return -1;
    }
    if (override_names && load_override_names(override_names, &overrides, &region)) goto out;
    if (ios27_cache_import_census_with(info, parts, info->part_count, file.map, file.size, slide,
                                       override_names ? &overrides : NULL,
                                       census_row, &rows, &census, error, sizeof(error))) {
        fprintf(stderr, "census failed: %s\n", error);
        goto out;
    }
    printf("census: imports=%zu resolved=%zu tlv=%zu weak_missing=%zu missing=%zu "
           "unsupported=%zu host_placeholder=%zu special_ordinals=%zu classic_bind_bytes=%zu",
           census.imports, census.resolved, census.tlv, census.weak_missing, census.missing,
           census.unsupported, census.host_placeholder, census.per_ordinal_special,
           census.classic_bind_bytes);
    if (override_names) printf(" overridden=%zu", census.overridden);
    putchar('\n');
    if (override_names) {
        size_t unused = 0u;
        for (size_t i = 0u; i < overrides.count; ++i) {
            if (probe_hits[i]) continue;
            ++unused;
            printf("override-unused: provider=%s symbol=%s\n", probe_entries[i].provider,
                   probe_entries[i].symbol);
        }
        printf("override-probe: entries=%zu covered_imports=%zu unused_entries=%zu "
               "remaining_placeholders=%zu (probe only: nothing bound)\n",
               overrides.count, census.overridden, unused, census.host_placeholder);
    }
    status = 0;
out:
    munmap(file.map, file.size);
    close(file.fd);
    return status;
}

static int report_image(const ios27_cache_info *info,
                         const ios27_cache_part_input *parts, const char *path,
                         int dependencies) {
    ios27_cache_image_view image;
    char error[192];
    uint32_t index;
    if (ios27_cache_find_image(info, parts[0].bytes, parts[0].size, path, &index)) {
        fprintf(stderr, "cache image not found: %s\n", path);
        return -1;
    }
    if (ios27_cache_inspect_image(info, parts, info->part_count, index, &image,
                                  error, sizeof(error))) {
        fprintf(stderr, "invalid cached Mach-O: %s\n", error);
        return -1;
    }
    if (dependencies) return report_dependencies(info, parts, &image, index, path);
    printf("image-info: index=%u address=0x%" PRIx64 " part=%u fileoff=0x%" PRIx64
           " header_bytes=%zu commands=%u filetype=%u subtype=0x%x platform=%u segments=%zu path=%s\n",
           index, image.address, image.part, image.file_offset, image.size,
           image.load_commands, image.macho.filetype, image.macho.cpusubtype,
           image.macho.platform, image.macho.segment_count, path);
    return 0;
}

int ios27_cache_info_cli(int argc, char **argv) {
    static ios27_cache_info info;
    mapped_file files[IOS27_CACHE_MAX_PARTS];
    ios27_cache_part_input parts[IOS27_CACHE_MAX_PARTS];
    char error[192] = "";
    const char *patch_image = NULL;
    const char *image_path = NULL;
    const char *dependency_path = NULL;
    const char *resolve_image = NULL, *resolve_symbol = NULL;
    const char *bind_image = NULL, *load_client = NULL, *census_image = NULL;
    size_t census_limit = 20u;
    const char *override_names = NULL;
    long images_limit = 16;
    int validate = 0, patch_info = 0, validate_patches = 0, map = 0, status = 1;
    unsigned long long slide = 0u;
    size_t opened = 0u;
    memset(files, 0, sizeof(files));
    for (size_t i = 0u; i < IOS27_CACHE_MAX_PARTS; ++i) files[i].fd = -1;
    for (int i = 3; i < argc; ++i) {
        if (!strcmp(argv[i], "--validate-slide")) {
            validate = 1;
        } else if (!strcmp(argv[i], "--patch-info")) {
            patch_info = 1;
        } else if (!strcmp(argv[i], "--validate-patches")) {
            validate_patches = 1;
        } else if (!strcmp(argv[i], "--patch-image") && i + 1 < argc) {
            patch_image = argv[++i];
        } else if (!strcmp(argv[i], "--image-info") && i + 1 < argc) {
            image_path = argv[++i];
        } else if (!strcmp(argv[i], "--image-deps") && i + 1 < argc) {
            dependency_path = argv[++i];
        } else if (!strcmp(argv[i], "--resolve") && i + 2 < argc) {
            resolve_image = argv[++i];
            resolve_symbol = argv[++i];
        } else if (!strcmp(argv[i], "--census") && i + 1 < argc) {
            census_image = argv[++i];
        } else if (!strcmp(argv[i], "--override-names") && i + 1 < argc) {
            override_names = argv[++i];
        } else if (!strcmp(argv[i], "--census-rows") && i + 1 < argc) {
            char *end = NULL;
            unsigned long n = strtoul(argv[++i], &end, 10);
            if (!end || *end || n > 1000000ul) {
                fprintf(stderr, "invalid --census-rows\n");
                goto done;
            }
            census_limit = (size_t)n;
        } else if (!strcmp(argv[i], "--load-client") && i + 1 < argc) {
            load_client = argv[++i];
        } else if (!strcmp(argv[i], "--bind-image") && i + 1 < argc) {
            bind_image = argv[++i];
        } else if (!strcmp(argv[i], "--map")) {
            map = 1;
        } else if (!strcmp(argv[i], "--slide") && i + 1 < argc) {
            char *end = NULL;
            errno = 0;
            slide = strtoull(argv[++i], &end, 0);
            if (errno || !end || *end) {
                fprintf(stderr, "invalid --slide value\n");
                return 2;
            }
        } else if (!strcmp(argv[i], "--images") && i + 1 < argc) {
            char *end = NULL;
            errno = 0;
            images_limit = strtol(argv[++i], &end, 10);
            if (errno || !end || *end || images_limit < 0 ||
                images_limit > (long)IOS27_CACHE_MAX_IMAGES) {
                fprintf(stderr, "invalid --images count\n");
                return 2;
            }
        } else {
            fprintf(stderr, "usage: ios27 cache-info <main-cache> [--images N] "
                            "[--image-info PATH] [--image-deps PATH] "
                            "[--validate-slide] [--patch-info] [--validate-patches] "
                            "[--patch-image PATH] [--resolve PATH SYMBOL] [--bind-image FILE [--slide ADDR]] "
                            "[--census FILE [--census-rows N] [--override-names FILE]] [--map [--slide ADDR] [--load-client FILE]]\n");
            return 2;
        }
    }
    if (map_file(argv[2], &files[0]) != 0) {
        fprintf(stderr, "could not map cache file: %s\n", argv[2]);
        return 1;
    }
    opened = 1u;
    if (ios27_cache_parse_main(files[0].map, files[0].size, &info,
                               error, sizeof(error)) != 0) {
        fprintf(stderr, "invalid dyld cache: %s\n", error);
        goto done;
    }
    for (size_t i = 1u; i < info.part_count; ++i) {
        size_t n = strlen(argv[2]) + strlen(info.suffix[i]) + 1u;
        char *path = malloc(n);
        if (!path) goto done;
        snprintf(path, n, "%s%s", argv[2], info.suffix[i]);
        if (map_file(path, &files[i]) != 0) {
            fprintf(stderr, "could not map subcache: %s\n", path);
            free(path);
            goto done;
        }
        free(path);
        opened = i + 1u;
    }
    for (size_t i = 0u; i < info.part_count; ++i) {
        parts[i].bytes = files[i].map;
        parts[i].size = files[i].size;
    }
    if (ios27_cache_parse(parts, info.part_count, &info, error,
                          sizeof(error)) != 0) {
        fprintf(stderr, "invalid dyld cache: %s\n", error);
        goto done;
    }
    printf("cache: %s platform=%u simulator=%u format=%u parts=%zu mappings=%zu images=%u\n",
           info.arm64e ? "arm64e" : "arm64", info.platform, info.simulator,
           info.format_version, info.part_count, info.mapping_count,
           info.images_count);
    printf("region: 0x%llx size 0x%llx max_slide 0x%llx\n",
           (unsigned long long)info.shared_region_start,
           (unsigned long long)info.shared_region_size,
           (unsigned long long)info.max_slide);
    for (size_t i = 0u; i < info.part_count; ++i) {
        printf("part %zu: %s uuid ", i, i ? info.suffix[i] : "(main)");
        hex(info.part_uuid[i], 16u);
        printf(" vm_offset 0x%llx\n", (unsigned long long)info.part_vm_offset[i]);
    }
    for (size_t i = 0u; i < info.mapping_count; ++i) {
        const ios27_cache_mapping *m = &info.mappings[i];
        char a[4], b[4];
        printf("mapping 0x%llx 0x%llx part=%u fileoff=0x%llx prot=%s/%s flags=0x%llx slide=v%u\n",
               (unsigned long long)m->address, (unsigned long long)m->size,
               m->part, (unsigned long long)m->file_offset,
               prot(m->init_prot, a), prot(m->max_prot, b),
               (unsigned long long)m->flags, m->slide_version);
    }
    for (uint32_t i = 0u; i < info.images_count && (long)i < images_limit; ++i) {
        uint64_t address;
        const char *path;
        if (ios27_cache_image(&info, files[0].map, files[0].size, i,
                              &address, &path, error, sizeof(error)) != 0)
            goto done;
        printf("image 0x%llx %s\n", (unsigned long long)address, path);
    }
    if (image_path && report_image(&info, parts, image_path, 0)) goto done;
    if (dependency_path && report_image(&info, parts, dependency_path, 1)) goto done;
    if (resolve_image && report_symbol(&info, parts, resolve_image, resolve_symbol)) goto done;
    if (patch_info || validate_patches) {
        ios27_cache_patch_summary patch;
        int result = validate_patches
            ? ios27_cache_validate_patch_records(&info, parts, info.part_count, &patch,
                                                 error, sizeof(error))
            : ios27_cache_inspect_patch_table(&info, parts, info.part_count, &patch,
                                              error, sizeof(error));
        if (result) {
            fprintf(stderr, "invalid cache patch table: %s\n", error);
            goto done;
        }
        if (!patch.version) {
            puts("patch-table: absent");
        } else {
            printf("patch-table: version=%u location_version=%u address=0x%" PRIx64
                   " size=0x%" PRIx64 " images=%" PRIu64 " exports=%" PRIu64
                   " clients=%" PRIu64 " client_exports=%" PRIu64 " locations=%" PRIu64
                   " name_bytes=%" PRIu64 " got_clients=%" PRIu64
                   " got_exports=%" PRIu64 " got_locations=%" PRIu64 "\n",
                   patch.version, patch.location_version, patch.address, patch.size,
                   patch.images, patch.exports, patch.clients, patch.client_exports,
                   patch.locations, patch.name_bytes, patch.got_clients, patch.got_exports,
                   patch.got_locations);
            if (validate_patches)
                puts("patch-records: array references, export names and GOT offsets valid");
        }
    }
    if (patch_image) {
        ios27_cache_patch_image_summary patch;
        uint32_t index;
        if (ios27_cache_find_image(&info, parts[0].bytes, parts[0].size, patch_image, &index)) {
            fprintf(stderr, "cache image not found: %s\n", patch_image);
            goto done;
        }
        if (ios27_cache_inspect_patch_image(&info, parts, info.part_count, index,
                                           &patch, error, sizeof(error))) {
            fprintf(stderr, "invalid cache patch image: %s\n", error);
            goto done;
        }
        if (!patch.version) {
            printf("patch-image: index=%u table=absent path=%s\n", index, patch_image);
        } else {
            printf("patch-image: index=%u exports=%u clients=%u client_export_refs=%" PRIu64
                   " got_exports=%u got_location_refs=%" PRIu64 " path=%s\n",
                   index, patch.exports, patch.clients, patch.client_export_refs,
                   patch.got_exports, patch.got_location_refs, patch_image);
        }
    }
    if (validate) {
        for (size_t i = 0u; i < info.mapping_count; ++i) {
            size_t rebased = 0u;
            if (!info.mappings[i].slide_version) continue;
            if (ios27_cache_slide_mapping(&info, parts, info.part_count, i,
                                          NULL, 0u, NULL, NULL, &rebased,
                                          error, sizeof(error)) != 0) {
                fprintf(stderr, "slide chain validation failed for mapping %zu: %s\n",
                        i, error);
                goto done;
            }
            printf("slide-check mapping 0x%llx: v%u chains valid, %zu rebase locations\n",
                   (unsigned long long)info.mappings[i].address,
                   info.mappings[i].slide_version, rebased);
        }
    }
    if (bind_image && report_binds(&info, parts, bind_image, slide)) goto done;
    if (census_image && report_census(&info, parts, census_image, slide, census_limit,
                                      override_names)) goto done;
    if (load_client && !map) {
        fprintf(stderr, "--load-client requires --map\n");
        goto done;
    }
    if (slide && !map && !bind_image && !census_image) {
        fprintf(stderr, "--slide requires --map or --bind-image\n");
        goto done;
    }
    if (map) {
        static ios27_cache_mapped mapped;
        int fds[IOS27_CACHE_MAX_PARTS];
        size_t bytes = 0u;
        for (size_t i = 0u; i < info.part_count; ++i) fds[i] = files[i].fd;
        /* arm64e auth rebases would need a PAC signer; none is passed, so
         * such caches are refused rather than signed with forged values. */
        if (ios27_cache_map(&info, parts, fds, info.part_count, slide, NULL, NULL,
                            &mapped, error, sizeof(error)) != 0) {
            fprintf(stderr, "cache map failed: %s\n", error);
            goto done;
        }
        for (size_t i = 0u; i < mapped.count; ++i) bytes += mapped.regions[i].size;
        printf("map: %zu regions, %zu bytes at slide 0x%llx, %zu rebases, "
               "/proc/self/maps verified, no executable pages\n",
               mapped.count, bytes, slide, mapped.rebased);
        if (bind_image && bindings.plan) {
            size_t checked = 0u;
            if (ios27_cache_bind_check_mapped(&bindings, &mapped, &checked, error, sizeof(error))) {
                fprintf(stderr, "live binding check failed: %s\n", error);
                ios27_cache_unmap(&mapped);
                goto done;
            }
            printf("bind-live: %zu bound addresses inside the live mapping\n", checked);
        }
        if (load_client && report_client(&info, parts, &mapped, load_client)) {
            ios27_cache_unmap(&mapped);
            goto done;
        }
        ios27_cache_unmap(&mapped);
        printf("map: all cache regions released\n");
    }
    status = 0;
done:
    for (size_t i = 0u; i < opened; ++i) {
        if (files[i].map) munmap(files[i].map, files[i].size);
        if (files[i].fd >= 0) close(files[i].fd);
    }
    return status;
}

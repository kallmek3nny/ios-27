#ifndef IOS27_MACHO_H
#define IOS27_MACHO_H

#include <stddef.h>
#include <stdint.h>

#define IOS27_MAX_SEGMENTS 64u
#define IOS27_MH_EXECUTE 2u

typedef struct {
    char name[17];
    uint64_t vmaddr;
    uint64_t vmsize;
    uint64_t fileoff;
    uint64_t filesize;
    uint32_t maxprot;
    uint32_t initprot;
} ios27_segment;

typedef struct {
    uint32_t cputype;
    uint32_t cpusubtype;
    uint32_t filetype;
    uint32_t flags;
    uint32_t platform;
    uint32_t minos;
    uint32_t sdk;
    uint64_t entryoff;
    uint64_t stacksize;
    size_t segment_count;
    unsigned has_main : 1;
    unsigned needs_dyld : 1;
    unsigned has_dylibs : 1;
    unsigned has_fixups : 1;
    unsigned encrypted : 1;
    unsigned unsupported_required : 1;
    ios27_segment segments[IOS27_MAX_SEGMENTS];
} ios27_macho_info;

/* Parses only little-endian, thin ARM64 Mach-O images. No code is executed. */
int ios27_macho_parse(const uint8_t *data, size_t size,
                     ios27_macho_info *out, char *error, size_t error_size);

/* Inspect a thin ARM64 header and its load commands. Segment sizes and VM
 * ranges are checked. File offsets describe separately stored bytes, as
 * in a dyld cache. Use ios27_macho_parse for a complete standalone file. */
int ios27_macho_parse_commands(const uint8_t *data, size_t size,
                              ios27_macho_info *out, char *error, size_t error_size);


/* Host-independent preflight for 4 KiB / 16 KiB native mapping granules.
 * Must be called with metadata freshly produced by ios27_macho_parse.
 * This validates a *trusted* SDK-free executable, not sandboxing untrusted code.
 * On failure the layout is cleared and no memory is mapped.
 */
typedef struct {
    uint64_t min_vmaddr;
    uint64_t entry_vmaddr;
    size_t span;
    size_t page_size;
} ios27_exec_layout;

int ios27_macho_executable_layout(const uint8_t *data, size_t size,
                                  const ios27_macho_info *info,
                                  size_t page_size, ios27_exec_layout *layout,
                                  char *error, size_t error_size);

/*
 * Translate an LC_MAIN offset from the executable's __TEXT base into a
 * file-backed RX guest address. Caller must have parsed and validated bytes.
 * No host page is mapped and no instruction is executed by this helper.
 */
int ios27_macho_entry_vm(const ios27_macho_info *info, uint64_t *address);

/*
 * Experimental in-process execution of freestanding ARM64 images only.
 * Requires ARM64 hardware and a trusted, specially constructed test image.
 * Does NOT implement iOS syscalls, dyld, ObjC, frameworks, or a sandbox.
 */
/*
 * Phase 18a: enter a trusted SDK-free ARM64 Darwin LC_MAIN via the Darwin C
 * main ABI: int main(int argc, char **argv, char **envp, char **apple).
 * The guest gets its own guarded stack and private copies of argv/envp.
 * argc may be zero; envp is a NULL-terminated vector or NULL for empty.
 * Limits: 128 arguments, 128 environment entries, 4095 bytes per string,
 * 64 KiB aggregate payload, and 8 MiB maximum LC_MAIN stack request.
 * No Darwin TLS, runtime, dyld, syscalls or process isolation is provided.
 * Guest entry must return normally. Failure never updates exit_code.
 */
/* Phase 19a: the LC_MAIN C ABI receives argc/argv/envp/apple in x0-x3.
 * Each vector is independently NULL-terminated on the isolated guest stack.
 * Inputs are copied before the image is mapped and never retained.
 * The apple vector is explicit: host platform/secret values are not leaked.
 * These calls execute trusted freestanding code, NOT a Darwin process sandbox.
 */
#define IOS27_STARTUP_MAX_VECTOR 128u
#define IOS27_STARTUP_MAX_STRING 4096u /* including the terminator */
#define IOS27_STARTUP_MAX_STRINGS (64u * 1024u)

typedef struct {
    int argc;
    const char *const *argv;
    const char *const *envp;
    const char *const *apple;
} ios27_startup_context;

int ios27_run_executable_context(const uint8_t *data, size_t size,
                                 const ios27_macho_info *info,
                                 const ios27_startup_context *context,
                                 int *exit_code, char *error,
                                 size_t error_size);

int ios27_run_executable_argv(const uint8_t *data, size_t size,
                             const ios27_macho_info *info,
                             int argc, const char *const argv[],
                             const char *const envp[],
                             int *exit_code, char *error, size_t error_size);

int ios27_run_freestanding(const uint8_t *data, size_t size,
                          const ios27_macho_info *info,
                          int *exit_code, char *error, size_t error_size);

#endif

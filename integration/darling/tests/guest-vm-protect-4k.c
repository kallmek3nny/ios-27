/*
 * Standalone ARM64 guest probe verifying:
 * 1. mach_vm_protect() / vm_protect() accept non-page-aligned addresses and
 *    sub-page sizes on the local trap path (instead of failing Linux mprotect
 *    with EINVAL -> KERN_FAILURE / status 5).
 * 2. Both the local trap path and darlingserver's mach_vm_protect() use the
 *    host 4 KB page size rather than XNU's 16 KB PAGE_MASK, so protecting an
 *    isolated 4 KB page does not fail on unmapped neighbors or clobber mapped
 *    neighbor pages inside the same 16 KB block.
 * 3. set_maximum=TRUE clamps RW->R without ever elevating R->RW.
 * 4. size == 0 returns KERN_SUCCESS even for unaligned addresses.
 */
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static int query_prot(mach_vm_address_t addr, vm_prot_t *out_prot) {
    mach_vm_address_t qaddr = addr;
    mach_vm_size_t qsize = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t obj = MACH_PORT_NULL;
    kern_return_t kr = mach_vm_region(
        mach_task_self(), &qaddr, &qsize, VM_REGION_BASIC_INFO_64,
        (vm_region_info_t)&info, &count, &obj);
    if (obj != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), obj);
    if (kr != KERN_SUCCESS) return -1;
    if (addr < qaddr || addr >= qaddr + qsize) return -2;
    *out_prot = info.protection;
    return 0;
}

static unsigned char *alloc_isolated_page(size_t ps, size_t block) {
    void *raw = mmap(NULL, block * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (raw == MAP_FAILED) return NULL;
    uintptr_t aligned = ((uintptr_t)raw + (block - 1)) & ~(uintptr_t)(block - 1);
    if (aligned > (uintptr_t)raw) munmap(raw, aligned - (uintptr_t)raw);
    uintptr_t tail = aligned + block;
    uintptr_t raw_end = (uintptr_t)raw + block * 2;
    if (raw_end > tail) munmap((void *)tail, raw_end - tail);
    if (munmap((void *)aligned, ps) != 0 || munmap((void *)(aligned + 2 * ps), block - 2 * ps) != 0) {
        return NULL;
    }
    return (unsigned char *)(aligned + ps);
}

int main(void) {
    size_t ps = (size_t)getpagesize();
    size_t block = (ps < 16384) ? 16384 : ps * 4;
    printf("host_page_size=%zu\n", ps);

    /* Case 1a: isolated 4 KB page at +ps, unaligned address + sub-page size, set_maximum=FALSE. */
    unsigned char *iso1 = alloc_isolated_page(ps, block);
    if (!iso1) { perror("iso1"); return 1; }
    iso1[137] = 0x5A;
    kern_return_t kr = mach_vm_protect(mach_task_self(), (mach_vm_address_t)(iso1 + 137), 100, FALSE, VM_PROT_READ);
    if (kr != KERN_SUCCESS) {
        printf("FAIL(unaligned-4k): mach_vm_protect returned %d\n", (int)kr);
        return 2;
    }
    vm_prot_t prot = 0;
    if (query_prot((mach_vm_address_t)iso1, &prot) != 0 || (prot & VM_PROT_WRITE) != 0 || (prot & VM_PROT_READ) == 0) {
        printf("FAIL(unaligned-4k-prot): prot=0x%x\n", (unsigned)prot);
        return 3;
    }
    munmap(iso1, ps);

    /* Case 1b: isolated 4 KB page at +ps, set_maximum=TRUE (goes via darlingserver mach_vm_protect!). */
    unsigned char *iso2 = alloc_isolated_page(ps, block);
    if (!iso2) { perror("iso2"); return 4; }
    iso2[0] = 0xA5;
    kr = mach_vm_protect(mach_task_self(), (mach_vm_address_t)(iso2 + 64), 32, TRUE, VM_PROT_READ);
    if (kr != KERN_SUCCESS) {
        printf("FAIL(server-isolated-4k): mach_vm_protect(set_max) returned %d\n", (int)kr);
        return 5;
    }
    if (query_prot((mach_vm_address_t)iso2, &prot) != 0 || (prot & VM_PROT_WRITE) != 0 || (prot & VM_PROT_READ) == 0) {
        printf("FAIL(server-isolated-4k-prot): prot=0x%x\n", (unsigned)prot);
        return 6;
    }
    munmap(iso2, ps);

    /* Case 2: 4 contiguous pages inside a 16 KB block; protect page 1 via local trap AND page 2 via set_maximum=TRUE.
       Pages 0 and 3 MUST remain writable! */
    void *raw2 = mmap(NULL, block * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (raw2 == MAP_FAILED) { perror("mmap2"); return 7; }
    uintptr_t aligned2 = ((uintptr_t)raw2 + (block - 1)) & ~(uintptr_t)(block - 1);
    unsigned char *p0 = (unsigned char *)aligned2;
    unsigned char *p1 = (unsigned char *)(aligned2 + ps);
    unsigned char *p2 = (unsigned char *)(aligned2 + 2 * ps);
    unsigned char *p3 = (unsigned char *)(aligned2 + 3 * ps);
    p0[0] = 0x11; p1[0] = 0x22; p2[0] = 0x33; p3[0] = 0x44;

    kr = mach_vm_protect(mach_task_self(), (mach_vm_address_t)p1, ps, FALSE, VM_PROT_READ);
    if (kr != KERN_SUCCESS) { printf("FAIL(p1): kr=%d\n", (int)kr); return 8; }
    kr = mach_vm_protect(mach_task_self(), (mach_vm_address_t)p2, ps, TRUE, VM_PROT_READ);
    if (kr != KERN_SUCCESS) { printf("FAIL(p2-setmax): kr=%d\n", (int)kr); return 9; }

    vm_prot_t prot0 = 0, prot1 = 0, prot2 = 0, prot3 = 0;
    if (query_prot((mach_vm_address_t)p0, &prot0) != 0 ||
        query_prot((mach_vm_address_t)p1, &prot1) != 0 ||
        query_prot((mach_vm_address_t)p2, &prot2) != 0 ||
        query_prot((mach_vm_address_t)p3, &prot3) != 0) {
        printf("FAIL(neighbors-query)\n");
        return 10;
    }
    if ((prot0 & VM_PROT_WRITE) == 0 || (prot3 & VM_PROT_WRITE) == 0) {
        printf("FAIL(neighbors-clobbered): prot0=0x%x prot1=0x%x prot2=0x%x prot3=0x%x\n",
               (unsigned)prot0, (unsigned)prot1, (unsigned)prot2, (unsigned)prot3);
        return 11;
    }
    if ((prot1 & VM_PROT_WRITE) != 0 || (prot2 & VM_PROT_WRITE) != 0) {
        printf("FAIL(p1-p2-prot): prot1=0x%x prot2=0x%x\n", (unsigned)prot1, (unsigned)prot2);
        return 12;
    }
    p0[0] = 0x66;
    p3[0] = 0x77;

    /* Case 3: set_maximum=TRUE must NOT elevate R->RW on p1. */
    kr = mach_vm_protect(mach_task_self(), (mach_vm_address_t)p1, ps, TRUE, VM_PROT_READ | VM_PROT_WRITE);
    if (kr != KERN_SUCCESS) {
        printf("FAIL(setmax-no-elevate): kr=%d\n", (int)kr);
        return 13;
    }
    if (query_prot((mach_vm_address_t)p1, &prot1) != 0 || (prot1 & VM_PROT_WRITE) != 0) {
        printf("FAIL(setmax-elevated): prot1=0x%x\n", (unsigned)prot1);
        return 14;
    }

    /* Case 4: zero-size protect at unaligned address returns KERN_SUCCESS. */
    kr = mach_vm_protect(mach_task_self(), (mach_vm_address_t)(p0 + 13), 0, FALSE, VM_PROT_READ);
    if (kr != KERN_SUCCESS) {
        printf("FAIL(zero-size-local): kr=%d\n", (int)kr);
        return 15;
    }
    kr = mach_vm_protect(mach_task_self(), (mach_vm_address_t)(p0 + 13), 0, TRUE, VM_PROT_READ);
    if (kr != KERN_SUCCESS) {
        printf("FAIL(zero-size-server): kr=%d\n", (int)kr);
        return 16;
    }

    munmap(raw2, block * 2);
    printf("DARWIN_VM_PROTECT_4K_OK\n");
    return 0;
}

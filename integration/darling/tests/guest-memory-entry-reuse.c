// Standalone iOS 27 ARM64 guest probe verifying that mach_make_memory_entry_64()
// never returns a stale tracked shared memfd when a virtual address previously
// backed by a SharedMemory mapping has been unmapped (via mach_vm_deallocate or
// raw munmap) and reused by private memory (e.g. WebKit decoded font/image buffers).
// Also verifies MAP_MEM_4K_DATA_ADDR on 4 KB page hosts.

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef MAP_MEM_4K_DATA_ADDR
#define MAP_MEM_4K_DATA_ADDR 0x080000
#endif
#ifndef VM_FLAGS_RETURN_4K_DATA_ADDR
#define VM_FLAGS_RETURN_4K_DATA_ADDR 0x800000
#endif

static int test_reuse(int use_munmap) {
    const size_t ps = (size_t)getpagesize();
    const mach_vm_size_t sz = (mach_vm_size_t)(ps * 2);

    // 1. Create a named memory entry (#1), map it via mach_vm_map, and write pattern 0xAA.
    memory_object_size_t e1_sz = sz;
    mach_port_t e1 = MACH_PORT_NULL;
    kern_return_t kr = mach_make_memory_entry_64(
        mach_task_self(), &e1_sz, 0,
        MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE,
        &e1, MACH_PORT_NULL);
    if (kr != KERN_SUCCESS || e1 == MACH_PORT_NULL) {
        fprintf(stderr, "FAIL(%d): create e1 kr=%d\n", use_munmap, kr);
        return 1;
    }

    mach_vm_address_t va = 0;
    kr = mach_vm_map(mach_task_self(), &va, sz, 0, VM_FLAGS_ANYWHERE,
                     e1, 0, FALSE, VM_PROT_READ | VM_PROT_WRITE,
                     VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS || va == 0) {
        fprintf(stderr, "FAIL(%d): map e1 kr=%d\n", use_munmap, kr);
        return 1;
    }
    memset((void *)(uintptr_t)va, 0xAA, (size_t)sz);

    // 2. Unmap va via either mach_vm_deallocate or raw munmap.
    if (use_munmap) {
        if (munmap((void *)(uintptr_t)va, (size_t)sz) != 0) {
            perror("munmap");
            return 1;
        }
    } else {
        kr = mach_vm_deallocate(mach_task_self(), va, sz);
        if (kr != KERN_SUCCESS) {
            fprintf(stderr, "FAIL(%d): mach_vm_deallocate kr=%d\n", use_munmap, kr);
            return 1;
        }
    }

    // 3. Reuse the exact same VA for a brand-new private anonymous buffer filled with 0xBB.
    void *priv = mmap((void *)(uintptr_t)va, (size_t)sz, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
    if (priv == MAP_FAILED || (uintptr_t)priv != (uintptr_t)va) {
        perror("mmap MAP_FIXED");
        return 1;
    }
    memset(priv, 0xBB, (size_t)sz);

    // 4. Export the new private buffer with mach_make_memory_entry_64 (VM_PROT_READ | MAP_MEM_VM_SHARE).
    memory_object_size_t e2_sz = sz;
    mach_port_t e2 = MACH_PORT_NULL;
    kr = mach_make_memory_entry_64(
        mach_task_self(), &e2_sz, va,
        VM_PROT_READ | MAP_MEM_VM_SHARE,
        &e2, MACH_PORT_NULL);
    if (kr != KERN_SUCCESS || e2 == MACH_PORT_NULL) {
        fprintf(stderr, "FAIL(%d): create e2 kr=%d\n", use_munmap, kr);
        return 1;
    }

    // 5. Map e2 into a second address and verify it contains 0xBB (NOT stale 0xAA!).
    mach_vm_address_t view2 = 0;
    kr = mach_vm_map(mach_task_self(), &view2, sz, 0, VM_FLAGS_ANYWHERE,
                     e2, 0, FALSE, VM_PROT_READ, VM_PROT_READ, VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS || view2 == 0) {
        fprintf(stderr, "FAIL(%d): map e2 kr=%d\n", use_munmap, kr);
        return 1;
    }

    unsigned char first = *(const unsigned char *)(uintptr_t)view2;
    unsigned char last = *((const unsigned char *)(uintptr_t)view2 + sz - 1);
    if (first != 0xBB || last != 0xBB) {
        fprintf(stderr, "FAIL(%d): stale memfd corruption! expected 0xBB, got first=0x%02x last=0x%02x\n",
                use_munmap, first, last);
        return 1;
    }
    printf("reuse(%s) OK: first=0x%02x last=0x%02x\n",
           use_munmap ? "munmap" : "mach_vm_deallocate", first, last);

    mach_vm_deallocate(mach_task_self(), view2, sz);
    munmap(priv, (size_t)sz);
    mach_port_deallocate(mach_task_self(), e2);
    mach_port_deallocate(mach_task_self(), e1);
    return 0;
}

static int test_4k_data_addr(void) {
    const size_t ps = (size_t)getpagesize();
    if (ps != 4096) {
        printf("skipping 4k_data_addr on page_size=%zu\n", ps);
        return 0;
    }
    unsigned char *buf = mmap(NULL, ps * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (buf == MAP_FAILED) return 1;
    memset(buf, 0x11, ps * 2);
    const size_t unaligned_off = 0x123;
    const size_t payload_len = 512;
    for (size_t i = 0; i < payload_len; i++) {
        buf[unaligned_off + i] = (unsigned char)(0x40 + (i & 0x3f));
    }

    memory_object_size_t esz = payload_len;
    mach_port_t entry = MACH_PORT_NULL;
    kern_return_t kr = mach_make_memory_entry_64(
        mach_task_self(), &esz, (memory_object_offset_t)(uintptr_t)(buf + unaligned_off),
        VM_PROT_READ | MAP_MEM_VM_COPY | MAP_MEM_4K_DATA_ADDR,
        &entry, MACH_PORT_NULL);
    if (kr != KERN_SUCCESS || entry == MACH_PORT_NULL) {
        fprintf(stderr, "FAIL(4k_data_addr): mach_make_memory_entry_64 kr=%d\n", kr);
        return 1;
    }

    mach_vm_address_t mapped = 0;
    kr = mach_vm_map(mach_task_self(), &mapped, payload_len, 0,
                     VM_FLAGS_ANYWHERE | VM_FLAGS_RETURN_4K_DATA_ADDR,
                     entry, 0, FALSE, VM_PROT_READ, VM_PROT_READ, VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS || mapped == 0) {
        fprintf(stderr, "FAIL(4k_data_addr): mach_vm_map kr=%d\n", kr);
        return 1;
    }
    if (memcmp((const void *)(uintptr_t)mapped, buf + unaligned_off, payload_len) != 0) {
        fprintf(stderr, "FAIL(4k_data_addr): payload mismatch\n");
        return 1;
    }
    printf("4k_data_addr OK: mapped unaligned payload (%zu B)\n", payload_len);
    mach_vm_deallocate(mach_task_self(), mapped & ~(mach_vm_address_t)(ps - 1), ps);
    munmap(buf, ps * 2);
    mach_port_deallocate(mach_task_self(), entry);
    return 0;
}

int main(void) {
    if (test_reuse(0) != 0) return 1;
    if (test_reuse(1) != 0) return 1;
    if (test_4k_data_addr() != 0) return 1;
    printf("DARWIN_MEMORY_ENTRY_REUSE_OK\n");
    return 0;
}

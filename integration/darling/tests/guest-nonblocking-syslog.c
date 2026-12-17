/* Keep the simulator's optional syslog datagrams from blocking launchd. */
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

typedef ssize_t (*sendto_fn)(int, const void *, size_t, int, const struct sockaddr *, socklen_t);
static sendto_fn original_send;

static ssize_t send_datagram(int fd, const void *buffer, size_t length,
                             int flags, const struct sockaddr *address, socklen_t address_length)
{
	return original_send(fd, buffer, length, flags | MSG_DONTWAIT, address, address_length);
}

__attribute__((constructor))
static void set_syslog_send(void)
{
	if (strcmp(getprogname(), "launchd_sim") != 0)
		return;
	for (uint32_t i = 0; i < _dyld_image_count(); ++i) {
		const char *name = _dyld_get_image_name(i);
		if (!name || !strstr(name, "/libsystem_sim_platform.dylib"))
			continue;
		const uint8_t *image = (const void *)_dyld_get_image_header(i);
		/* 24A434: __os_log_simple_send calls the stub at +0x3ba0. */
		const uint32_t stub[] = { 0x90000610, 0xf9468e10, 0xd61f0200 };
		if (memcmp(image + 0x3ba0, stub, sizeof(stub)) != 0) {
			fputs("ios27: unexpected simulator syslog stub\n", stderr);
			return;
		}
		sendto_fn *target = (void *)(image + 0xc3d18);
		original_send = *target;
		if (!original_send)
			return;
		const uintptr_t page_size = (uintptr_t)getpagesize();
		void *page = (void *)((uintptr_t)target & ~(page_size - 1));
		if (mprotect(page, page_size, PROT_READ | PROT_WRITE) < 0) {
			perror("ios27: simulator syslog GOT");
			return;
		}
		*target = send_datagram;
		mprotect(page, page_size, PROT_READ);
		fputs("ios27: installed nonblocking simulator syslog send\n", stderr);
		return;
	}
}

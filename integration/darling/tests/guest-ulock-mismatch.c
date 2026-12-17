/* Simulator ulock value mismatches must return success for userspace retry. */
#include <stdint.h>
#include <stdio.h>

#define UL_UNFAIR_LOCK 2
#define UL_COMPARE_AND_WAIT64 5
#define ULF_NO_ERRNO 0x01000000

extern int __ulock_wait(uint32_t operation, void* address, uint64_t value,
		uint32_t timeout);
extern int __ulock_wait2(uint32_t operation, void* address, uint64_t value,
		uint64_t timeout, uint64_t value2);

int main(void)
{
	volatile uint32_t unfair_lock = 0x3f03;
	int result = __ulock_wait(UL_UNFAIR_LOCK | ULF_NO_ERRNO, (void*)&unfair_lock,
			0x3f02, 0);
	if (result != 0) {
		fprintf(stderr, "32-bit ulock mismatch returned %d\n", result);
		return 1;
	}

	volatile uint64_t wait_word = UINT64_C(0x0000000200000001);
	result = __ulock_wait2(UL_COMPARE_AND_WAIT64 | ULF_NO_ERRNO,
			(void*)&wait_word, UINT64_C(0x0000000200000002), 0, 0);
	if (result != 0) {
		fprintf(stderr, "64-bit low-word mismatch returned %d\n", result);
		return 2;
	}

	result = __ulock_wait2(UL_COMPARE_AND_WAIT64 | ULF_NO_ERRNO,
			(void*)&wait_word, UINT64_C(0x0000000300000001), 0, 0);
	if (result != 0) {
		fprintf(stderr, "64-bit high-word mismatch returned %d\n", result);
		return 3;
	}

	puts("DARWIN_ULOCK_MISMATCH_OK checks=3");
	return 0;
}

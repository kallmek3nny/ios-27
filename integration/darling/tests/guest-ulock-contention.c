/* An unfair-lock unlock must let all queued contenders make progress. */
#include <os/lock.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <unistd.h>

enum { WAITER_COUNT = 8 };

static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
static atomic_uint arriving;
static unsigned completed;

static void* contend(void* unused)
{
	(void)unused;
	atomic_fetch_add_explicit(&arriving, 1, memory_order_release);
	os_unfair_lock_lock(&lock);
	++completed;
	os_unfair_lock_unlock(&lock);
	return NULL;
}

int main(void)
{
	pthread_t threads[WAITER_COUNT];
	alarm(8);
	os_unfair_lock_lock(&lock);
	for (unsigned i = 0; i < WAITER_COUNT; ++i) {
		int error = pthread_create(&threads[i], NULL, contend, NULL);
		if (error != 0) {
			fprintf(stderr, "pthread_create failed: %d\n", error);
			return 1;
		}
	}
	while (atomic_load_explicit(&arriving, memory_order_acquire) != WAITER_COUNT)
		usleep(1000);
	/* Let the contenders reach the kernel wait while the main thread owns the lock. */
	usleep(100000);
	os_unfair_lock_unlock(&lock);
	for (unsigned i = 0; i < WAITER_COUNT; ++i) {
		int error = pthread_join(threads[i], NULL);
		if (error != 0) {
			fprintf(stderr, "pthread_join failed: %d\n", error);
			return 2;
		}
	}
	alarm(0);
	if (completed != WAITER_COUNT) return 3;
	printf("DARWIN_ULOCK_CONTENTION_OK waiters=%u\n", completed);
	return 0;
}

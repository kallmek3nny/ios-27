/* Multiple consumers of one process notification must leave the queue usable. */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <sys/event.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

struct consumer {
	int queue;
	int ready;
	int count;
	struct kevent event;
};

static void *receive_event(void *argument)
{
	struct consumer *consumer = argument;
	const struct timespec deadline = { 1, 0 };
	if (write(consumer->ready, "r", 1) != 1) {
		consumer->count = -1;
		return NULL;
	}
	consumer->count = kevent(consumer->queue, NULL, 0, &consumer->event, 1, &deadline);
	return NULL;
}

static int exercise(int queue, int ready[2])
{
	int gate[2];
	if (pipe(gate) != 0) return 1;
	pid_t child = fork();
	if (child == 0) {
		char byte;
		close(gate[1]);
		_exit(read(gate[0], &byte, 1) == 0 ? 0 : 1);
	}
	close(gate[0]);
	if (child < 0) {
		close(gate[1]);
		return 2;
	}

	struct kevent registration;
	EV_SET(&registration, child, EVFILT_PROC, EV_ADD | EV_ENABLE, NOTE_EXIT, 0, NULL);
	int result = kevent(queue, &registration, 1, NULL, 0, NULL) == 0 ? 0 : 3;
	struct consumer consumers[2] = {{ .queue = queue, .ready = ready[1] },
	                               { .queue = queue, .ready = ready[1] }};
	pthread_t threads[2];
	int started = 0;
	while (result == 0 && started < 2) {
		if (pthread_create(&threads[started], NULL, receive_event, &consumers[started]) != 0) {
			result = 4;
			break;
		}
		started++;
	}
	for (int i = 0; i < started; i++) {
		char byte;
		ssize_t count;
		do {
			count = read(ready[0], &byte, 1);
		} while (count < 0 && errno == EINTR);
		if (count != 1) result = 5;
	}
	close(gate[1]);
	int delivered = 0;
	for (int i = 0; i < started; i++) {
		if (pthread_join(threads[i], NULL) != 0) return 6;
		struct consumer *consumer = &consumers[i];
		if (consumer->count == 0) continue;
		if (consumer->count != 1 || consumer->event.ident != (uintptr_t)child ||
		    consumer->event.filter != EVFILT_PROC || !(consumer->event.fflags & NOTE_EXIT) ||
		    (consumer->event.flags & EV_ERROR)) {
			result = 7;
		} else {
			delivered++;
		}
	}
	int status;
	pid_t waited;
	do {
		waited = waitpid(child, &status, 0);
	} while (waited < 0 && errno == EINTR);
	if (waited != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0) return 8;
	return result ? result : (delivered == 1 ? 0 : 9);
}

int main(void)
{
	alarm(12);
	int queue = kqueue();
	int ready[2];
	if (queue < 0 || pipe(ready) != 0) return 1;
	for (int i = 0; i < 4; i++) {
		int result = exercise(queue, ready);
		if (result != 0) {
			fprintf(stderr, "process notification round %d failed (%d)\n", i + 1, result);
			return result;
		}
	}
	close(ready[0]);
	close(ready[1]);
	close(queue);
	alarm(0);
	puts("DARWIN_KQUEUE_PROC_OK rounds=4 consumers=2");
	return 0;
}

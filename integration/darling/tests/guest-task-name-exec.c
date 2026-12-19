/* Verify that task_name_for_pid() send rights survive child execve() without a spurious
 * MACH_NOTIFY_DEAD_NAME, and only become dead once the child actually exits.
 */
#include <errno.h>
#include <mach/mach.h>
#include <mach/notify.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) do { \
	++checks; \
	if (!(expr)) { \
		fprintf(stderr, "task-name-exec probe failed at line %d: %s (errno=%d)\n", __LINE__, #expr, errno); \
		return 1; \
	} \
} while (0)

int main(int argc, char **argv)
{
	if (argc >= 2 && strcmp(argv[1], "--exec-child") == 0) {
		/* Signal parent that the post-exec image is running, then wait for EOF before exiting. */
		int ready_fd = atoi(argv[2]);
		int hold_fd = atoi(argv[3]);
		char ok = 'R';
		(void)write(ready_fd, &ok, 1);
		close(ready_fd);
		char ch = 0;
		(void)read(hold_fd, &ch, 1);
		close(hold_fd);
		return 0;
	}

	int checks = 0;
	int p_go[2], p_ready[2], p_hold[2];
	CHECK(pipe(p_go) == 0);
	CHECK(pipe(p_ready) == 0);
	CHECK(pipe(p_hold) == 0);

	pid_t child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		close(p_go[1]);
		close(p_ready[0]);
		close(p_hold[1]);
		char g = 0;
		if (read(p_go[0], &g, 1) != 1) _exit(2);
		close(p_go[0]);
		char fd_ready[16], fd_hold[16];
		snprintf(fd_ready, sizeof(fd_ready), "%d", p_ready[1]);
		snprintf(fd_hold, sizeof(fd_hold), "%d", p_hold[0]);
		char *child_argv[] = { argv[0], "--exec-child", fd_ready, fd_hold, NULL };
		execv(argv[0], child_argv);
		_exit(3);
	}

	close(p_go[0]);
	close(p_ready[1]);
	close(p_hold[0]);

	/* 1. Acquire child's task name port BEFORE execv() and register MACH_NOTIFY_DEAD_NAME. */
	mach_port_t tname = MACH_PORT_NULL;
	kern_return_t kr = task_name_for_pid(mach_task_self(), child, &tname);
	CHECK(kr == KERN_SUCCESS && MACH_PORT_VALID(tname));

	mach_port_t notify_port = MACH_PORT_NULL;
	kr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &notify_port);
	CHECK(kr == KERN_SUCCESS);

	mach_port_t prev = MACH_PORT_NULL;
	kr = mach_port_request_notification(
		mach_task_self(), tname, MACH_NOTIFY_DEAD_NAME, 0,
		notify_port, MACH_MSG_TYPE_MAKE_SEND_ONCE, &prev);
	CHECK(kr == KERN_SUCCESS);

	/* 2. Tell child to execv() and wait until post-exec image signals ready. */
	char go = 'G';
	CHECK(write(p_go[1], &go, 1) == 1);
	close(p_go[1]);

	char ready = 0;
	CHECK(read(p_ready[0], &ready, 1) == 1 && ready == 'R');
	close(p_ready[0]);

	/* 3. Verify tname did NOT receive a spurious DEAD_NAME and still resolves to child PID! */
	struct {
		mach_msg_header_t hdr;
		NDR_record_t ndr;
		mach_port_name_t name;
		mach_msg_trailer_t trailer;
	} msg;
	memset(&msg, 0, sizeof(msg));
	kr = mach_msg(&msg.hdr, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(msg),
	              notify_port, 250, MACH_PORT_NULL);
	if (kr != MACH_RCV_TIMED_OUT) {
		fprintf(stderr, "Spurious notification across exec: kr=%d msgh_id=%d\n", kr, msg.hdr.msgh_id);
		close(p_hold[1]);
		waitpid(child, NULL, 0);
		return 1;
	}
	++checks;

	int got_pid = -1;
	kr = pid_for_task(tname, &got_pid);
	CHECK(kr == KERN_SUCCESS && got_pid == child);

	mach_port_type_t ptype = 0;
	kr = mach_port_type(mach_task_self(), tname, &ptype);
	CHECK(kr == KERN_SUCCESS && (ptype & MACH_PORT_TYPE_SEND) && !(ptype & MACH_PORT_TYPE_DEAD_NAME));

	/* 4. Release child so it exits cleanly and verify DEAD_NAME DOES fire on real exit! */
	close(p_hold[1]);
	int st = 0;
	CHECK(waitpid(child, &st, 0) == child && WIFEXITED(st) && WEXITSTATUS(st) == 0);

	memset(&msg, 0, sizeof(msg));
	kr = mach_msg(&msg.hdr, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(msg),
	              notify_port, 2000, MACH_PORT_NULL);
	CHECK(kr == KERN_SUCCESS && msg.hdr.msgh_id == MACH_NOTIFY_DEAD_NAME);

	mach_port_deallocate(mach_task_self(), tname);
	mach_port_destruct(mach_task_self(), notify_port, 0, 0);
	printf("DARWIN_TASK_NAME_EXEC_OK checks=%d\n", checks);
	return 0;
}

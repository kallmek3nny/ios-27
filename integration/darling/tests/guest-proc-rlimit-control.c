/* The syscall contract used by simulator resource-monitor initialization. */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

/* Use the simulator libSystem stub, which dispatches through the host. */
extern int proc_rlimit_control(pid_t pid, int flavor, void* argument);

#define RLIMIT_WAKEUPS_MONITOR 1
#define RLIMIT_CPU_USAGE_MONITOR 2
#define RLIMIT_THREAD_CPULIMITS 3
#define RLIMIT_FOOTPRINT_INTERVAL 4
#define WAKEMON_ENABLE 0x01
#define WAKEMON_DISABLE 0x02
#define WAKEMON_GET_PARAMS 0x04
#define WAKEMON_SET_DEFAULTS 0x08
#define WAKEMON_MAKE_FATAL 0x10
#define CPUMON_MAKE_FATAL 0x1000

struct wakeup_monitor_params {
	uint32_t flags;
	int32_t rate;
};

static int check(int condition, const char* message)
{
	if (!condition) {
		fprintf(stderr, "FAIL: %s (errno=%d)\n", message, errno);
		return 1;
	}
	return 0;
}

int main(void)
{
	unsigned checks = 0;
	struct wakeup_monitor_params params = { .flags = WAKEMON_GET_PARAMS };
	int result = proc_rlimit_control(-1, RLIMIT_WAKEUPS_MONITOR, &params);
	++checks;
	if (check(result == 0 && params.flags == WAKEMON_DISABLE && params.rate == -1,
			"initial wakeup-monitor state")) {
		fprintf(stderr, "returned %d, flags=%#x, rate=%d\n", result, params.flags, params.rate);
		return 1;
	}

	params = (struct wakeup_monitor_params){
		.flags = WAKEMON_ENABLE | WAKEMON_SET_DEFAULTS | WAKEMON_MAKE_FATAL,
	};
	++checks;
	if (check(proc_rlimit_control(-1, RLIMIT_WAKEUPS_MONITOR, &params) == 0 && params.rate == 150,
			"enable wakeup monitor with defaults")) return 2;

	params = (struct wakeup_monitor_params){ .flags = WAKEMON_GET_PARAMS };
	++checks;
	if (check(proc_rlimit_control(-1, RLIMIT_WAKEUPS_MONITOR, &params) == 0 &&
			params.flags == (WAKEMON_ENABLE | WAKEMON_MAKE_FATAL) && params.rate == 150,
			"read enabled wakeup-monitor state")) return 3;

	params = (struct wakeup_monitor_params){ .flags = WAKEMON_DISABLE };
	++checks;
	if (check(proc_rlimit_control(-1, RLIMIT_WAKEUPS_MONITOR, &params) == 0,
			"disable wakeup monitor")) return 4;

	++checks;
	if (check(proc_rlimit_control(-1, RLIMIT_CPU_USAGE_MONITOR,
			(void*)(uintptr_t)CPUMON_MAKE_FATAL) == 0, "accept CPU monitor fatal flag")) return 5;

	++checks;
	if (check(proc_rlimit_control(-1, RLIMIT_THREAD_CPULIMITS,
			(void*)(uintptr_t)((10u << 8) | 25u)) == 0, "accept thread CPU limit")) return 6;

	errno = 0;
	++checks;
	if (check(proc_rlimit_control(-1, RLIMIT_THREAD_CPULIMITS,
			(void*)(uintptr_t)((10u << 8) | 100u)) == -1 && errno == EINVAL,
			"reject invalid thread CPU limit")) return 7;

	errno = 0;
	++checks;
	if (check(proc_rlimit_control(-1, RLIMIT_FOOTPRINT_INTERVAL,
			(void*)(uintptr_t)1) == 0, "accept footprint interval reset")) return 8;

	errno = 0;
	++checks;
	if (check(proc_rlimit_control(-1, RLIMIT_WAKEUPS_MONITOR, NULL) == -1 && errno == EFAULT,
			"reject null wakeup-monitor parameters")) return 9;

	errno = 0;
	++checks;
	if (check(proc_rlimit_control(0x7ffffffe, RLIMIT_CPU_USAGE_MONITOR,
			(void*)(uintptr_t)CPUMON_MAKE_FATAL) == -1 && errno == ESRCH,
			"reject unsupported process target")) return 10;

	printf("DARWIN_PROC_RLIMIT_CONTROL_OK checks=%u\n", checks);
	return 0;
}

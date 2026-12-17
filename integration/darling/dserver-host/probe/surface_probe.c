// Development probe: which commonly used task, thread, host and port routines
// of darlingserver's duct-tape layer abort or crash the server?
//
// Boots duct-tape in-process with minimal hooks (like the voucher test), then
// calls each routine with every small flavor/selector value in a forked child,
// so that an aborting stub (dtape_stub_unsafe) or a crash ends only that child.
// A routine that returns -- with any result -- is safe for the server; this
// probe does not judge whether the result is correct.
//
// It is not a pass/fail test: it prints one line per routine and selector that
// aborts or crashes, then a summary.

#include <darlingserver/duct-tape.h>
#include <darlingserver/duct-tape/hooks.h>
#include <darlingserver/duct-tape/task.h>

#include <kern/host.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <ipc/ipc_space.h>
#include <mach/mach_types.h>
#include <mach/port.h>

int printf(const char* format, ...);
int snprintf(char* buffer, unsigned long size, const char* format, ...);
void exit(int status);
void _exit(int status);
int fork(void);
int waitpid(int pid, int* status, int options);
int pipe(int fds[2]);
int close(int fd);
long read(int fd, void* buffer, unsigned long size);
long write(int fd, const void* buffer, unsigned long size);
int dup2(int old_fd, int new_fd);
int fflush(void* stream);
extern void* stdout;

kern_return_t task_info(task_t task, task_flavor_t flavor, task_info_t info, mach_msg_type_number_t* count);
kern_return_t thread_info(thread_t thread, thread_flavor_t flavor, thread_info_t info, mach_msg_type_number_t* count);
kern_return_t task_policy_get(task_t task, task_policy_flavor_t flavor, task_policy_t info, mach_msg_type_number_t* count, boolean_t* get_default);
kern_return_t task_policy_set(task_t task, task_policy_flavor_t flavor, task_policy_t info, mach_msg_type_number_t count);
kern_return_t thread_policy_get(thread_t thread, thread_policy_flavor_t flavor, thread_policy_t info, mach_msg_type_number_t* count, boolean_t* get_default);
kern_return_t thread_policy_set(thread_t thread, thread_policy_flavor_t flavor, thread_policy_t info, mach_msg_type_number_t count);
kern_return_t host_info(host_t host, host_flavor_t flavor, host_info_t info, mach_msg_type_number_t* count);
kern_return_t host_statistics(host_t host, host_flavor_t flavor, host_info_t info, mach_msg_type_number_t* count);
kern_return_t host_statistics64(host_t host, host_flavor_t flavor, host_info64_t info, mach_msg_type_number_t* count);
kern_return_t mach_port_allocate(ipc_space_t space, mach_port_right_t right, mach_port_name_t* name);
kern_return_t mach_port_get_attributes(ipc_space_t space, mach_port_name_t name, int flavor, mach_port_info_t info, mach_msg_type_number_t* count);
kern_return_t mach_port_set_attributes(ipc_space_t space, mach_port_name_t name, int flavor, mach_port_info_t info, mach_msg_type_number_t count);
kern_return_t mach_port_construct(ipc_space_t space, mach_port_options_t* options, uint64_t context, mach_port_name_t* name);

// -- hooks (as in tests/host/voucher_attr_test.c, but never exiting) ---------

static dtape_task_t* current_task_ptr;
static dtape_thread_t* current_thread_ptr;
static dtape_eternal_id_t next_eternal_id = 1;
static bool quiet = true;

static dtape_task_t* hook_current_task(void) { return current_task_ptr; }
static dtape_thread_t* hook_current_thread(void) { return current_thread_ptr; }
static void hook_timer_arm(uint64_t absolute_ns, bool override) { (void)absolute_ns; (void)override; }
static void hook_log(dtape_log_level_t level, const char* message) {
	if (!quiet || level >= dtape_log_level_error) {
		printf("    log[%d] %s\n", (int)level, message);
		fflush(stdout); // an aborting stub logs right before abort()
	}
}
static bool hook_log_enabled(dtape_log_level_t level) { return level >= dtape_log_level_warning; }
static void hook_get_load_info(dtape_load_info_t* info) { __builtin_memset(info, 0, sizeof(*info)); }
#define REFUSE(name) printf("    hook %s called\n", name)
static void hook_thread_suspend(void* ctx, dtape_thread_continuation_callback_f cb, void* cb_ctx, libsimple_lock_t* unlock_me) { (void)ctx; (void)cb; (void)cb_ctx; (void)unlock_me; REFUSE("thread_suspend (would block)"); fflush(stdout); _exit(3); }
static void hook_thread_resume(void* ctx) { (void)ctx; }
static void hook_thread_terminate(void* ctx) { (void)ctx; REFUSE("thread_terminate"); }
static dtape_thread_t* hook_thread_create_kernel(void) { REFUSE("thread_create_kernel"); return NULL; }
static void hook_thread_setup(void* ctx, dtape_thread_continuation_callback_f cb, void* cb_ctx) { (void)ctx; (void)cb; (void)cb_ctx; REFUSE("thread_setup"); }
static void hook_thread_set_pending_signal(void* ctx, int signal) { (void)ctx; (void)signal; }
static void hook_thread_set_pending_call_override(void* ctx, bool value) { (void)ctx; (void)value; }
static dtape_thread_t* hook_thread_lookup(int id, bool id_is_nsid, bool retain) { (void)id; (void)id_is_nsid; (void)retain; return NULL; }
static dtape_thread_t* hook_thread_lookup_eternal(dtape_eternal_id_t eid, bool retain) { (void)eid; (void)retain; return NULL; }
static dtape_thread_state_t hook_thread_get_state(void* ctx) { (void)ctx; return dtape_thread_state_running; }
static int hook_thread_send_signal(void* ctx, int signal) { (void)ctx; (void)signal; REFUSE("thread_send_signal"); return -1; }
static void hook_context_dispose(void* ctx) { (void)ctx; }
static dtape_eternal_id_t hook_eternal_id(void* ctx) { (void)ctx; return next_eternal_id++; }
static void hook_void(void) {}
static void hook_syscall_return(int code) { (void)code; REFUSE("current_thread_syscall_return"); }
static void hook_set_bsd_retval(uint32_t value) { (void)value; }
static bool hook_task_read_memory(void* ctx, uintptr_t address, void* buffer, size_t length) { (void)ctx; (void)address; (void)buffer; (void)length; return false; }
static bool hook_task_write_memory(void* ctx, uintptr_t address, const void* buffer, size_t length) { (void)ctx; (void)address; (void)buffer; (void)length; return false; }
static dtape_task_t* hook_task_lookup(int id, bool id_is_nsid, bool retain) { (void)id; (void)id_is_nsid; (void)retain; return NULL; }
static dtape_task_t* hook_task_lookup_eternal(dtape_eternal_id_t eid, bool retain) { (void)eid; (void)retain; return NULL; }
static bool hook_task_get_memory_info(void* ctx, dtape_memory_info_t* info) { (void)ctx; __builtin_memset(info, 0, sizeof(*info)); return true; }
static bool hook_task_get_memory_region_info(void* ctx, uintptr_t address, dtape_memory_region_info_t* info) { (void)ctx; (void)address; (void)info; return false; }
static uintptr_t hook_task_allocate_pages(void* ctx, size_t count, int protection, uintptr_t hint, dtape_memory_flags_t flags) { (void)ctx; (void)count; (void)protection; (void)hint; (void)flags; return 0; }
static int hook_task_free_pages(void* ctx, uintptr_t address, size_t count) { (void)ctx; (void)address; (void)count; return -1; }
static uintptr_t hook_task_map_file(void* ctx, int fd, size_t count, int protection, uintptr_t hint, size_t offset, dtape_memory_flags_t flags) { (void)ctx; (void)fd; (void)count; (void)protection; (void)hint; (void)offset; (void)flags; return 0; }
static uintptr_t hook_task_get_next_region(void* ctx, uintptr_t address) { (void)ctx; (void)address; return 0; }
static bool hook_task_change_protection(void* ctx, uintptr_t address, size_t count, int protection) { (void)ctx; (void)address; (void)count; (void)protection; return false; }
static bool hook_task_sync_memory(void* ctx, uintptr_t address, size_t size, int flags) { (void)ctx; (void)address; (void)size; (void)flags; return false; }
static bool hook_task_port_allowed(void* caller, void* target, dtape_task_port_flavor_t flavor) { (void)caller; (void)target; (void)flavor; return true; }

static const dtape_hooks_t hooks = {
	.current_task = hook_current_task, .current_thread = hook_current_thread, .timer_arm = hook_timer_arm,
	.log = hook_log, .log_enabled = hook_log_enabled, .get_load_info = hook_get_load_info,
	.thread_suspend = hook_thread_suspend, .thread_resume = hook_thread_resume, .thread_terminate = hook_thread_terminate,
	.thread_create_kernel = hook_thread_create_kernel, .thread_setup = hook_thread_setup,
	.thread_set_pending_signal = hook_thread_set_pending_signal, .thread_set_pending_call_override = hook_thread_set_pending_call_override,
	.thread_lookup = hook_thread_lookup, .thread_lookup_eternal = hook_thread_lookup_eternal, .thread_get_state = hook_thread_get_state,
	.thread_send_signal = hook_thread_send_signal, .thread_context_dispose = hook_context_dispose, .thread_eternal_id = hook_eternal_id,
	.current_thread_interrupt_disable = hook_void, .current_thread_interrupt_enable = hook_void,
	.current_thread_syscall_return = hook_syscall_return, .current_thread_set_bsd_retval = hook_set_bsd_retval,
	.task_read_memory = hook_task_read_memory, .task_write_memory = hook_task_write_memory,
	.task_lookup = hook_task_lookup, .task_lookup_eternal = hook_task_lookup_eternal,
	.task_get_memory_info = hook_task_get_memory_info, .task_get_memory_region_info = hook_task_get_memory_region_info,
	.task_allocate_pages = hook_task_allocate_pages, .task_free_pages = hook_task_free_pages, .task_map_file = hook_task_map_file,
	.task_get_next_region = hook_task_get_next_region, .task_change_protection = hook_task_change_protection,
	.task_sync_memory = hook_task_sync_memory, .task_context_dispose = hook_context_dispose,
	.task_eternal_id = hook_eternal_id, .task_port_allowed = hook_task_port_allowed,
};

// -- probing ------------------------------------------------------------------

static dtape_task_t* task_a;
static dtape_thread_t* thread_a;
static int context_a;
static unsigned probes, aborted, crashed, blocked;

typedef void (*probe_f)(int selector);

static void run(const char* name, probe_f probe, int first, int last) {
	for (int selector = first; selector <= last; ++selector) {
		int fds[2];
		if (pipe(fds) != 0) {
			printf("pipe failed\n");
			exit(1);
		}
		fflush(stdout);
		int pid = fork();
		if (pid == 0) {
			close(fds[0]);
			dup2(fds[1], 1);
			current_task_ptr = task_a;
			current_thread_ptr = thread_a;
			quiet = false;
			probe(selector);
			fflush(stdout);
			_exit(0);
		}
		close(fds[1]);
		char output[4096];
		long length = 0;
		for (;;) {
			long n = read(fds[0], output + length, sizeof(output) - 1 - (unsigned long)length);
			if (n <= 0) break;
			length += n;
			if (length >= (long)sizeof(output) - 1) break;
		}
		output[length] = '\0';
		close(fds[0]);
		int status = 0;
		waitpid(pid, &status, 0);
		++probes;
		int signal = status & 0x7f;
		int code = (status >> 8) & 0xff;
		if (signal == 0 && code == 0) {
			continue;
		}
		if (signal == 6) {
			++aborted;
			printf("ABORT  %s(%d)\n%s", name, selector, output);
		} else if (signal != 0) {
			++crashed;
			printf("CRASH  %s(%d) signal %d\n%s", name, selector, signal, output);
		} else if (code == 3) {
			++blocked;
			printf("BLOCKS %s(%d)\n%s", name, selector, output);
		} else {
			printf("EXIT%d  %s(%d)\n%s", code, name, selector, output);
		}
	}
}

static natural_t buffer[4096];

static void probe_task_info(int flavor) {
	mach_msg_type_number_t count = 1024;
	(void)task_info(&task_a->xnu_task, (task_flavor_t)flavor, (task_info_t)buffer, &count);
}
static void probe_thread_info(int flavor) {
	mach_msg_type_number_t count = 1024;
	(void)thread_info(current_thread(), (thread_flavor_t)flavor, (thread_info_t)buffer, &count);
}
static void probe_task_policy_get(int flavor) {
	mach_msg_type_number_t count = 64;
	boolean_t get_default = FALSE;
	(void)task_policy_get(&task_a->xnu_task, (task_policy_flavor_t)flavor, (task_policy_t)buffer, &count, &get_default);
}
static void probe_task_policy_set(int flavor) {
	__builtin_memset(buffer, 0, sizeof(buffer));
	(void)task_policy_set(&task_a->xnu_task, (task_policy_flavor_t)flavor, (task_policy_t)buffer, 4);
}
static void probe_thread_policy_get(int flavor) {
	mach_msg_type_number_t count = 64;
	boolean_t get_default = FALSE;
	(void)thread_policy_get(current_thread(), (thread_policy_flavor_t)flavor, (thread_policy_t)buffer, &count, &get_default);
}
static void probe_thread_policy_set(int flavor) {
	__builtin_memset(buffer, 0, sizeof(buffer));
	(void)thread_policy_set(current_thread(), (thread_policy_flavor_t)flavor, (thread_policy_t)buffer, 4);
}
static void probe_host_info(int flavor) {
	mach_msg_type_number_t count = 1024;
	(void)host_info(host_self(), (host_flavor_t)flavor, (host_info_t)buffer, &count);
}
static void probe_host_statistics(int flavor) {
	mach_msg_type_number_t count = 1024;
	(void)host_statistics(host_self(), (host_flavor_t)flavor, (host_info_t)buffer, &count);
}
static void probe_host_statistics64(int flavor) {
	mach_msg_type_number_t count = 1024;
	(void)host_statistics64(host_self(), (host_flavor_t)flavor, (host_info64_t)buffer, &count);
}
static mach_port_name_t receive_right(void) {
	mach_port_name_t name = MACH_PORT_NULL;
	if (mach_port_allocate(task_a->xnu_task.itk_space, MACH_PORT_RIGHT_RECEIVE, &name) != KERN_SUCCESS) {
		printf("    mach_port_allocate failed\n");
	}
	return name;
}
static void probe_port_get_attributes(int flavor) {
	mach_msg_type_number_t count = 64;
	(void)mach_port_get_attributes(task_a->xnu_task.itk_space, receive_right(), flavor, (mach_port_info_t)buffer, &count);
}
static void probe_port_set_attributes(int flavor) {
	__builtin_memset(buffer, 0, sizeof(buffer));
	buffer[0] = 1;
	(void)mach_port_set_attributes(task_a->xnu_task.itk_space, receive_right(), flavor, (mach_port_info_t)buffer, 4);
}
static void probe_port_construct(int bit) {
	mach_port_options_t options;
	__builtin_memset(&options, 0, sizeof(options));
	options.flags = (uint32_t)1 << bit;
	options.mpl.mpl_qlimit = 4;
	mach_port_name_t name = MACH_PORT_NULL;
	(void)mach_port_construct(task_a->xnu_task.itk_space, &options, 0x1234, &name);
}

int main(void) {
	dtape_init(&hooks);
#if __x86_64__
	task_a = dtape_task_create(NULL, 100, &context_a, dserver_rpc_architecture_x86_64);
#else
	task_a = dtape_task_create(NULL, 100, &context_a, dserver_rpc_architecture_arm64);
#endif
	thread_a = dtape_thread_create(task_a, 100, &context_a);
	if (!task_a || !thread_a) {
		printf("cannot create the probe task\n");
		return 1;
	}

	run("task_info", probe_task_info, 0, 40);
	run("thread_info", probe_thread_info, 0, 16);
	run("task_policy_get", probe_task_policy_get, 0, 20);
	run("task_policy_set", probe_task_policy_set, 0, 20);
	run("thread_policy_get", probe_thread_policy_get, 0, 16);
	run("thread_policy_set", probe_thread_policy_set, 0, 16);
	run("host_info", probe_host_info, 0, 20);
	run("host_statistics", probe_host_statistics, 0, 10);
	run("host_statistics64", probe_host_statistics64, 0, 10);
	run("mach_port_get_attributes", probe_port_get_attributes, 0, 20);
	run("mach_port_set_attributes", probe_port_set_attributes, 0, 20);
	run("mach_port_construct(flag bit)", probe_port_construct, 0, 20);

	printf("SUMMARY probes=%u aborted=%u crashed=%u blocked=%u\n", probes, aborted, crashed, blocked);
	return 0;
}

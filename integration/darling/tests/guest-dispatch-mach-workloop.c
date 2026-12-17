/* Deliver Mach messages through the same dispatch workloop API used by notifyd. */
#include <dispatch/dispatch.h>
#include <mach/mach.h>
#include <stdatomic.h>
#include <stdio.h>
#include <unistd.h>

typedef struct dispatch_mach_s* dispatch_mach_t;
typedef struct dispatch_mach_msg_s* dispatch_mach_msg_t;
typedef void (*mach_handler_t)(void*, unsigned long, dispatch_mach_msg_t, mach_error_t);

extern dispatch_queue_t dispatch_workloop_create_inactive(const char* label);
extern dispatch_mach_t dispatch_mach_create_f(const char* label, dispatch_queue_t queue,
		void* context, mach_handler_t handler);
extern void dispatch_mach_connect(dispatch_mach_t channel, mach_port_t receive,
		mach_port_t send, dispatch_mach_msg_t checkin);
extern mach_msg_header_t* dispatch_mach_msg_get_msg(dispatch_mach_msg_t message, size_t* size);

enum { MESSAGE_RECEIVED = 2, MESSAGE_ID = 27038, MESSAGE_COUNT = 3 };

struct delivery {
	dispatch_semaphore_t signal;
	atomic_int last_message;
};

static void receive_message(void* context, unsigned long reason, dispatch_mach_msg_t message,
		mach_error_t error)
{
	if (reason != MESSAGE_RECEIVED) return;
	struct delivery* delivery = context;
	mach_msg_header_t* header = dispatch_mach_msg_get_msg(message, NULL);
	atomic_store_explicit(&delivery->last_message, error == 0 ? header->msgh_id : 0,
			memory_order_release);
	dispatch_semaphore_signal(delivery->signal);
}

static int exercise_channel(dispatch_queue_t queue, const char* label, struct delivery* delivery)
{
	delivery->signal = dispatch_semaphore_create(0);
	mach_port_t port;
	if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS ||
			mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS)
		return 1;

	dispatch_mach_t channel = dispatch_mach_create_f(label, queue, delivery, receive_message);
	dispatch_mach_connect(channel, port, MACH_PORT_NULL, NULL);
	for (int i = 0; i < MESSAGE_COUNT; ++i) {
		mach_msg_header_t message = {
			.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0),
			.msgh_size = sizeof(message),
			.msgh_remote_port = port,
			.msgh_id = MESSAGE_ID + i,
		};
		mach_msg_return_t status = mach_msg(&message, MACH_SEND_MSG | MACH_SEND_TIMEOUT,
				sizeof(message), 0, MACH_PORT_NULL, 1000, MACH_PORT_NULL);
		if (status != MACH_MSG_SUCCESS) {
			fprintf(stderr, "%s send %d failed: %#x\n", label, i + 1, status);
			return 2;
		}
		if (dispatch_semaphore_wait(delivery->signal, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC))) {
			fprintf(stderr, "%s did not deliver message %d\n", label, i + 1);
			return 3;
		}
		if (atomic_load_explicit(&delivery->last_message, memory_order_acquire) != MESSAGE_ID + i) {
			fprintf(stderr, "%s delivered an unexpected message\n", label);
			return 4;
		}
	}
	return 0;
}

int main(void)
{
	static struct delivery serial_delivery, workloop_delivery;
	alarm(10);
	int result = exercise_channel(dispatch_queue_create("test.mach.serial", DISPATCH_QUEUE_SERIAL),
			"test.mach.serial", &serial_delivery);
	if (result != 0) return result;
	puts("serial dispatch Mach channel delivered all messages");

	dispatch_queue_t workloop = dispatch_workloop_create_inactive("test.mach.workloop");
	dispatch_activate(workloop);
	result = exercise_channel(workloop, "test.mach.workloop", &workloop_delivery);
	if (result != 0) return result;
	alarm(0);
	puts("DARWIN_DISPATCH_MACH_WORKLOOP_OK serial=3 workloop=3");
	return 0;
}

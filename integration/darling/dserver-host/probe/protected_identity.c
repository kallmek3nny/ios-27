/* Schedule a second task immediately after the exception RPC is enqueued.
 * Both request and reply travel through XNU's Mach queues. */
#include "dtape_test_harness.h"
#include <darlingserver/duct-tape/task.h>
#include <darlingserver/duct-tape/thread.h>
#include <kern/task.h>
#include <kern/task_ident.h>
#include <kern/thread.h>
#include <kern/ipc_kobject.h>
#include <ipc/ipc_kmsg.h>
#include <ipc/ipc_port.h>
#include <ipc/ipc_space.h>
#include <mach/mach_port.h>
#include <mach/mach_traps.h>
#include <mach/ndr.h>
#if defined(__aarch64__)
#include <mach/arm/thread_status.h>
#endif
#include <mach/thread_act.h>
#include <mach/task.h>

extern kern_return_t exception_deliver(thread_t, exception_type_t, mach_exception_data_t,
    mach_msg_type_number_t, struct exception_action *, lck_mtx_t *);

static process_t sender, receiver;
static mach_port_name_t receive_name;
static ipc_port_t handler;
static mach_msg_return_t send_result;
static kern_return_t reply_status;
static unsigned sends, received;
enum { WORKER_ID = 27158 };
static exception_type_t expected_exception = EXC_BAD_ACCESS;
static mach_exception_data_type_t codes[] = { 1, 0x123456789abcdefLL };

/* The simulator ABI uses 32-bit names even on a 64-bit host. */
struct user_header {
    mach_msg_bits_t bits;
    mach_msg_size_t size;
    mach_port_name_t remote, local, voucher;
    mach_msg_id_t id;
};

struct user_request {
    struct user_header head;
    mach_msg_body_t body;
    mach_port_name_t token;
    uint32_t padding;
    uint16_t reserved;
    uint8_t disposition, type;
    NDR_record_t ndr;
    uint64_t thread_id;
    exception_type_t exception;
    mach_msg_type_number_t count;
    int64_t code[2];
};
_Static_assert(sizeof(struct user_request) == 80, "mach_exc 2408 user layout");

static void respond(void) {
    struct {
        struct user_request msg;
        uint8_t trailer[MAX_TRAILER_SIZE];
    } buffer = {0};
    struct user_request *msg = &buffer.msg;
    struct mach_msg_overwrite_trap_args receive = {
        .msg = (user_addr_t)(uintptr_t)&buffer,
        .option = MACH_RCV_MSG | MACH_RCV_TIMEOUT,
        .rcv_size = sizeof(buffer),
        .rcv_name = receive_name,
    };
    CHECK_KR(mach_msg_overwrite_trap(&receive), MACH_MSG_SUCCESS);
    CHECK(msg->head.id == 2408 && msg->head.local == receive_name);
    CHECK(msg->head.size == sizeof(*msg) && (msg->head.bits & MACH_MSGH_BITS_COMPLEX));
    CHECK(MACH_MSGH_BITS_REMOTE(msg->head.bits) == MACH_MSG_TYPE_PORT_SEND_ONCE);
    CHECK(msg->body.msgh_descriptor_count == 1 && msg->type == MACH_MSG_PORT_DESCRIPTOR);
    CHECK(msg->disposition == MACH_MSG_TYPE_PORT_SEND);
    ipc_space_t space = receiver.task->xnu_task.itk_space;
    ipc_port_t identity = IP_NULL;
    CHECK_KR(ipc_port_translate_send(space, msg->token, &identity), KERN_SUCCESS);
    CHECK(ip_kotype(identity) == IKOT_TASK_ID_TOKEN);
    ip_unlock(identity);
    CHECK(msg->thread_id == WORKER_ID && msg->exception == expected_exception);
    CHECK(msg->count == 2 && msg->code[0] == codes[0]);
    CHECK(msg->code[1] == (expected_exception == EXC_BREAKPOINT ? 0 : codes[1]));
    CHECK_KR(mach_port_deallocate(space, msg->token), KERN_SUCCESS);
    ++received;

    struct {
        struct user_header head;
        NDR_record_t ndr;
        kern_return_t status;
    } reply = {
        .head = { .bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MOVE_SEND_ONCE, 0),
                  .remote = msg->head.remote, .size = sizeof(reply), .id = 2508 },
        .ndr = msg->ndr,
        .status = reply_status,
    };
    struct mach_msg_overwrite_trap_args send = {
        .msg = (user_addr_t)(uintptr_t)&reply,
        .option = MACH_SEND_MSG | MACH_SEND_TIMEOUT,
        .send_size = sizeof(reply),
    };
    CHECK_KR(mach_msg_overwrite_trap(&send), MACH_MSG_SUCCESS);
}

extern mach_msg_return_t __real_ipc_kmsg_send(ipc_kmsg_t, mach_msg_option_t, mach_msg_timeout_t);

mach_msg_return_t __wrap_ipc_kmsg_send(ipc_kmsg_t kmsg, mach_msg_option_t option,
                                     mach_msg_timeout_t timeout) {
    if (!handler || kmsg->ikm_header->msgh_remote_port != handler)
        return __real_ipc_kmsg_send(kmsg, option, timeout);
    CHECK(kmsg->ikm_header->msgh_id == 2408);
    ++sends;
    if (send_result) return send_result;
    mach_msg_return_t result = __real_ipc_kmsg_send(kmsg, option, timeout);
    if (result == MACH_MSG_SUCCESS) {
        become(&receiver);
        respond();
        become(&sender);
    }
    return result;
}

int main(void) {
    harness_boot();
    process_create(&sender, 27058);
    process_create(&receiver, 27059);
    // Spotlight configures individual workers. The thread ID must differ from the PID.
    sender.thread = dtape_thread_create(sender.task, WORKER_ID, &sender.context);
    CHECK(sender.thread != NULL);
    become(&receiver);
    harness_ready();
    ipc_space_t space = receiver.task->xnu_task.itk_space;
    mach_msg_type_name_t type = 0;
    CHECK_KR(mach_port_allocate(space, MACH_PORT_RIGHT_RECEIVE, &receive_name), KERN_SUCCESS);
    CHECK_KR(mach_port_extract_right(space, receive_name, MACH_MSG_TYPE_MAKE_SEND, &handler, &type),
             KERN_SUCCESS);
    CHECK(IP_VALID(handler) && type == MACH_MSG_TYPE_PORT_SEND);
    CHECK(ip_to_object(IP_NULL) == IO_NULL);
    CHECK(ip_to_object(IP_DEAD) == IO_DEAD);
    CHECK(ip_to_object(handler) == &handler->ip_object);
    become(&sender);
    thread_t thread = &sender.thread->xnu_thread;
    task_t task = &sender.task->xnu_task;
    const exception_mask_t mask = EXC_MASK_BAD_ACCESS | EXC_MASK_SOFTWARE;
    const exception_behavior_t mode = MACH_EXCEPTION_CODES | EXCEPTION_IDENTITY_PROTECTED;
#if defined(__aarch64__)
    const thread_state_flavor_t flavor = ARM_EXCEPTION_STATE64;
#else
    const thread_state_flavor_t flavor = 0;
#endif
    CHECK_KR(thread_set_exception_ports(thread, mask, handler, EXCEPTION_IDENTITY_PROTECTED, flavor),
             KERN_INVALID_ARGUMENT);
    CHECK_KR(thread_set_exception_ports(thread, mask, handler, mode, flavor), KERN_SUCCESS);
    CHECK(handler->ip_srights == 2);
    exception_mask_t masks[EXC_TYPES_COUNT];
    ipc_port_t ports[EXC_TYPES_COUNT];
    exception_behavior_t modes[EXC_TYPES_COUNT];
    thread_state_flavor_t flavors[EXC_TYPES_COUNT];
    mach_msg_type_number_t n = EXC_TYPES_COUNT;
    CHECK_KR(thread_get_exception_ports_from_user(thread->ith_self, mask, masks, &n, ports, modes, flavors),
             KERN_SUCCESS);
    CHECK(n == 1 && masks[0] == mask && ports[0] == handler && modes[0] == mode && flavors[0] == flavor);
    ipc_port_release_send(ports[0]);
    for (unsigned i = 0; i < 2; ++i) {
        reply_status = i ? KERN_FAILURE : KERN_SUCCESS;
        CHECK_KR(exception_deliver(thread, EXC_BAD_ACCESS, codes, 2, thread->exc_actions,
                                   &thread->mutex), reply_status);
        CHECK(handler->ip_srights == 2);
    }
    CHECK(sends == 2 && received == 2);
    n = EXC_TYPES_COUNT;
    CHECK_KR(thread_swap_exception_ports(thread, mask, IP_NULL, EXCEPTION_DEFAULT, 0,
                                        masks, &n, ports, modes, flavors), KERN_SUCCESS);
    CHECK(n == 1 && ports[0] == handler && masks[0] == mask && modes[0] == mode);
    ipc_port_release_send(ports[0]);
    CHECK(handler->ip_srights == 0);
    CHECK_KR(task_set_exception_ports(task, mask, ipc_port_make_send(handler), mode, 0), KERN_SUCCESS);
    reply_status = KERN_SUCCESS;
    CHECK_KR(exception_deliver(thread, EXC_BAD_ACCESS, codes, 2, task->exc_actions,
                               &task->itk_lock_data), KERN_SUCCESS);
    send_result = MACH_SEND_INVALID_DEST;
    CHECK_KR(exception_deliver(thread, EXC_BAD_ACCESS, codes, 2, task->exc_actions,
                               &task->itk_lock_data), MACH_SEND_INVALID_DEST);
    CHECK(sends == 4 && received == 3 && handler->ip_srights == 2);
    n = EXC_TYPES_COUNT;
    CHECK_KR(task_swap_exception_ports(task, mask, IP_NULL, EXCEPTION_DEFAULT, 0,
                                      masks, &n, ports, modes, flavors), KERN_SUCCESS);
    CHECK(n == 1 && ports[0] == handler && masks[0] == mask && modes[0] == mode);
    ipc_port_release_send(ports[0]);
    CHECK(handler->ip_srights == 0);
    // Drive the same SIGTRAP/SI_TKILL translation as the simulator guest test.
    expected_exception = EXC_BREAKPOINT;
    reply_status = KERN_SUCCESS;
    send_result = MACH_MSG_SUCCESS;
    CHECK_KR(thread_set_exception_ports(thread, EXC_MASK_BREAKPOINT, ipc_port_make_send(handler),
                                        mode, flavor), KERN_SUCCESS);
    dtape_thread_process_signal(sender.thread, 5, 5, -6, 0);
    CHECK(sends == 5 && received == 4 && handler->ip_srights == 1);
    CHECK_KR(thread_set_exception_ports(thread, EXC_MASK_BREAKPOINT, IP_NULL, EXCEPTION_DEFAULT, 0),
             KERN_SUCCESS);
    CHECK(handler->ip_srights == 0);
    become(&receiver);
    CHECK_KR(mach_port_mod_refs(space, receive_name, MACH_PORT_RIGHT_RECEIVE, -1), KERN_SUCCESS);
    printf("PROTECTED_IDENTITY_OK checks=%u sent=%u received=%u\n", checks, sends, received);
    return 0;
}

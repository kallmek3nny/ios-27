/* Exercise the 24A434 SpotlightIndex registration and Mach message 2408. */
#include <mach/mach.h>
#include <mach/ndr.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#ifndef EXCEPTION_IDENTITY_PROTECTED
#define EXCEPTION_IDENTITY_PROTECTED 4
#endif

struct request {
    mach_msg_header_t head;
    mach_msg_body_t body;
    mach_msg_port_descriptor_t token;
    NDR_record_t ndr;
    uint64_t thread_id;
    exception_type_t exception;
    mach_msg_type_number_t count;
    int64_t code[2];
    mach_msg_trailer_t trailer;
};

static mach_port_t port;
static uint64_t expected_id;
static volatile sig_atomic_t forwarded;

static void trap(int sig) { forwarded = sig; }

static void *receive(void *unused) {
    (void)unused;
    struct request msg = {0};
    kern_return_t kr = mach_msg(&msg.head, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0,
                               sizeof(msg), port, 5000, MACH_PORT_NULL);
    if (kr != MACH_MSG_SUCCESS) {
        fprintf(stderr, "receive failed %#x\n", kr);
        return (void *)1;
    }
    int valid = msg.head.msgh_id == 2408 && (msg.head.msgh_bits & MACH_MSGH_BITS_COMPLEX) &&
        msg.body.msgh_descriptor_count == 1 && msg.token.type == MACH_MSG_PORT_DESCRIPTOR &&
        msg.token.disposition == MACH_MSG_TYPE_PORT_SEND && MACH_PORT_VALID(msg.token.name) &&
        msg.token.name != mach_task_self() && msg.thread_id == expected_id &&
        msg.exception == EXC_BREAKPOINT && msg.count == 2 &&
        msg.head.msgh_size == offsetof(struct request, trailer);
    fprintf(stderr, "received id=%d size=%u descriptors=%u thread=%llu exception=%d codes=%u\n",
            msg.head.msgh_id, msg.head.msgh_size, msg.body.msgh_descriptor_count,
            (unsigned long long)msg.thread_id, msg.exception, msg.count);
    struct {
        mach_msg_header_t head;
        NDR_record_t ndr;
        kern_return_t status;
    } reply = {
        .head = {
            .msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MOVE_SEND_ONCE, 0),
            .msgh_remote_port = msg.head.msgh_remote_port,
            .msgh_id = msg.head.msgh_id + 100,
        },
        .ndr = msg.ndr,
        .status = valid ? KERN_SUCCESS : KERN_FAILURE,
    };
    kr = mach_msg(&reply.head, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof(reply), 0,
                  MACH_PORT_NULL, 2000, MACH_PORT_NULL);
    if (msg.body.msgh_descriptor_count == 1 && MACH_PORT_VALID(msg.token.name))
        mach_port_deallocate(mach_task_self(), msg.token.name);
    return valid && kr == MACH_MSG_SUCCESS ? NULL : (void *)1;
}

int main(void) {
    alarm(12);
    thread_t thread = mach_thread_self();
    thread_identifier_info_data_t info = {0};
    mach_msg_type_number_t n = THREAD_IDENTIFIER_INFO_COUNT;
    if (thread_info(thread, THREAD_IDENTIFIER_INFO, (thread_info_t)&info, &n) || !info.thread_id) return 1;
    expected_id = info.thread_id;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) ||
        mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND)) return 2;

    exception_mask_t mask = EXC_MASK_BAD_ACCESS | EXC_MASK_SOFTWARE;
    exception_behavior_t mode = EXCEPTION_IDENTITY_PROTECTED | MACH_EXCEPTION_CODES;
    if (thread_set_exception_ports(thread, mask, port, EXCEPTION_IDENTITY_PROTECTED,
                                   ARM_EXCEPTION_STATE64) != KERN_INVALID_ARGUMENT) return 3;
    kern_return_t kr = thread_set_exception_ports(thread, mask, port, mode, ARM_EXCEPTION_STATE64);
    fprintf(stderr, "Spotlight mode=%#x mask=%#x flavor=%d registration=%d\n",
            mode, mask, ARM_EXCEPTION_STATE64, kr);
    if (kr != KERN_SUCCESS) return 4;
    exception_mask_t masks[EXC_TYPES_COUNT];
    exception_handler_t handlers[EXC_TYPES_COUNT];
    exception_behavior_t modes[EXC_TYPES_COUNT];
    thread_state_flavor_t flavors[EXC_TYPES_COUNT];
    n = EXC_TYPES_COUNT;
    if (thread_get_exception_ports(thread, mask, masks, &n, handlers, modes, flavors) ||
        n != 1 || masks[0] != mask || handlers[0] != port || modes[0] != mode ||
        flavors[0] != ARM_EXCEPTION_STATE64) return 5;
    mach_port_deallocate(mach_task_self(), handlers[0]);
    n = EXC_TYPES_COUNT;
    if (thread_swap_exception_ports(thread, mask, MACH_PORT_NULL, EXCEPTION_DEFAULT, 0,
                                    masks, &n, handlers, modes, flavors) || n != 1 ||
        handlers[0] != port || modes[0] != mode || masks[0] != mask) return 6;
    mach_port_deallocate(mach_task_self(), handlers[0]);
    fprintf(stderr, "PROTECTED_REGISTRATION_OK\n");

    /* A self-directed signal needs no instruction or PC modification to resume. */
    if (signal(SIGTRAP, trap) == SIG_ERR || thread_set_exception_ports(thread,
            EXC_MASK_BREAKPOINT, port, mode, ARM_EXCEPTION_STATE64)) return 7;
    pthread_t receiver;
    if (pthread_create(&receiver, NULL, receive, NULL)) return 8;
    if (pthread_kill(pthread_self(), SIGTRAP)) return 9;
    void *result = NULL;
    if (pthread_join(receiver, &result) || result || forwarded) return 10;
    if (thread_set_exception_ports(thread, EXC_MASK_BREAKPOINT, MACH_PORT_NULL,
                                   EXCEPTION_DEFAULT, 0)) return 11;
    mach_port_destroy(mach_task_self(), port);
    mach_port_deallocate(mach_task_self(), thread);
    alarm(0);
    puts("DARWIN_PROTECTED_IDENTITY_OK");
    return 0;
}

/* Check spawn port handoff across two real XNU IPC spaces. A child must be
 * able to send after the parent releases its original userspace send right. */
#include "dtape_test_harness.h"
#include <darlingserver/duct-tape/task.h>
#include <kern/task.h>
#include <ipc/ipc_port.h>
#include <ipc/ipc_space.h>
#include <mach/mach_port.h>
#include <mach/mach_traps.h>
#include <mach/task.h>

struct message {
    mach_msg_bits_t bits;
    mach_msg_size_t size;
    mach_port_name_t remote, local, voucher;
    mach_msg_id_t id;
    uint64_t value;
};
_Static_assert(sizeof(struct message) == 32, "user Mach message layout");

int main(void) {
    process_t parent = {0}, child = {0};
    harness_boot();
    process_create(&parent, 27060);
    process_create(&child, 27061);
    become(&parent);
    harness_ready();
    task_t source = &parent.task->xnu_task, target = &child.task->xnu_task;
    ipc_space_t space = source->itk_space;
    ipc_port_t before = source->itk_bootstrap, endpoint = IP_NULL;
    mach_port_name_t name;
    CHECK_KR(mach_port_allocate(space, MACH_PORT_RIGHT_RECEIVE, &name), KERN_SUCCESS);
    CHECK_KR(ipc_port_translate_receive(space, name, &endpoint), KERN_SUCCESS);
    ip_unlock(endpoint);
    CHECK_KR(mach_port_insert_right(space, name, ipc_port_make_send(endpoint), MACH_MSG_TYPE_PORT_SEND),
             KERN_SUCCESS);
    CHECK(endpoint->ip_srights == 1);

    int status = 0;
    uint32_t registered[] = {name, 0, name};
    CHECK(!dtape_spawn_ports_copy(parent.task, true, name, registered, TASK_PORT_REGISTER_MAX + 1, &status));
    CHECK(status == KERN_INVALID_ARGUMENT && endpoint->ip_srights == 1);
    // One invalid name after two good copies must undo both acquired rights.
    uint32_t invalid[] = {name, 0x7fffff01};
    CHECK(!dtape_spawn_ports_copy(parent.task, true, name, invalid, 2, &status));
    CHECK(status != KERN_SUCCESS && endpoint->ip_srights == 1);
    dtape_spawn_ports_t *copy = dtape_spawn_ports_copy(parent.task, true, name, registered, 3, &status);
    CHECK(copy && status == KERN_SUCCESS && endpoint->ip_srights == 4);
    dtape_spawn_ports_dispose(copy);
    CHECK(endpoint->ip_srights == 1);

    copy = dtape_spawn_ports_copy(parent.task, true, name, registered, 3, &status);
    CHECK(copy && status == KERN_SUCCESS);
    CHECK_KR(mach_port_deallocate(space, name), KERN_SUCCESS);
    CHECK(endpoint->ip_srights == 3);
    become(&child);
    dtape_spawn_ports_apply(child.task, copy);
    CHECK(source->itk_bootstrap == before && target->itk_bootstrap == endpoint);
    CHECK(target->itk_registered[0] == endpoint && target->itk_registered[1] == IP_NULL &&
          target->itk_registered[2] == endpoint);

    ipc_port_t bootstrap;
    CHECK_KR(task_get_special_port_from_user(target->itk_self, TASK_BOOTSTRAP_PORT, &bootstrap),
             KERN_SUCCESS);
    mach_port_name_t destination = ipc_port_copyout_send(bootstrap, target->itk_space);
    CHECK(MACH_PORT_VALID(destination));
    struct message msg = {
        .bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0), .size = sizeof(msg),
        .remote = destination, .id = 27060, .value = 0x123456789abcdefULL,
    };
    struct mach_msg_overwrite_trap_args send = {
        .msg = (user_addr_t)(uintptr_t)&msg, .option = MACH_SEND_MSG | MACH_SEND_TIMEOUT,
        .send_size = sizeof(msg),
    };
    CHECK_KR(mach_msg_overwrite_trap(&send), MACH_MSG_SUCCESS);
    CHECK_KR(mach_port_deallocate(target->itk_space, destination), KERN_SUCCESS);
    CHECK_KR(task_set_special_port_internal(target, TASK_BOOTSTRAP_PORT, IP_NULL), KERN_SUCCESS);
    CHECK_KR(mach_ports_register(target, NULL, 0), KERN_SUCCESS);

    become(&parent);
    struct { struct message msg; uint8_t trailer[MAX_TRAILER_SIZE]; } buffer = {0};
    struct mach_msg_overwrite_trap_args receive = {
        .msg = (user_addr_t)(uintptr_t)&buffer, .option = MACH_RCV_MSG | MACH_RCV_TIMEOUT,
        .rcv_name = name, .rcv_size = sizeof(buffer),
    };
    CHECK_KR(mach_msg_overwrite_trap(&receive), MACH_MSG_SUCCESS);
    CHECK(buffer.msg.local == name && buffer.msg.id == msg.id && buffer.msg.value == msg.value);
    CHECK(endpoint->ip_srights == 0);
    CHECK_KR(mach_port_mod_refs(space, name, MACH_PORT_RIGHT_RECEIVE, -1), KERN_SUCCESS);
    printf("SPAWN_PORTS_OK checks=%u\n", checks);
    return 0;
}

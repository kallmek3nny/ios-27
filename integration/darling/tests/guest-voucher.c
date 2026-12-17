/* A real voucher object must retain and return the supplied user-data bytes,
 * and the BANK and PTHPRIORITY keys that libdispatch uses must have managers. */
#include <mach/mach.h>
#include <mach/mach_voucher.h>
#include <mach/mach_voucher_types.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static unsigned checks;
#define CHECK(c) do { ++checks; if (!(c)) { fprintf(stderr, "line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

/* <bank/bank_types.h> and <voucher/ipc_pthread_priority_types.h> are not SDK headers */
#define BANK_CREATE_COMMAND 610u        /* MACH_VOUCHER_ATTR_BANK_CREATE */
#define BANK_ORIGINATOR_PID_ACTION 1u   /* BANK_ORIGINATOR_PID */
#define BANK_PERSONA_ID_ACTION 3u       /* BANK_PERSONA_ID */
#define PTHPRIORITY_CREATE_COMMAND 710u /* MACH_VOUCHER_ATTR_PTHPRIORITY_CREATE */

static int32_t originator_pid(mach_port_t voucher) {
    int32_t pid = -1;
    mach_voucher_attr_content_size_t size = sizeof(pid);
    kern_return_t status = mach_voucher_attr_command(voucher, MACH_VOUCHER_ATTR_KEY_BANK, BANK_ORIGINATOR_PID_ACTION,
                                                     NULL, 0, (mach_voucher_attr_content_t)&pid, &size);
    if (status) fprintf(stderr, "originator query status=%d\n", status);
    CHECK(status == KERN_SUCCESS && size == sizeof(pid));
    return pid;
}

int main(void) {
    struct recipe { uint32_t key, command, previous, content_size; uint64_t value; } data = {
        .key = MACH_VOUCHER_ATTR_KEY_USER_DATA, .command = MACH_VOUCHER_ATTR_USER_DATA_STORE,
        .previous = MACH_PORT_NULL, .content_size = sizeof(uint64_t),
        .value = UINT64_C(0x2711223344556677)};
    _Static_assert(offsetof(struct recipe, value) == sizeof(mach_voucher_attr_recipe_data_t), "recipe ABI");
    mach_port_t voucher = MACH_PORT_NULL;
    kern_return_t status = host_create_mach_voucher(mach_host_self(), (void *)&data, sizeof(data), &voucher);
    if (status) fprintf(stderr, "voucher creation status=%d\n", status);
    CHECK(status == KERN_SUCCESS && MACH_PORT_VALID(voucher));
    unsigned char returned[64] = {0};
    mach_voucher_attr_content_size_t length = sizeof(returned);
    CHECK(mach_voucher_extract_attr_content(voucher, MACH_VOUCHER_ATTR_KEY_USER_DATA, returned, &length) == KERN_SUCCESS);
    CHECK(length == sizeof(data.value) && memcmp(returned, &data.value, length) == 0);
    CHECK(mach_port_deallocate(mach_task_self(), voucher) == KERN_SUCCESS);
    voucher = MACH_PORT_NULL;
    CHECK(host_create_mach_voucher(mach_host_self(), NULL, 0, &voucher) == KERN_SUCCESS && voucher == MACH_PORT_NULL);

    /* libdispatch's task voucher (_voucher_task_mach_voucher_init); a failure here is
     * "BUG IN CLIENT OF LIBDISPATCH: Could not create task mach voucher" */
    mach_voucher_attr_recipe_data_t bank = {
        .key = MACH_VOUCHER_ATTR_KEY_BANK, .command = BANK_CREATE_COMMAND,
        .previous_voucher = MACH_PORT_NULL, .content_size = 0};
    mach_port_t task_voucher = MACH_PORT_NULL;
    status = host_create_mach_voucher(mach_host_self(), (mach_voucher_attr_raw_recipe_array_t)&bank, sizeof(bank), &task_voucher);
    if (status) fprintf(stderr, "bank voucher status=%d\n", status);
    CHECK(status == KERN_SUCCESS && MACH_PORT_VALID(task_voucher));
    CHECK(originator_pid(task_voucher) == getpid());
    uint32_t persona = 0;
    length = sizeof(persona);
    CHECK(mach_voucher_attr_command(task_voucher, MACH_VOUCHER_ATTR_KEY_BANK, BANK_PERSONA_ID_ACTION, NULL, 0,
                                    (mach_voucher_attr_content_t)&persona, &length) == KERN_SUCCESS);
    CHECK(length == sizeof(persona) && persona == UINT32_MAX); /* PERSONA_ID_NONE */
    char description[512] = {0};
    length = sizeof(description);
    CHECK(mach_voucher_extract_attr_content(task_voucher, MACH_VOUCHER_ATTR_KEY_BANK,
                                            (mach_voucher_attr_content_t)description, &length) == KERN_SUCCESS);
    CHECK(length > 0 && strncmp(description, " Bank Context for a pid ", 24) == 0);

    /* the voucher survives a message to ourselves: send preprocessing and
     * receive postprocessing turn it back into this task's voucher */
    mach_port_t port = MACH_PORT_NULL;
    CHECK(mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) == KERN_SUCCESS);
    CHECK(mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) == KERN_SUCCESS);
    mach_msg_header_t message = {
        .msgh_bits = MACH_MSGH_BITS_SET(MACH_MSG_TYPE_COPY_SEND, 0, MACH_MSG_TYPE_COPY_SEND, 0),
        .msgh_size = sizeof(mach_msg_header_t), .msgh_remote_port = port, .msgh_local_port = MACH_PORT_NULL,
        .msgh_voucher_port = task_voucher, .msgh_id = 0x766f7563};
    CHECK(mach_msg(&message, MACH_SEND_MSG, sizeof(message), 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE,
                   MACH_PORT_NULL) == MACH_MSG_SUCCESS);
    struct { mach_msg_header_t header; mach_msg_max_trailer_t trailer; } received;
    memset(&received, 0, sizeof(received));
    CHECK(mach_msg(&received.header, MACH_RCV_MSG | MACH_RCV_VOUCHER, 0, sizeof(received), port,
                   MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL) == MACH_MSG_SUCCESS);
    CHECK(received.header.msgh_id == 0x766f7563);
    CHECK(MACH_MSGH_BITS_VOUCHER(received.header.msgh_bits) == MACH_MSG_TYPE_MOVE_SEND);
    CHECK(MACH_PORT_VALID(received.header.msgh_voucher_port));
    CHECK(originator_pid(received.header.msgh_voucher_port) == getpid());
    CHECK(mach_port_deallocate(mach_task_self(), received.header.msgh_voucher_port) == KERN_SUCCESS);
    CHECK(mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_RECEIVE, -1) == KERN_SUCCESS);
    CHECK(mach_port_deallocate(mach_task_self(), port) == KERN_SUCCESS);
    CHECK(mach_port_deallocate(mach_task_self(), task_voucher) == KERN_SUCCESS);

    /* a QoS voucher: user-initiated (QoS 4) at relative priority -3 */
    struct priority_recipe { uint32_t key, command, previous, content_size, value; } priority = {
        .key = MACH_VOUCHER_ATTR_KEY_PTHPRIORITY, .command = PTHPRIORITY_CREATE_COMMAND,
        .previous = MACH_PORT_NULL, .content_size = sizeof(uint32_t),
        .value = (1u << (8 + 4 - 1)) | (uint8_t)(-3 - 1)};
    _Static_assert(offsetof(struct priority_recipe, value) == sizeof(mach_voucher_attr_recipe_data_t), "recipe ABI");
    mach_port_t qos_voucher = MACH_PORT_NULL;
    status = host_create_mach_voucher(mach_host_self(), (mach_voucher_attr_raw_recipe_array_t)&priority, sizeof(priority), &qos_voucher);
    if (status) fprintf(stderr, "priority voucher status=%d\n", status);
    CHECK(status == KERN_SUCCESS && MACH_PORT_VALID(qos_voucher));
    uint32_t value = 0;
    length = sizeof(value);
    CHECK(mach_voucher_extract_attr_content(qos_voucher, MACH_VOUCHER_ATTR_KEY_PTHPRIORITY,
                                            (mach_voucher_attr_content_t)&value, &length) == KERN_SUCCESS);
    CHECK(length == sizeof(value) && value == priority.value);
    CHECK(mach_port_deallocate(mach_task_self(), qos_voucher) == KERN_SUCCESS);

    printf("DARWIN_VOUCHER_OK checks=%u user_data=roundtrip empty=ok bank=task,ipc pthpriority=ok\n", checks);
    return 0;
}

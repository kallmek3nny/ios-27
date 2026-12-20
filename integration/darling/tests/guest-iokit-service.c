/* IOKit registry and power registration for a simulator without host IOKit. */
#include <IOKit/IOReturn.h>
#include <mach/mach.h>
#include <mach/mig.h>
#include <mach/notify.h>
#include <stdio.h>
#include <string.h>

#include "iokitServer.h"

extern mach_port_t bootstrap_port;
extern kern_return_t bootstrap_check_in(mach_port_t, const char *, mach_port_t *);

static mach_port_t master_port;
static mach_port_t port_set;
static mach_port_t power_root;

enum object_kind { CONNECTION, NOTIFIER };
static struct object {
	mach_port_t port;
	enum object_kind kind;
	mach_port_t wake_port;
	io_async_ref64_t reference;
	mach_msg_type_number_t reference_count;
} objects[64];

static struct object *find_object(mach_port_t port)
{
	for (size_t i = 0; i < sizeof(objects) / sizeof(objects[0]); ++i) {
		if (objects[i].port == port)
			return &objects[i];
	}
	return NULL;
}

static kern_return_t make_receive_port(mach_port_t *port)
{
	mach_port_t task = mach_task_self();
	kern_return_t result = mach_port_allocate(task, MACH_PORT_RIGHT_RECEIVE, port);
	if (result != KERN_SUCCESS)
		return result;
	result = mach_port_move_member(task, *port, port_set);
	if (result != KERN_SUCCESS)
		mach_port_destroy(task, *port);
	return result;
}

static kern_return_t make_object(enum object_kind kind, struct object **object)
{
	struct object *slot = find_object(MACH_PORT_NULL);
	if (!slot)
		return kIOReturnNoResources;

	mach_port_t port;
	kern_return_t result = make_receive_port(&port);
	if (result != KERN_SUCCESS)
		return result;
	mach_port_t previous;
	result = mach_port_request_notification(mach_task_self(), port, MACH_NOTIFY_NO_SENDERS,
	                                        1, port, MACH_MSG_TYPE_MAKE_SEND_ONCE, &previous);
	if (result != KERN_SUCCESS) {
		mach_port_destroy(mach_task_self(), port);
		return result;
	}
	*slot = (struct object){ .port = port, .kind = kind };
	*object = slot;
	return KERN_SUCCESS;
}

static void release_object(struct object *object)
{
	if (MACH_PORT_VALID(object->wake_port))
		mach_port_deallocate(mach_task_self(), object->wake_port);
	mach_port_destroy(mach_task_self(), object->port);
	*object = (struct object){0};
}

kern_return_t is_io_registry_entry_from_path(mach_port_t master, io_string_t path,
                                             mach_port_t *entry)
{
	if (master != master_port)
		return kIOReturnBadArgument;
	*entry = strcmp(path, "IOPower:/IOPowerConnection/IOPMrootDomain") == 0
	         ? power_root : MACH_PORT_NULL;
	if (*entry != MACH_PORT_NULL)
		fputs("ios27-iokit: resolved IOPMrootDomain\n", stderr);
	else
		fprintf(stderr, "ios27-iokit: registry path unavailable: %.512s\n", path);
	return KERN_SUCCESS;
}

kern_return_t is_io_service_open_extended(mach_port_t service, task_t owner,
                                          uint32_t type, NDR_record_t ndr,
                                          io_buf_ptr_t properties,
                                          mach_msg_type_number_t property_count,
                                          kern_return_t *result, mach_port_t *connection)
{
	(void)ndr;
	if (service != power_root || type != 0 || property_count != 0)
		return kIOReturnUnsupported;

	struct object *object;
	*result = make_object(CONNECTION, &object);
	*connection = *result == KERN_SUCCESS ? object->port : MACH_PORT_NULL;
	if (MACH_PORT_VALID(owner))
		mach_port_deallocate(mach_task_self(), owner);
	if (properties)
		vm_deallocate(mach_task_self(), (vm_address_t)properties, property_count);
	if (*connection != MACH_PORT_NULL)
		fputs("ios27-iokit: opened power connection\n", stderr);
	return KERN_SUCCESS;
}

kern_return_t is_io_service_add_interest_notification_64(mach_port_t service,
    io_name_t interest, mach_port_t wake_port, io_async_ref64_t reference,
    mach_msg_type_number_t reference_count, mach_port_t *notification)
{
	if (service != power_root || strcmp(interest, "IOAppPowerStateInterest") != 0 ||
	    !MACH_PORT_VALID(wake_port) || reference_count > sizeof(io_async_ref64_t) / sizeof(*reference))
		return kIOReturnBadArgument;

	struct object *object;
	kern_return_t result = make_object(NOTIFIER, &object);
	if (result != KERN_SUCCESS)
		return result;
	object->wake_port = wake_port;
	object->reference_count = reference_count;
	memcpy(object->reference, reference, reference_count * sizeof(*reference));
	*notification = object->port;
	fputs("ios27-iokit: registered IOAppPowerStateInterest\n", stderr);
	return KERN_SUCCESS;
}

kern_return_t is_io_service_close(mach_port_t connection)
{
	struct object *object = find_object(connection);
	if (!object || object->kind != CONNECTION)
		return kIOReturnBadArgument;
	release_object(object);
	return KERN_SUCCESS;
}

static int matching_contains(const char *buf, mach_msg_type_number_t len, const char *needle)
{
	size_t nlen = strlen(needle);
	if (len < nlen)
		return 0;
	for (size_t i = 0; i + nlen <= len; ++i) {
		if (memcmp(buf + i, needle, nlen) == 0)
			return 1;
	}
	return 0;
}

kern_return_t is_io_service_get_matching_service_bin(mach_port_t master,
                                                   io_struct_inband_t matching,
                                                   mach_msg_type_number_t matchingCnt,
                                                   mach_port_t *service)
{
	if (master != master_port)
		return kIOReturnBadArgument;
	*service = matching_contains(matching, matchingCnt, "IOPMrootDomain")
	           ? power_root : MACH_PORT_NULL;
	return KERN_SUCCESS;
}

kern_return_t is_io_service_get_matching_services_bin(mach_port_t master,
                                                    io_struct_inband_t matching,
                                                    mach_msg_type_number_t matchingCnt,
                                                    mach_port_t *existing)
{
	(void)matching;
	(void)matchingCnt;
	if (master != master_port)
		return kIOReturnBadArgument;
	*existing = MACH_PORT_NULL;
	return kIOReturnUnsupported;
}

kern_return_t is_io_service_add_notification_bin_64(mach_port_t master,
                                                    io_name_t notification_type,
                                                    io_struct_inband_t matching,
                                                    mach_msg_type_number_t matchingCnt,
                                                    mach_port_t wake_port,
                                                    io_async_ref64_t reference,
                                                    mach_msg_type_number_t referenceCnt,
                                                    mach_port_t *notification)
{
	(void)notification_type;
	(void)matching;
	(void)matchingCnt;
	(void)reference;
	(void)referenceCnt;
	if (MACH_PORT_VALID(wake_port))
		mach_port_deallocate(mach_task_self(), wake_port);
	*notification = MACH_PORT_NULL;
	if (master != master_port)
		return kIOReturnBadArgument;
	return kIOReturnUnsupported;
}

static boolean_t dispatch_request(mach_msg_header_t *request, mach_msg_header_t *reply)
{
	struct object *object = find_object(request->msgh_local_port);
	if (request->msgh_id == MACH_NOTIFY_NO_SENDERS &&
	    request->msgh_size == sizeof(mach_no_senders_notification_t) &&
	    !MACH_PORT_VALID(request->msgh_remote_port)) {
		if (object)
			release_object(object);
		*(mig_reply_error_t *)reply = (mig_reply_error_t){ .RetCode = MIG_NO_REPLY };
		return TRUE;
	}
	boolean_t handled = iokit_server(request, reply);
	if (!handled)
		fprintf(stderr, "ios27-iokit: unsupported request %d\n", request->msgh_id);
	return handled;
}

int main(void)
{
	kern_return_t result = bootstrap_check_in(bootstrap_port, "com.apple.iokitsimd", &master_port);
	if (result != KERN_SUCCESS) {
		fprintf(stderr, "ios27-iokit: check-in failed %#x\n", result);
		return 1;
	}
	result = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_PORT_SET, &port_set);
	if (result == KERN_SUCCESS)
		result = mach_port_move_member(mach_task_self(), master_port, port_set);
	if (result == KERN_SUCCESS)
		result = make_receive_port(&power_root);
	if (result == KERN_SUCCESS) {
		fputs("ios27-iokit: serving simulator IOKit\n", stderr);
		/* The generated subsystem's maxsize covers replies, not requests. */
		result = mach_msg_server(dispatch_request, 8192, port_set, 0);
	}
	fprintf(stderr, "ios27-iokit: server stopped %#x\n", result);
	return 1;
}

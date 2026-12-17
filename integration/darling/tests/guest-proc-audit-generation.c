#define PRIVATE 1
#include <mach/mach.h>
#include <mach/task_info.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/proc_info.h>
#include <unistd.h>

extern int proc_pidinfo(int pid, int flavor, uint64_t arg, void *buffer, int size);

int main(void)
{
    audit_token_t token = {0};
    mach_msg_type_number_t count = TASK_AUDIT_TOKEN_COUNT;
    kern_return_t status = task_info(mach_task_self(), TASK_AUDIT_TOKEN,
                                    (task_info_t)&token, &count);
    int pid = getpid();
    struct proc_uniqidentifierinfo identity = {0};
    int bytes = proc_pidinfo(pid, PROC_PIDUNIQIDENTIFIERINFO, 0, &identity, sizeof(identity));

    if (status != KERN_SUCCESS || count != TASK_AUDIT_TOKEN_COUNT ||
        token.val[5] != (unsigned)pid || token.val[7] == 0 ||
        bytes != sizeof(identity) || (uint32_t)identity.p_idversion != token.val[7]) {
        fprintf(stderr, "audit status=%d words=%u PID=%d audit PID=%u generation=%u proc bytes=%d generation=%d\n",
                status, count, pid, token.val[5], token.val[7], bytes, identity.p_idversion);
        return 1;
    }
    printf("DARWIN_PROC_AUDIT_GENERATION_OK pid=%d generation=%u\n", pid, token.val[7]);
    return 0;
}

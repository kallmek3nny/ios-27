/* Check that cooperative and ordinary requests at the same QoS reach dispatch with distinct flags. */
#define __PTHREAD_EXPOSE_INTERNALS__ 1
#include <errno.h>
#include <pthread.h>
#include <pthread/workqueue_private.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static unsigned cooperative, ordinary, errors;

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static void worker(pthread_priority_t priority) {
    int relative;
    unsigned long flags;
    qos_class_t qos = _pthread_qos_class_decode(priority, &relative, &flags);
    int invalid = qos != QOS_CLASS_USER_INITIATED || qos_class_self() != qos || relative != 0 ||
                  (flags & _PTHREAD_PRIORITY_OVERCOMMIT_FLAG) || pthread_main_np();

    pthread_mutex_lock(&lock);
    if (invalid) ++errors;
    if (flags & _PTHREAD_PRIORITY_COOPERATIVE_FLAG) ++cooperative;
    else ++ordinary;
    pthread_cond_signal(&changed);
    pthread_mutex_unlock(&lock);
}

int main(void) {
    const unsigned waves = 16;
    pthread_priority_t priority = _pthread_qos_class_encode(QOS_CLASS_USER_INITIATED, 0, 0);
    pthread_priority_t requested = priority | _PTHREAD_PRIORITY_COOPERATIVE_FLAG;
    CHECK(requested == 0x080010ff);
    CHECK(_pthread_workqueue_add_cooperativethreads(1, requested) == EPERM);
    CHECK(_pthread_workqueue_init(worker, 0, 0) == 0);
    CHECK(_pthread_workqueue_add_cooperativethreads(0, requested) == EINVAL);
    CHECK(_pthread_workqueue_add_cooperativethreads(1, 0) == EINVAL);
    CHECK(_pthread_workqueue_add_cooperativethreads(2, requested) == ENOTSUP);
    CHECK(_pthread_workqueue_add_cooperativethreads(1, requested | _PTHREAD_PRIORITY_OVERCOMMIT_FLAG) == EINVAL);

    for (unsigned wave = 0; wave < waves; ++wave) {
        CHECK(_pthread_workqueue_add_cooperativethreads(1, requested) == 0);
        CHECK(_pthread_workqueue_addthreads(1, priority) == 0);

        struct timespec deadline = {.tv_sec = time(NULL) + 10};
        CHECK(pthread_mutex_lock(&lock) == 0);
        while (cooperative + ordinary < 2 * (wave + 1)) {
            CHECK(pthread_cond_timedwait(&changed, &lock, &deadline) == 0);
        }
        CHECK(cooperative == wave + 1 && ordinary == wave + 1 && errors == 0);
        CHECK(pthread_mutex_unlock(&lock) == 0);
    }

    printf("DARWIN_COOPERATIVE_WORKQUEUE_OK cooperative=%u ordinary=%u\n", cooperative, ordinary);
    return 0;
}

/**
 * @file thread_manager.c
 * @brief Thread creation with explicit scheduling, and join (see thread_manager.h).
 */

#include "thread_manager.h"
#include "logger.h"

#include <string.h>
#include <errno.h>
#include <sched.h>

int thread_manager_create(managed_thread_t *thread,
                          const thread_config_t *config)
{
    pthread_attr_t attr;
    struct sched_param sched;
    int rc;

    if (!thread || !config || !config->entry_func) {
        LOG_ERR("thread_manager_create: invalid arguments");
        return -1;
    }

    thread->name    = config->name ? config->name : "unnamed";
    thread->created = 0;

    LOG_INF("Creating thread '%s' (policy=%d, priority=%d, stack=%zu)",
            thread->name, config->sched_policy, config->priority,
            config->stack_size);

    rc = pthread_attr_init(&attr);
    if (rc != 0) {
        LOG_ERR("pthread_attr_init failed for '%s': %s",
                thread->name, strerror(rc));
        return -1;
    }

    /* Without this, the thread inherits the caller's policy and priority, and
       the ones set below are ignored. */
    rc = pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    if (rc != 0) {
        LOG_ERR("pthread_attr_setinheritsched failed for '%s': %s",
                thread->name, strerror(rc));
        pthread_attr_destroy(&attr);
        return -1;
    }

    rc = pthread_attr_setschedpolicy(&attr, config->sched_policy);
    if (rc != 0) {
        LOG_ERR("pthread_attr_setschedpolicy(%d) failed for '%s': %s",
                config->sched_policy, thread->name, strerror(rc));
        pthread_attr_destroy(&attr);
        return -1;
    }

    memset(&sched, 0, sizeof(sched));
    sched.sched_priority = config->priority;
    rc = pthread_attr_setschedparam(&attr, &sched);
    if (rc != 0) {
        LOG_ERR("pthread_attr_setschedparam(prio=%d) failed for '%s': %s",
                config->priority, thread->name, strerror(rc));
        pthread_attr_destroy(&attr);
        return -1;
    }

    if (config->stack_size > 0) {
        rc = pthread_attr_setstacksize(&attr, config->stack_size);
        if (rc != 0) {
            LOG_ERR("pthread_attr_setstacksize(%zu) failed for '%s': %s",
                    config->stack_size, thread->name, strerror(rc));
            pthread_attr_destroy(&attr);
            return -1;
        }
    }

    rc = pthread_create(&thread->tid, &attr, config->entry_func, config->entry_arg);
    if (rc != 0) {
        LOG_ERR("pthread_create failed for '%s': %s",
                thread->name, strerror(rc));
        /* EPERM: the priority needs PROCMGR_AID_PRIORITY, which main() requests. */
        pthread_attr_destroy(&attr);
        return -1;
    }

    pthread_attr_destroy(&attr);

    thread->created = 1;
    LOG_INF("Thread '%s' created successfully (tid=%lu)",
            thread->name, (unsigned long)thread->tid);

    return 0;
}

int thread_manager_join(managed_thread_t *thread)
{
    int rc;

    if (!thread || !thread->created) {
        return -1;
    }

    LOG_INF("Joining thread '%s'...", thread->name);

    rc = pthread_join(thread->tid, NULL);
    if (rc != 0) {
        LOG_ERR("pthread_join failed for '%s': %s",
                thread->name, strerror(rc));
        return -1;
    }

    thread->created = 0;
    LOG_INF("Thread '%s' joined", thread->name);
    return 0;
}

int thread_manager_cancel_and_join(managed_thread_t *thread)
{
    int rc;

    if (!thread || !thread->created) {
        return -1;
    }

    LOG_INF("Cancelling thread '%s'...", thread->name);

    rc = pthread_cancel(thread->tid);
    if (rc != 0) {
        LOG_ERR("pthread_cancel failed for '%s': %s",
                thread->name, strerror(rc));
        return -1;
    }

    rc = pthread_join(thread->tid, NULL);
    if (rc != 0) {
        LOG_ERR("pthread_join after cancel failed for '%s': %s",
                thread->name, strerror(rc));
        return -1;
    }

    thread->created = 0;
    LOG_INF("Thread '%s' cancelled and joined", thread->name);
    return 0;
}

/**
 * @file thread_manager.h
 * @brief Creates and stops threads with explicit real-time scheduling.
 *
 * QNX Scheduling Overview:
 *
 *   QNX Neutrino is a priority-preemptive RTOS. The highest-priority
 *   ready thread always runs. Scheduling policies only matter when
 *   multiple threads share the same priority:
 *
 *     SCHED_FIFO:     Runs until it blocks or is preempted. No timeslice.
 *                     Best for: short, deterministic I/O-bound tasks.
 *
 *     SCHED_RR:       Round-robin with a timeslice. Threads at the same
 *                     priority take turns.
 *                     Best for: compute-bound tasks sharing a priority level.
 *
 *     SCHED_SPORADIC: Provides a replenishment budget model for mixed
 *                     criticality workloads. (Advanced -- not used here.)
 *
 *   Priority range: 1 (lowest) to 255 (highest, kernel-only).
 *   Unprivileged max is typically 63. Use procmgr_ability() to raise.
 *
 * Best practices for thread creation:
 *   - Always set scheduling attributes explicitly (don't rely on defaults).
 *   - Use PTHREAD_EXPLICIT_SCHED so the new thread's attributes are taken
 *     from the attr, not inherited from the creating thread.
 *   - Set stack size explicitly to avoid surprises.
 *   - Check every pthread_* return value.
 */

#ifndef WIFI_SPECTRUM_THREAD_MANAGER_H
#define WIFI_SPECTRUM_THREAD_MANAGER_H

#include <pthread.h>

typedef struct {
    const char *name;              /**< For the log. Must outlive the thread */
    void *(*entry_func)(void *);
    void *entry_arg;
    int   sched_policy;            /**< SCHED_FIFO or SCHED_RR */
    int   priority;                /**< 1-255 on QNX */
    size_t stack_size;             /**< Bytes, 0 for the default */
} thread_config_t;

typedef struct {
    pthread_t  tid;
    const char *name;
    int        created;   /**< 1 from a successful create until the join */
} managed_thread_t;

/** @return 0 on success, -1 on failure (logged). */
int thread_manager_create(managed_thread_t *thread,
                          const thread_config_t *config);

/** Wait for the thread to exit. @return 0 on success, -1 on failure. */
int thread_manager_join(managed_thread_t *thread);

/**
 * @brief Cancel a managed thread and then join it.
 *
 * The join waits until the thread reaches a cancellation point, such as
 * clock_nanosleep() or pthread_cond_wait().
 *
 * The join hangs if a thread's loop never reaches one.
 *
 * @return 0 on success, -1 on failure.
 */
int thread_manager_cancel_and_join(managed_thread_t *thread);

#endif /* WIFI_SPECTRUM_THREAD_MANAGER_H */

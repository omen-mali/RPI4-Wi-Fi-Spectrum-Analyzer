/**
 * @file channel_analyzer.h
 * @brief Scores every allowed channel from each scan and picks the best per band.
 */

#ifndef WIFI_SPECTRUM_CHANNEL_ANALYZER_H
#define WIFI_SPECTRUM_CHANNEL_ANALYZER_H

#include "config.h"
#include "regdomain.h"
#include <pthread.h>

typedef struct channel_analyzer channel_analyzer_t;

/**
 * @param regdomain      Only channels it permits are analyzed and recommended.
 * @param shared_buffer  Read only, under @p buffer_mutex.
 * @param buffer_cond    Signalled by the scanner after each cycle.
 *
 * @return The analyzer, or NULL on failure (logged).
 */
channel_analyzer_t *channel_analyzer_init(const regdomain_t *regdomain,
                                          scan_buffer_t *shared_buffer,
                                          pthread_mutex_t *buffer_mutex,
                                          pthread_cond_t *buffer_cond);

/**
 * @brief Analyze one scan: per-channel metrics, scores and best channels.
 *
 * Pure computation: it doesn't lock, block or log, so it's safe from any
 * thread.
 *
 * @param regdomain  NULL means the world domain.
 */
void channel_analyzer_analyze(const regdomain_t *regdomain,
                              const scan_buffer_t *scan,
                              analysis_result_t *out);

/**
 * @brief Analyzer thread entry point. @p arg is the channel_analyzer_t.
 *
 * Analyzes each new scan, then logs the result and sends its -j events.
 */
void *channel_analyzer_run(void *arg);

/**
 * @brief Copy the latest result. Safe from any thread.
 *
 * @return 0 on success, -1 if nothing has been analyzed yet.
 */
int channel_analyzer_get_results(channel_analyzer_t *analyzer,
                                 analysis_result_t *out);

/** Free @p analyzer. Join its thread first. */
void channel_analyzer_shutdown(channel_analyzer_t *analyzer);

#endif /* WIFI_SPECTRUM_CHANNEL_ANALYZER_H */

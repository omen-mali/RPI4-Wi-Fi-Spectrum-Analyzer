/**
 * @file channel_analyzer.c
 * @brief Channel scoring and selection. Higher scores are better.
 *
 * Each 20 MHz channel is scored alone. A wider block is rated by the lowest
 * score among its channels (wide_tenths).
 */

#include "channel_analyzer.h"
#include "channel_pick.h"
#include "channel_table.h"
#include "events.h"
#include "logger.h"
#include "scan_parse.h"
#include "score_model.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

#define TENTHS 10.0

struct channel_analyzer {
    const regdomain_t *regdomain;

    scan_buffer_t   *shared_buffer;   /**< Guarded by buffer_mutex */
    pthread_mutex_t *buffer_mutex;
    pthread_cond_t  *buffer_cond;

    analysis_result_t latest_result;  /**< Guarded by result_mutex, as is has_result */
    pthread_mutex_t   result_mutex;
    int               has_result;

    volatile int      running;
};

/** With no APs on the channel, avg_signal_dbm is 0 and max_signal_dbm -128. */
static void fill_channel_metric(channel_metric_t *metric,
                                const channel_info_t *info,
                                const scan_buffer_t *scan_data)
{
    int32_t signal_sum = 0;

    metric->channel_number = info->channel_number;
    metric->freq_mhz       = info->center_freq_mhz;
    metric->band           = info->band;
    metric->ap_count       = 0;
    metric->avg_signal_dbm = 0;
    metric->max_signal_dbm = -128;
    metric->score_tenths   = 0;

    for (size_t ap = 0; ap < scan_data->count; ap++) {
        if (scan_data->entries[ap].freq_mhz == info->center_freq_mhz &&
            !scan_is_same_router(&scan_data->entries[ap], &scan_data->link)) {
            metric->ap_count++;
            signal_sum += scan_data->entries[ap].signal_dbm;

            if (scan_data->entries[ap].signal_dbm > metric->max_signal_dbm) {
                metric->max_signal_dbm = scan_data->entries[ap].signal_dbm;
            }
        }
    }

    if (metric->ap_count > 0) {
        metric->avg_signal_dbm = (int8_t)(signal_sum / (int32_t)metric->ap_count);
    }
}

/**
 * @brief Aggregate scan results into per-channel metrics.
 *
 * Only channels the regulatory domain permits are included, so only they can
 * be recommended. Radios on other channels still load the channels they reach.
 */
static void compute_channel_metrics(const regdomain_t *regdomain,
                                    const scan_buffer_t *scan_data,
                                    channel_metric_t *metrics,
                                    size_t *channel_count)
{
    size_t idx = 0;

    for (size_t ch = 0; ch < channel_table_24_count; ch++) {
        if (regdomain_channel_allowed(regdomain, BAND_2_4_GHZ,
                                      channel_table_24[ch].channel_number)) {
            fill_channel_metric(&metrics[idx++], &channel_table_24[ch], scan_data);
        }
    }

    for (size_t ch = 0; ch < channel_table_5_count; ch++) {
        if (regdomain_channel_allowed(regdomain, BAND_5_GHZ,
                                      channel_table_5[ch].channel_number)) {
            fill_channel_metric(&metrics[idx++], &channel_table_5[ch], scan_data);
        }
    }

    *channel_count = idx;
}

static void score_channel(channel_metric_t *m, const score_radio_t *radios, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        uint8_t weight;

        switch (score_radio_on_channel(&radios[i], m->freq_mhz, &weight)) {
        case SCORE_SAME:
            m->same_radios++;
            m->same_n += weight;
            break;
        case SCORE_COVER:
            m->cover_radios++;
            m->cover_n += weight;
            break;
        case SCORE_OVERLAP:
            m->overlap_radios++;
            m->overlap_n += weight;
            break;
        case SCORE_NONE:
        default:
            break;
        }
    }
    m->score_tenths = score_tenths_from_loads(m->same_n, m->cover_n, m->overlap_n);
}

/* =========================================================================
 * Public API Implementation
 * ========================================================================= */

void channel_analyzer_analyze(const regdomain_t *regdomain,
                              const scan_buffer_t *scan,
                              analysis_result_t *out)
{
    score_radio_t      radios[MAX_SCAN_RESULTS];
    const size_t       radio_count = score_group_radios(scan, radios, MAX_SCAN_RESULTS);
    const pick_width_t width = pick_router_width(scan);

    memset(out, 0, sizeof(*out));
    compute_channel_metrics(regdomain, scan, out->channels, &out->channel_count);
    for (size_t i = 0; i < out->channel_count; i++) {
        score_channel(&out->channels[i], radios, radio_count);
    }
    channel_pick(out, &width, radios, radio_count);
}

channel_analyzer_t *channel_analyzer_init(const regdomain_t *regdomain,
                                          scan_buffer_t *shared_buffer,
                                          pthread_mutex_t *buffer_mutex,
                                          pthread_cond_t *buffer_cond)
{
    channel_analyzer_t *analyzer;
    pthread_mutexattr_t attr;
    int rc;

    LOG_INF("Initializing channel analyzer (country=%s)",
            regdomain_code(regdomain));

    analyzer = (channel_analyzer_t *)calloc(1, sizeof(channel_analyzer_t));
    if (!analyzer) {
        LOG_ERR("Failed to allocate analyzer context");
        return NULL;
    }

    analyzer->regdomain     = regdomain;
    analyzer->shared_buffer = shared_buffer;
    analyzer->buffer_mutex  = buffer_mutex;
    analyzer->buffer_cond   = buffer_cond;
    analyzer->running       = 1;
    analyzer->has_result    = 0;

    rc = pthread_mutexattr_init(&attr);
    if (rc != 0) {
        LOG_ERR("mutexattr_init failed for result_mutex");
        free(analyzer);
        return NULL;
    }
    pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
    rc = pthread_mutex_init(&analyzer->result_mutex, &attr);
    pthread_mutexattr_destroy(&attr);

    if (rc != 0) {
        LOG_ERR("mutex_init failed for result_mutex");
        free(analyzer);
        return NULL;
    }

    LOG_INF("Channel analyzer initialized");
    return analyzer;
}

static void log_analysis(const analysis_result_t *r)
{
    char radar[48] = "";

    if (r->radar_channel_5ghz != 0 && r->radar_channel_5ghz != r->best_channel_5ghz) {
        snprintf(radar, sizeof(radar), ", radar ch%u (score=%.1f)", r->radar_channel_5ghz,
                 (double)r->radar_tenths_5ghz / TENTHS);
    }
    LOG_INF("Analysis complete: Best 2.4GHz=ch%u (score=%.1f), "
            "Best 5GHz=ch%u at %u MHz%s (score=%.1f)%s",
            r->best_channel_2_4ghz, (double)r->best_tenths_2_4ghz / TENTHS,
            r->best_channel_5ghz, r->width_5ghz, r->width_5ghz_assumed ? " assumed" : "",
            (double)r->best_tenths_5ghz / TENTHS, radar);
}

static void log_channels(const analysis_result_t *r)
{
    for (size_t i = 0; i < r->channel_count; i++) {
        const channel_metric_t *m = &r->channels[i];
        char                    wide[16] = "-";

        if (m->wide_tenths != WIDE_NONE) {
            snprintf(wide, sizeof(wide), "%.1f", (double)m->wide_tenths / TENTHS);
        }
        LOG_DBG("  Ch %3u (%u MHz) [%s]: APs=%u, avg=%ddBm, same=%.4f cover=%.4f "
                "overlap=%.4f, score=%.1f, wide=%s",
                m->channel_number, m->freq_mhz,
                m->band == BAND_2_4_GHZ ? "2.4G" : "5G",
                m->ap_count, m->avg_signal_dbm,
                (double)m->same_n / SCORE_SPAN, (double)m->cover_n / SCORE_SPAN,
                (double)m->overlap_n / SCORE_SPAN, (double)m->score_tenths / TENTHS, wide);
    }
}

static void unlock_mutex(void *mutex)
{
    pthread_mutex_unlock((pthread_mutex_t *)mutex);
}

void *channel_analyzer_run(void *arg)
{
    channel_analyzer_t *analyzer = (channel_analyzer_t *)arg;
    uint64_t last_seen_ts = 0;
    uint64_t reported_overruns = 0;

    LOG_INF("Analyzer thread started");

    while (analyzer->running) {

        /* The scanner stamps every publish, never with 0, so an unchanged
           timestamp means nothing new. A scan that finds no APs is still new. */
        scan_buffer_t local_copy;

        pthread_mutex_lock(analyzer->buffer_mutex);
        /* Cancelled in pthread_cond_wait, the thread holds the mutex again,
           and main destroys it after the join. */
        pthread_cleanup_push(unlock_mutex, analyzer->buffer_mutex);

        while (analyzer->shared_buffer->timestamp_ns == last_seen_ts &&
               analyzer->running) {
            pthread_cond_wait(analyzer->buffer_cond, analyzer->buffer_mutex);
        }

        memcpy(&local_copy, analyzer->shared_buffer, sizeof(scan_buffer_t));
        last_seen_ts = local_copy.timestamp_ns;
        pthread_cleanup_pop(1);

        /* Since the last overrun event, so skips before a publish this loop
           never saw are reported too. */
        uint32_t skipped = (uint32_t)(local_copy.overruns - reported_overruns);
        reported_overruns = local_copy.overruns;

        if (local_copy.failure) {
            events_scan_failed(&local_copy, skipped);    /* no results: keep the last analysis */
            continue;
        }

        analysis_result_t result;
        channel_analyzer_analyze(analyzer->regdomain, &local_copy, &result);

        pthread_mutex_lock(&analyzer->result_mutex);
        memcpy(&analyzer->latest_result, &result, sizeof(result));
        analyzer->has_result = 1;
        pthread_mutex_unlock(&analyzer->result_mutex);

        log_analysis(&result);
        events_cycle(&local_copy, skipped, &result);
        log_channels(&result);
    }

    LOG_INF("Analyzer thread exiting");
    return NULL;
}

int channel_analyzer_get_results(channel_analyzer_t *analyzer,
                                 analysis_result_t *out)
{
    if (!analyzer || !out) {
        return -1;
    }

    pthread_mutex_lock(&analyzer->result_mutex);
    if (!analyzer->has_result) {
        pthread_mutex_unlock(&analyzer->result_mutex);
        return -1;
    }
    memcpy(out, &analyzer->latest_result, sizeof(analysis_result_t));
    pthread_mutex_unlock(&analyzer->result_mutex);

    return 0;
}

void channel_analyzer_shutdown(channel_analyzer_t *analyzer)
{
    if (!analyzer) {
        return;
    }

    LOG_INF("Shutting down channel analyzer");
    analyzer->running = 0;
    pthread_mutex_destroy(&analyzer->result_mutex);
    free(analyzer);
    LOG_INF("Channel analyzer shut down");
}

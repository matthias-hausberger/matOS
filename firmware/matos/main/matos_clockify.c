#include "matos_task.h"
#include "matos_clockify.h"
#include "esp_heap_caps.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "matos_config.h"
#include "matos_http.h"
#include "matos_mic_ptt.h"
#include "matos_wifi_ota.h"

static const char *TAG = "clockify";

static matos_clockify_state_t s_clk = {
    .configured = false,
    .busy = false,
    .running = false,
    .synced = false,
    .start_epoch = 0,
    .elapsed_seconds = 0,
    .project_name = "No Project",
    .description = "",
    .status_msg = "Press M5* to sync",
};

static int64_t s_sync_monotonic_s = 0;
static uint32_t s_base_elapsed_s = 0;
static int64_t s_clock_offset_s = 0;

// "Pause" display: after a stop (or when the last entry is fresh) the timer keeps showing that entry's total
// until the merge window has passed, then resets to 0.
static uint32_t s_carry_s = 0;
static int64_t s_carry_end_epoch = 0;

static int64_t current_utc_epoch(void) {
    time_t sys_now = time(NULL);
    if (sys_now > 1700000000LL) {
        return (int64_t)sys_now;
    }
    if (s_clock_offset_s > 0) {
        return (esp_timer_get_time() / 1000000LL) + s_clock_offset_s;
    }
    return (int64_t)sys_now;
}

// Parse ISO-8601 UTC timestamp "YYYY-MM-DDTHH:MM:SSZ" into Unix epoch seconds
static int64_t parse_iso8601_utc(const char *iso) {
    if (!iso || strlen(iso) < 19) return 0;
    int Y, M, D, h, m, s;
    if (sscanf(iso, "%4d-%2d-%2dT%2d:%2d:%2d", &Y, &M, &D, &h, &m, &s) != 6) {
        return 0;
    }
    // Civil days since 1970-01-01 (Howard Hinnant's algorithm, timezone-independent)
    int y = Y - (M <= 2);
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (M + (M > 2 ? -3 : 9)) + 2) / 5 + D - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + (int64_t)doe - 719468;
    return days * 86400LL + h * 3600LL + m * 60LL + s;
}

static void format_iso8601(int64_t epoch, char *out, size_t out_sz) {
    time_t t = (time_t)epoch;
    struct tm tm_utc;
    gmtime_r(&t, &tm_utc);
    strftime(out, out_sz, "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
}

#define CLOCKIFY_API_BASE "https://api.clockify.me/api/v1"

// Clockify answers 429 when we send too many requests: pause ALL requests for a minute instead of hammering it
static int64_t s_rate_limited_until_us = 0;
static int s_backoff_s = 0; // grows 60 -> 120 -> ... -> 900 s with repeated 429; reset by any success

static int clockify_request(const char *url, const char *method,
                            const char *api_key, const char *body,
                            char *resp_buf, int resp_cap) {
    int64_t bridge_epoch = 0;
    int retry_after_s = 0;
    matos_http_req_t req = {
        .method = method,
        .url = url,
        .header_key = "X-Api-Key",
        .header_val = api_key,
        .body = body,
        .resp_buf = resp_buf,
        .resp_cap = resp_cap,
        .out_epoch = &bridge_epoch,
        .out_retry_after_s = &retry_after_s,
    };
    int status = matos_http_perform(&req);
    if (status == 429) {
        // Clockify sends NO Retry-After (verified); its body says "limit of 30 requests per hour" on the Free plan.
        // So: hourly limit -> probe again after 5, 10, 20 min (rejected requests are not the problem, but there is
        // no point in asking every minute); anything else -> 1, 2, 4 ... 15 min. Retry-After wins if ever present.
        bool hourly = resp_buf && strstr(resp_buf, "per hour") != NULL;
        int base = hourly ? 300 : 60;
        int cap = hourly ? 1200 : 900;
        s_backoff_s = s_backoff_s ? (s_backoff_s * 2 > cap ? cap : s_backoff_s * 2) : base;
        int wait_s = retry_after_s > s_backoff_s ? retry_after_s : s_backoff_s;
        s_rate_limited_until_us = esp_timer_get_time() + (int64_t)wait_s * 1000000LL;
        ESP_LOGW(TAG, "Clockify rate limit (429): Retry-After=%ds -> pausing requests for %d s", retry_after_s, wait_s);
    } else if (status >= 200 && status < 300) {
        s_backoff_s = 0;
    }
    if (bridge_epoch > 1700000000LL) {
        s_clock_offset_s = bridge_epoch - (esp_timer_get_time() / 1000000LL);
    }
    return status;
}

// Clockify Free plan: 30 requests / hour for the WHOLE workspace. So: remember the last finished entry (from the
// last sync or from our own stop response), reuse it for "continue", and only sync when the cache is stale.
static struct {
    bool valid;
    char id[40];
    int64_t start;
    int64_t end;
    char project[40];
} s_last = {0};
static int64_t s_synced_epoch = 0; // wall-clock time of the last confirmed state (survives power cycles via NVS)
static bool s_restore_pending = false;
#define CLOCKIFY_CACHE_MAX_AGE_S (15 * 60)

static bool cache_stale(void) {
    int64_t now = current_utc_epoch();
    if (!s_clk.synced || now < 1700000000LL) return true; // unknown state or clock not set yet
    return now - s_synced_epoch > CLOCKIFY_CACHE_MAX_AGE_S;
}

// Persist the confirmed state so a power cycle does not force a fresh sync (see matos_clockify_init)
typedef struct {
    uint32_t magic;
    bool running;
    bool last_valid;
    int64_t start_epoch;
    int64_t synced_epoch;
    int64_t last_start;
    int64_t last_end;
    char last_id[40];
    char last_project[40];
} clk_persist_t;
#define CLK_PERSIST_MAGIC 0xC10C0001u

static void persist_state(void) {
    clk_persist_t p = {0};
    p.magic = CLK_PERSIST_MAGIC;
    p.running = s_clk.running;
    p.start_epoch = s_clk.start_epoch;
    p.synced_epoch = s_synced_epoch;
    p.last_valid = s_last.valid;
    p.last_start = s_last.start;
    p.last_end = s_last.end;
    memcpy(p.last_id, s_last.id, sizeof(p.last_id));
    memcpy(p.last_project, s_last.project, sizeof(p.last_project));
    matos_config_nv_set_blob("clk_state", &p, sizeof(p));
}

// Remember a finished entry (id, start, end, project); invalid if it has no end (= still running).
static void cache_finished_entry(const cJSON *entry) {
    s_last.valid = false;
    if (!entry) return;
    cJSON *ti = cJSON_GetObjectItem(entry, "timeInterval");
    cJSON *st = ti ? cJSON_GetObjectItem(ti, "start") : NULL;
    cJSON *en = ti ? cJSON_GetObjectItem(ti, "end") : NULL;
    cJSON *id = cJSON_GetObjectItem(entry, "id");
    cJSON *prj = cJSON_GetObjectItem(entry, "projectId");
    if (!(st && cJSON_IsString(st) && en && cJSON_IsString(en) && id && cJSON_IsString(id))) return;
    s_last.start = parse_iso8601_utc(st->valuestring);
    s_last.end = parse_iso8601_utc(en->valuestring);
    strncpy(s_last.id, id->valuestring, sizeof(s_last.id) - 1);
    s_last.id[sizeof(s_last.id) - 1] = '\0';
    strncpy(s_last.project, (prj && cJSON_IsString(prj)) ? prj->valuestring : "", sizeof(s_last.project) - 1);
    s_last.project[sizeof(s_last.project) - 1] = '\0';
    s_last.valid = s_last.start > 0 && s_last.end >= s_last.start;
}

// If the cached last entry ended less than clockify_merge_min minutes ago (same project), the timer shows its
// total as "paused" (and Start continues it). Otherwise clear.
static void update_carry_from_cache(const matos_config_t *cfg) {
    s_carry_s = 0;
    s_carry_end_epoch = 0;
    if (!s_last.valid || cfg->clockify_merge_min == 0) return;
    int64_t gap = current_utc_epoch() - s_last.end;
    if (gap >= 0 && gap < (int64_t)cfg->clockify_merge_min * 60 && strcmp(s_last.project, cfg->clockify_project_id) == 0) {
        s_carry_s = (uint32_t)(s_last.end - s_last.start);
        s_carry_end_epoch = s_last.end;
        ESP_LOGI(TAG, "Last entry is fresh (%llds ago, %us total) -> shown as paused", (long long)gap, (unsigned)s_carry_s);
    }
}

// ONE request answers everything: the two newest entries = running timer (if any) + last finished entry.
static void sync_status_now(const matos_config_t *cfg) {
    char url[256];
    snprintf(url, sizeof(url), "%s/workspaces/%s/user/%s/time-entries?page-size=2",
             CLOCKIFY_API_BASE, cfg->clockify_workspace_id, cfg->clockify_user_id);

    char *resp = calloc(1, 4096);
    if (!resp) return;

    int code = clockify_request(url, "GET", cfg->clockify_api_key, NULL, resp, 4096);
    ESP_LOGI(TAG, "GET latest entries -> HTTP %d", code);

    if (code >= 200 && code < 300) {
        cJSON *arr = cJSON_Parse(resp);
        if (arr && cJSON_IsArray(arr)) {
            cJSON *e0 = cJSON_GetArrayItem(arr, 0);
            cJSON *ti0 = e0 ? cJSON_GetObjectItem(e0, "timeInterval") : NULL;
            cJSON *en0 = ti0 ? cJSON_GetObjectItem(ti0, "end") : NULL;
            bool running = e0 && !(en0 && cJSON_IsString(en0));

            if (running) {
                cJSON *st = cJSON_GetObjectItem(ti0, "start");
                cJSON *desc = cJSON_GetObjectItem(e0, "description");
                int64_t start_ep = (st && cJSON_IsString(st)) ? parse_iso8601_utc(st->valuestring) : 0;
                int64_t now = current_utc_epoch();
                uint32_t elapsed = (start_ep > 0 && now > start_ep) ? (uint32_t)(now - start_ep) : 0;

                s_carry_s = 0;
                s_carry_end_epoch = 0;
                s_clk.running = true;
                s_clk.start_epoch = start_ep;
                s_base_elapsed_s = elapsed;
                if (desc && cJSON_IsString(desc) && desc->valuestring[0]) {
                    strncpy(s_clk.description, desc->valuestring, sizeof(s_clk.description) - 1);
                }
                snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "Tracking active");
                cache_finished_entry(cJSON_GetArrayItem(arr, 1));
            } else {
                s_clk.running = false;
                s_base_elapsed_s = 0;
                snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "Idle — ready");
                cache_finished_entry(e0);
                update_carry_from_cache(cfg);
            }
            s_clk.synced = true;
            s_sync_monotonic_s = esp_timer_get_time() / 1000000LL;
            s_synced_epoch = current_utc_epoch();
            persist_state();
        } else {
            snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "Sync err (bad data)");
        }
        if (arr) cJSON_Delete(arr);
    } else if (code == 401 || code == 403) {
        snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "API Key invalid");
    } else if (code == 429) {
        snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "Rate limited");
    } else {
        snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "Sync err (%d)", code);
    }
    free(resp);
}

// Optimistic anchors (set when the user tilts / toggles). The request later uses THESE times, so the entry on the
// server starts/ends exactly when the display said it did, and the timer never jumps back when it is confirmed.
static bool s_opt_running = false;
static uint32_t s_opt_base_s = 0;       // elapsed seconds shown at the moment of the start request
static int64_t s_opt_mono_s = 0;        // monotonic second of that moment
static int64_t s_opt_start_epoch = 0;   // wall clock of that moment
static uint32_t s_opt_carry_s = 0;      // frozen elapsed seconds at the moment of the stop request
static int64_t s_opt_carry_end_epoch = 0;

static int64_t opt_start_ref(void) {
    return s_opt_start_epoch > 1700000000LL ? s_opt_start_epoch : current_utc_epoch();
}

// Continue the previous entry instead of logging a new mini-entry: if the cached last entry ended less than
// clockify_merge_min minutes ago (same project), start a new running timer whose start is shifted so that it
// already carries the old entry's duration (start = now - old duration), then delete the old entry.
// The pause in between is NOT counted. Uses the cache: no lookup request. Safety order: create the merged entry
// FIRST, only then delete the old one.
static bool try_continue_previous(const matos_config_t *cfg) {
    if (cfg->clockify_merge_min == 0 || !s_last.valid) return false;
    int64_t now = opt_start_ref(); // the moment the user started, not the moment the request goes out
    int64_t gap = now - s_last.end;
    if (gap < 0 || gap >= (int64_t)cfg->clockify_merge_min * 60 || strcmp(s_last.project, cfg->clockify_project_id) != 0) {
        return false;
    }

    char old_id[40];
    strncpy(old_id, s_last.id, sizeof(old_id) - 1);
    old_id[sizeof(old_id) - 1] = '\0';
    int64_t old_dur = s_last.end - s_last.start;
    int64_t new_start = now - old_dur;

    char start_iso[32];
    time_t t = (time_t)new_start;
    struct tm tm_utc;
    gmtime_r(&t, &tm_utc);
    strftime(start_iso, sizeof(start_iso), "%Y-%m-%dT%H:%M:%SZ", &tm_utc);

    char *resp = calloc(1, 2048);
    if (!resp) return false;
    char url[256];
    snprintf(url, sizeof(url), "%s/workspaces/%s/time-entries", CLOCKIFY_API_BASE, cfg->clockify_workspace_id);
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "start", start_iso);
    cJSON_AddStringToObject(obj, "description", cfg->clockify_description);
    if (strlen(cfg->clockify_project_id) > 0) cJSON_AddStringToObject(obj, "projectId", cfg->clockify_project_id);
    char *body = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    int pc = clockify_request(url, "POST", cfg->clockify_api_key, body, resp, 2048);
    free(body);
    ESP_LOGI(TAG, "POST continue (gap %llds, carried %llds, start %s) -> HTTP %d", (long long)gap, (long long)old_dur, start_iso, pc);

    bool done = false;
    if (pc >= 200 && pc < 300) {
        snprintf(url, sizeof(url), "%s/workspaces/%s/time-entries/%s", CLOCKIFY_API_BASE, cfg->clockify_workspace_id, old_id);
        memset(resp, 0, 2048);
        int dc = clockify_request(url, "DELETE", cfg->clockify_api_key, NULL, resp, 2048);
        ESP_LOGI(TAG, "DELETE previous entry -> HTTP %d", dc);
        s_last.valid = false;
        s_carry_s = 0;
        s_carry_end_epoch = 0;
        s_clk.running = true;
        s_clk.synced = true;
        s_clk.start_epoch = new_start;
        s_base_elapsed_s = (uint32_t)old_dur;
        s_sync_monotonic_s = s_opt_mono_s; // same anchor as the optimistic display -> no jump on confirmation
        s_synced_epoch = current_utc_epoch();
        persist_state();
        snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), (dc >= 200 && dc < 300) ? "Continued!" : "Continued (dup)");
        done = true;
    }
    free(resp);
    return done;
}

// --- Debounced optimistic start/stop (tilt) ---
// The display switches immediately (optimistic), the request is sent after a delay; flipping back cancels it.
static int s_pending = 0;            // 0 = none, 2 = start, 3 = stop (same numbers as worker actions)
static int s_inflight = 0;           // pending action whose request has been handed to the worker
static int64_t s_pending_due_us = 0;

static void clockify_run(int action);

static void worker_exit(void) {
    if (s_inflight) {
        if (s_pending == s_inflight) {
            s_pending = 0;
        } else if (s_pending && (s_pending == 2) == s_clk.running) {
            s_pending = 0; // a newer request is already satisfied by the new remote state
        }
        s_inflight = 0;
    }
    ESP_LOGI(TAG, "done: running=%d status='%s'", s_clk.running, s_clk.status_msg);
    s_clk.busy = false;
}

static void clockify_run(int action) { // 0 = refresh, 1 = toggle, 2 = start, 3 = stop
    s_clk.busy = true;
    ESP_LOGI(TAG, "action=%s running=%d synced=%d", action == 0 ? "sync" : (action == 1 ? "toggle" : (action == 2 ? "start" : "stop")),
             s_clk.running, s_clk.synced);

    matos_config_t cfg;
    matos_config_get(&cfg);
    strncpy(s_clk.project_name, cfg.clockify_project_name, sizeof(s_clk.project_name) - 1);
    strncpy(s_clk.description, cfg.clockify_description, sizeof(s_clk.description) - 1);

    bool has_cfg = strlen(cfg.clockify_api_key) > 5 &&
                   strlen(cfg.clockify_workspace_id) > 5 &&
                   strlen(cfg.clockify_user_id) > 5;
    s_clk.configured = has_cfg;

    matos_net_state_t net;
    matos_wifi_get_state(&net);
    if (has_cfg && !matos_ble_proxy_ready() && !net.connected) {
        matos_wifi_request();
        snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "Wi-Fi connecting...");
        for (int i = 0; i < 40 && !net.connected && !matos_ble_proxy_ready(); i++) {
            vTaskDelay(pdMS_TO_TICKS(200));
            matos_wifi_get_state(&net);
        }
    }

    if (esp_timer_get_time() < s_rate_limited_until_us) {
        int wait_s = (int)((s_rate_limited_until_us - esp_timer_get_time()) / 1000000LL);
        snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "30/h limit: %ds", wait_s);
        ESP_LOGW(TAG, "request skipped: rate limited for another %d s", wait_s);
    } else if (!has_cfg) {
        snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "Set in Companion");
    } else if (!net.connected) {
        snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "No Wi-Fi");
    } else if (action == 0) {
        snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "Syncing...");
        sync_status_now(&cfg);
    } else {
        if (!s_clk.synced) {
            sync_status_now(&cfg);
        }
        bool want_start = (action == 1) ? !s_clk.running : (action == 2);
        bool want_stop = (action == 1) ? s_clk.running : (action == 3);
        if ((want_start && s_clk.running) || (want_stop && !s_clk.running)) {
            worker_exit();
            return;
        }
        char *resp = calloc(1, 2048);
        if (want_stop) {
            snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "Stopping...");
            char url[256];
            snprintf(url, sizeof(url),
                     "%s/workspaces/%s/user/%s/time-entries",
                     CLOCKIFY_API_BASE, cfg.clockify_workspace_id, cfg.clockify_user_id);
            int64_t end_epoch = s_opt_carry_end_epoch > 1700000000LL ? s_opt_carry_end_epoch : current_utc_epoch();
            char end_iso[32];
            format_iso8601(end_epoch, end_iso, sizeof(end_iso));
            char body[96];
            snprintf(body, sizeof(body), "{\"end\":\"%s\"}", end_iso);
            int code = clockify_request(url, "PATCH", cfg.clockify_api_key, body, resp, 2048);
            ESP_LOGI(TAG, "PATCH stop -> HTTP %d", code);
            if (code >= 200 && code < 300) {
                s_carry_s = s_opt_carry_s;          // exactly what the display froze at
                s_carry_end_epoch = end_epoch;
                s_synced_epoch = current_utc_epoch();
                {   // The stop response IS the finished entry: remember it, no sync needed afterwards
                    cJSON *stopped = cJSON_Parse(resp);
                    cache_finished_entry(stopped);
                    if (stopped) cJSON_Delete(stopped);
                }
                s_clk.running = false;
                persist_state();
                s_clk.running = false;
                s_base_elapsed_s = 0;
                snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "Stopped!");
            } else {
                snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "Stop err (%d)", code);
            }
        } else if (want_start) {
            snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "Starting...");
            if (try_continue_previous(&cfg)) {
                free(resp);
                worker_exit();
                return;
            }
            char url[256];
            snprintf(url, sizeof(url),
                     "%s/workspaces/%s/time-entries",
                     CLOCKIFY_API_BASE, cfg.clockify_workspace_id);
            cJSON *obj = cJSON_CreateObject();
            char start_iso[32];
            format_iso8601(opt_start_ref(), start_iso, sizeof(start_iso));
            cJSON_AddStringToObject(obj, "start", start_iso);
            cJSON_AddStringToObject(obj, "description", cfg.clockify_description);
            if (strlen(cfg.clockify_project_id) > 0) {
                cJSON_AddStringToObject(obj, "projectId", cfg.clockify_project_id);
            }
            char *body = cJSON_PrintUnformatted(obj);
            int code = clockify_request(url, "POST", cfg.clockify_api_key, body, resp, 2048);
            free(body);
            cJSON_Delete(obj);
            ESP_LOGI(TAG, "POST start -> HTTP %d", code);
            if (code >= 200 && code < 300) {
                s_carry_s = 0;
                s_carry_end_epoch = 0;
                s_last.valid = false;
                s_synced_epoch = current_utc_epoch();
                s_clk.running = true;
                s_clk.synced = true;
                s_clk.start_epoch = opt_start_ref();
                s_base_elapsed_s = 0;
                s_sync_monotonic_s = s_opt_mono_s; // same anchor as the optimistic display -> no jump on confirmation
                persist_state();
                snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "Started!");
            } else {
                snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), "Start err (%d)", code);
            }
        }
        free(resp);
    }

    worker_exit();
}

void matos_clockify_get_state(matos_clockify_state_t *out) {
    matos_config_t cfg;
    matos_config_get(&cfg);
    s_clk.configured = strlen(cfg.clockify_api_key) > 5 &&
                       strlen(cfg.clockify_workspace_id) > 5 &&
                       strlen(cfg.clockify_user_id) > 5;
    strncpy(s_clk.project_name, cfg.clockify_project_name, sizeof(s_clk.project_name) - 1);

    if (s_restore_pending && current_utc_epoch() > 1700000000LL) {
        // Wall clock is available now: rebuild elapsed time / pause display from the persisted state
        if (s_clk.running && s_clk.start_epoch > 0) {
            int64_t e = current_utc_epoch() - s_clk.start_epoch;
            s_base_elapsed_s = e > 0 ? (uint32_t)e : 0;
            s_sync_monotonic_s = esp_timer_get_time() / 1000000LL;
        } else {
            update_carry_from_cache(&cfg);
        }
        s_restore_pending = false;
    }

    if (s_clk.running && s_restore_pending) {
        s_clk.elapsed_seconds = 0; // clock not set yet after boot
        s_clk.paused = false;
    } else if (s_clk.running) {
        int64_t delta = (esp_timer_get_time() / 1000000LL) - s_sync_monotonic_s;
        if (delta < 0) delta = 0;
        s_clk.elapsed_seconds = s_base_elapsed_s + (uint32_t)delta;
        s_clk.paused = false;
    } else {
        s_clk.elapsed_seconds = 0;
        s_clk.paused = false;
        if (s_carry_end_epoch > 0 && cfg.clockify_merge_min > 0) {
            int64_t gap = current_utc_epoch() - s_carry_end_epoch;
            if (gap >= 0 && gap < (int64_t)cfg.clockify_merge_min * 60) {
                s_clk.elapsed_seconds = s_carry_s;
                s_clk.paused = true;
            } else {
                s_carry_s = 0;
                s_carry_end_epoch = 0;
            }
        }
    }
    *out = s_clk;

    // Live countdown while Clockify is rate limiting us (fits the 17-character status line)
    int64_t limit_left_us = s_rate_limited_until_us - esp_timer_get_time();
    if (limit_left_us > 0) {
        int left = (int)((limit_left_us + 999999) / 1000000);
        if (left >= 60) snprintf(out->status_msg, sizeof(out->status_msg), "30/h limit: %dm%02ds", left / 60, left % 60);
        else snprintf(out->status_msg, sizeof(out->status_msg), "30/h limit: %ds", left);
    }

    if (s_pending) {
        // Optimistic display while a debounced / in-flight request has not been confirmed yet
        int64_t mono = esp_timer_get_time() / 1000000LL;
        if (s_opt_running) {
            int64_t d = mono - s_opt_mono_s;
            out->running = true;
            out->paused = false;
            out->elapsed_seconds = s_opt_base_s + (uint32_t)(d > 0 ? d : 0);
        } else {
            int64_t gap = current_utc_epoch() - s_opt_carry_end_epoch;
            bool hold = cfg.clockify_merge_min > 0 && gap >= 0 && gap < (int64_t)cfg.clockify_merge_min * 60;
            out->running = false;
            out->paused = hold;
            out->elapsed_seconds = hold ? s_opt_carry_s : 0;
        }
    }
}

// Persistent worker with its stack in PSRAM (internal RAM is too fragmented to start 8 KB stacks on demand)
#define CLK_STACK_BYTES 8192
static StaticTask_t s_clk_tcb;
static TaskHandle_t s_clk_handle = NULL;
static volatile int s_clk_action = 0;

static void clockify_worker(void *arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        clockify_run(s_clk_action);
    }
}

static bool clockify_start(int action) {
    if (!s_clk_handle) {
        s_clk_handle = matos_task_start_psram(clockify_worker, "clk_worker", CLK_STACK_BYTES, NULL, 5, &s_clk_tcb);
    }
    if (!s_clk_handle) return false;
    s_clk_action = action;
    s_clk.busy = true;
    xTaskNotifyGive(s_clk_handle);
    return true;
}

void matos_clockify_refresh(void) {
    if (s_clk.busy) {
        ESP_LOGW(TAG, "sync ignored: previous request still running");
        return;
    }
    clockify_start(0);
}

void matos_clockify_init(void) {
    clk_persist_t p;
    if (!matos_config_nv_get_blob("clk_state", &p, sizeof(p)) || p.magic != CLK_PERSIST_MAGIC) return;
    s_clk.running = p.running;
    s_clk.start_epoch = p.start_epoch;
    s_clk.synced = true;
    s_synced_epoch = p.synced_epoch;
    s_last.valid = p.last_valid;
    s_last.start = p.last_start;
    s_last.end = p.last_end;
    memcpy(s_last.id, p.last_id, sizeof(s_last.id));
    memcpy(s_last.project, p.last_project, sizeof(s_last.project));
    s_restore_pending = true;
    snprintf(s_clk.status_msg, sizeof(s_clk.status_msg), p.running ? "Tracking active" : "Idle - ready");
    ESP_LOGI(TAG, "state restored from flash (running=%d, last entry %s)", p.running, p.last_valid ? "known" : "unknown");
}

void matos_clockify_refresh_if_stale(void) {
    if (cache_stale()) {
        matos_clockify_refresh();
    } else {
        ESP_LOGI(TAG, "state is fresh (cached) - no request");
    }
}

void matos_clockify_set_running(bool want, uint32_t delay_ms) {
    matos_clockify_state_t cur;
    matos_clockify_get_state(&cur); // what the user currently sees
    if (!cur.configured || want == cur.running) return;

    if (!s_inflight && want == s_clk.running) {
        s_pending = 0; // back to the confirmed state before anything was sent: just cancel
        ESP_LOGI(TAG, "pending request cancelled (state flipped back)");
        return;
    }
    int64_t mono = esp_timer_get_time() / 1000000LL;
    if (want) {
        s_opt_base_s = cur.paused ? cur.elapsed_seconds : 0; // continues the previous entry if still paused
        s_opt_mono_s = mono;
        s_opt_start_epoch = current_utc_epoch();
        s_opt_running = true;
    } else {
        s_opt_carry_s = cur.elapsed_seconds;
        s_opt_carry_end_epoch = current_utc_epoch();
        s_opt_running = false;
    }
    s_pending = want ? 2 : 3;
    s_pending_due_us = esp_timer_get_time() + (int64_t)delay_ms * 1000LL;
    ESP_LOGI(TAG, "%s requested (optimistic), sending in %u ms", want ? "start" : "stop", (unsigned)delay_ms);
}

void matos_clockify_tick(void) {
    if (s_pending && !s_inflight && !s_clk.busy && esp_timer_get_time() >= s_pending_due_us) {
        s_inflight = s_pending;
        if (!clockify_start(s_pending)) s_inflight = 0;
    }
}

void matos_clockify_flush(void) {
    if (s_pending && !s_inflight) s_pending_due_us = 0;
}

bool matos_clockify_pending(void) {
    return s_pending != 0 || s_inflight != 0;
}

void matos_clockify_toggle(void) {
    matos_clockify_state_t cur;
    matos_clockify_get_state(&cur);
    matos_clockify_set_running(!cur.running, 0);
}

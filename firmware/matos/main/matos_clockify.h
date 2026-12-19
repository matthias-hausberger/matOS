#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool configured;
    bool busy;
    bool running;
    bool synced;
    bool paused;                  // stopped, but within the merge window: timer shows the last entry's total
    int64_t start_epoch;          // UTC epoch seconds when current timer started
    uint32_t elapsed_seconds;     // Computed live elapsed seconds
    char project_name[48];
    char description[64];
    char status_msg[40];
} matos_clockify_state_t;

void matos_clockify_init(void);                   // restore the persisted state (call once after matos_config_init)
void matos_clockify_get_state(matos_clockify_state_t *out);
void matos_clockify_refresh(void);                // manual sync: always sends a request
void matos_clockify_refresh_if_stale(void);       // sync only if the cached state is older than 15 min / unknown
void matos_clockify_toggle(void);                 // manual start/stop: optimistic, sent immediately
// Tilt start/stop: optimistic display now, request sent after delay_ms; flipping back before that cancels it
void matos_clockify_set_running(bool want, uint32_t delay_ms);
void matos_clockify_tick(void);                   // call every loop: sends due requests (also while in other apps)
void matos_clockify_flush(void);                  // send a pending request now (e.g. when leaving the app)
bool matos_clockify_pending(void);                // request waiting or in flight (keep Wi-Fi up!)

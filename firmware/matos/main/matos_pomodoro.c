#include "matos_pomodoro.h"

#include <stdlib.h>
#include <string.h>

#include "matos_config.h"

static const uint8_t WORK_OPTS[] = {5, 10, 15, 20, 25, 30, 45, 50, 60, 90};
static const uint8_t BREAK_OPTS[] = {1, 2, 3, 5, 10, 15};
static const uint8_t LONG_OPTS[] = {10, 15, 20, 30};
#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))

static matos_pomo_state_t s_st;
static int64_t s_last_us = 0;
static int64_t s_work_us = 0;
static int64_t s_break_us = 0;
static bool s_prev_work = true;
static bool s_manual_running = false;
static bool s_manual_work = true;
static uint32_t s_last_beep_rem = 99;

static uint8_t next_opt(const uint8_t *opts, size_t n, uint8_t cur) {
    for (size_t i = 0; i < n; i++) {
        if (opts[i] > cur) return opts[i];
    }
    return opts[0];
}

static void apply_targets(void) {
    s_st.work_target_s = (uint32_t)s_st.work_min * 60u;
    s_st.break_target_s = (((s_st.completed % 4) == 0 && s_st.completed > 0) ? (uint32_t)s_st.long_break_min
                                                                             : (uint32_t)s_st.break_min) * 60u;
}

// Settings live in the stick's normal config (NVS + JSON), so they survive reboots and power-off.
static void persist(void) {
    matos_config_t *c = calloc(1, sizeof(matos_config_t));
    if (!c) return;
    matos_config_get(c);
    c->pomo_auto = s_st.auto_mode;
    c->pomo_sound = s_st.sound;
    c->pomo_work_min = s_st.work_min;
    c->pomo_break_min = s_st.break_min;
    c->pomo_long_min = s_st.long_break_min;
    matos_config_save(c);
    free(c);
}

void matos_pomodoro_init(void) {
    memset(&s_st, 0, sizeof(s_st));
    matos_config_t *c = calloc(1, sizeof(matos_config_t));
    if (c) {
        matos_config_get(c);
        s_st.auto_mode = c->pomo_auto;
        s_st.sound = c->pomo_sound > 3 ? 2 : c->pomo_sound;
        s_st.work_min = c->pomo_work_min;
        s_st.break_min = c->pomo_break_min;
        s_st.long_break_min = c->pomo_long_min;
        free(c);
    }
    if (s_st.work_min == 0) s_st.work_min = 25;
    if (s_st.break_min == 0) s_st.break_min = 5;
    if (s_st.long_break_min == 0) s_st.long_break_min = 15;
    s_st.work_phase = true;
    apply_targets();
}

void matos_pomodoro_reset(void) {
    matos_pomo_state_t keep = s_st;
    memset(&s_st, 0, sizeof(s_st));
    s_st.auto_mode = keep.auto_mode;
    s_st.sound = keep.sound;
    s_last_beep_rem = 99;
    s_st.work_min = keep.work_min;
    s_st.break_min = keep.break_min;
    s_st.long_break_min = keep.long_break_min;
    s_st.work_phase = true;
    s_work_us = 0;
    s_break_us = 0;
    s_last_us = 0;
    s_prev_work = true;
    s_manual_running = false;
    s_manual_work = true;
    apply_targets();
}

void matos_pomodoro_cycle_sound(void) {
    s_st.sound = (uint8_t)((s_st.sound + 1) % 4);
    persist();
}

void matos_pomodoro_toggle_auto(void) {
    s_st.auto_mode = !s_st.auto_mode;
    matos_pomodoro_reset();
    persist();
}

void matos_pomodoro_click(void) {
    if (s_st.auto_mode) return;
    if (!s_manual_running) {
        s_manual_running = true;
        s_manual_work = true;
    } else {
        s_manual_work = !s_manual_work;
    }
}

void matos_pomodoro_step_work(void) {
    s_st.work_min = next_opt(WORK_OPTS, COUNT_OF(WORK_OPTS), s_st.work_min);
    apply_targets();
    persist();
}

void matos_pomodoro_step_break(void) {
    s_st.break_min = next_opt(BREAK_OPTS, COUNT_OF(BREAK_OPTS), s_st.break_min);
    apply_targets();
    persist();
}

void matos_pomodoro_step_long(void) {
    s_st.long_break_min = next_opt(LONG_OPTS, COUNT_OF(LONG_OPTS), s_st.long_break_min);
    apply_targets();
    persist();
}

void matos_pomodoro_suspend(void) {
    s_last_us = 0;
}

int matos_pomodoro_tick(bool on_side, int64_t now_us) {
    int alert = MATOS_POMO_ALERT_NONE;
    int64_t dt = (s_last_us > 0) ? (now_us - s_last_us) : 0;
    s_last_us = now_us;
    if (dt < 0 || dt > 2000000) dt = 0; // ignore gaps (screen asleep / task stalled)

    bool work = s_st.auto_mode ? on_side : s_manual_work;
    bool running = s_st.auto_mode ? true : s_manual_running;
    s_st.work_phase = work;
    s_st.running = running;
    if (!running) return alert;

    if (work != s_prev_work) {
        if (work) {
            // Back to work: the break ends
            s_break_us = 0;
            s_st.break_s = 0;
            s_st.break_done = false;
        } else if (s_st.awaiting_break) {
            // Pomodoro was finished while working; the break starts now
            s_st.awaiting_break = false;
            s_break_us = 0;
            s_st.break_s = 0;
            s_st.break_done = false;
        }
        s_prev_work = work;
        s_last_beep_rem = 99;
    }

    if (work) {
        if (!s_st.awaiting_break) {
            s_work_us += dt;
            s_st.work_s = (uint32_t)(s_work_us / 1000000LL);
            if (s_st.work_s >= s_st.work_target_s) {
                s_st.completed++;
                s_st.awaiting_break = true;
                apply_targets(); // picks the long break on every 4th pomodoro
                s_work_us = 0;
                s_st.work_s = 0;
                alert = MATOS_POMO_ALERT_WORK_DONE;
            }
        }
    } else if (!s_st.break_done) {
        s_break_us += dt;
        s_st.break_s = (uint32_t)(s_break_us / 1000000LL);
        if (s_st.break_s >= s_st.break_target_s) {
            s_st.break_s = s_st.break_target_s;
            s_st.break_done = true;
            alert = MATOS_POMO_ALERT_BREAK_END;
        }
    }

    // Quiet countdown beeps: one per second in the last 10 s of a phase, the final one (1 s left) longer
    if (alert == MATOS_POMO_ALERT_NONE && s_st.sound > 0) {
        uint32_t rem = 0;
        if (work && !s_st.awaiting_break) rem = s_st.work_target_s - s_st.work_s;
        else if (!work && !s_st.break_done) rem = s_st.break_target_s - s_st.break_s;
        if (rem >= 1 && rem <= 10) {
            if (rem != s_last_beep_rem) {
                s_last_beep_rem = rem;
                alert = (rem == 1) ? MATOS_POMO_ALERT_TICK_LAST : MATOS_POMO_ALERT_TICK;
            }
        } else if (rem > 10) {
            s_last_beep_rem = 99;
        }
    }
    return alert;
}

void matos_pomodoro_get_state(matos_pomo_state_t *out) {
    if (out) *out = s_st;
}

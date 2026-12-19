#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t sound;         // Countdown beep volume in the last 10 s of a phase: 0 = off, 1 = low, 2 = medium, 3 = high
    bool auto_mode;        // true: orientation switches phases (side = work, flat/upright = break); false: M5 click
    bool running;          // Timers are counting (always true in auto mode; manual mode starts idle)
    bool work_phase;       // Current phase: work (true) or break (false)
    bool awaiting_break;   // Pomodoro finished while still on its side; waiting for the stick to be put down
    bool break_done;       // Break target reached -> time to get back to work
    uint32_t work_s;       // Elapsed work seconds of the current pomodoro
    uint32_t break_s;      // Elapsed break seconds
    uint32_t work_target_s;
    uint32_t break_target_s; // Current break length (long break every 4th pomodoro)
    uint8_t completed;     // Completed pomodoros
    uint8_t work_min;
    uint8_t break_min;
    uint8_t long_break_min;
} matos_pomo_state_t;

#define MATOS_POMO_ALERT_NONE      0
#define MATOS_POMO_ALERT_WORK_DONE 1
#define MATOS_POMO_ALERT_BREAK_END 2
#define MATOS_POMO_ALERT_TICK      3 // short countdown beep (10..2 s left)
#define MATOS_POMO_ALERT_TICK_LAST 4 // longer final beep (1 s left)

void matos_pomodoro_init(void);
// Call every UI loop tick while the Pomodoro screen is open. Returns a MATOS_POMO_ALERT_* when a phase just ended.
int matos_pomodoro_tick(bool on_side, int64_t now_us);
void matos_pomodoro_reset(void);          // Reset timers and the pomodoro counter
void matos_pomodoro_click(void);          // Manual mode: start (idle) or switch work <-> break
void matos_pomodoro_cycle_sound(void);    // Countdown beep volume: Off -> Low -> Medium -> High -> Off
void matos_pomodoro_toggle_auto(void);    // Auto (orientation) <-> manual (M5 click); resets the timers
void matos_pomodoro_step_work(void);      // Cycle work length (5..90 min)
void matos_pomodoro_step_break(void);     // Cycle break length (1..15 min)
void matos_pomodoro_step_long(void);      // Cycle long-break length (10..30 min)
void matos_pomodoro_suspend(void);        // Screen closed: stop counting (call before leaving the tool)
void matos_pomodoro_get_state(matos_pomo_state_t *out);

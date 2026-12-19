#include "matos_matty.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_random.h"
#include "esp_timer.h"
#include "matos_config.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "matos_gfx.h"
#include "matos_task.h"
#include "matos_weather.h"

// ---------------------------------------------------------------- arena (the "bottle") and constants
#define SW 135        // screen
#define SH 240
#define LID 18        // opaque header strip with the indicators: not part of the walkable arena
#define AX 0
#define AY LID
#define AW SW
#define AH (SH - LID)
#undef MR      // (xtensa's specreg.h defines a register called MR)
#define MR 14.0f      // Matty's collision radius
#define IR 6.0f       // item radius
#define G_PX 520.0f   // px/s^2 per g
#define REST 0.55f    // wall restitution

#define NPART 28
#define NITEM 3
#define SAVE_MAGIC 0x4D415431u // "MAT1"

typedef struct {
    uint32_t magic;
    int64_t born;
    int64_t last;
    uint32_t treats;
    uint32_t xp;
    uint8_t hunger;
    uint8_t joy;
    uint8_t pad[2];
} save_t;

typedef enum { PH_NIGHT, PH_MORNING, PH_DAY, PH_EVENING } phase_t;
typedef enum { W_NONE, W_L, W_R, W_T, W_B } wall_t;
typedef enum { IT_COOKIE, IT_BALL, IT_STAR, IT_SHROOM } item_type_t;
typedef enum { P_SPARK, P_HEART, P_NOTE, P_BUBBLE, P_Z, P_SNOW, P_CRUMB, P_STAR, P_DROP, P_PUFF } part_type_t;
typedef enum {
    EV_NONE, EV_YAWN, EV_BUBBLES, EV_HICCUP, EV_WAVE, EV_SPIN, EV_SING, EV_SNEEZE, EV_BUTTERFLY,
    EV_STARFALL, EV_RAIN, EV_HEARTS, EV_DISCO, EV_COUNT
} event_t;

typedef struct {
    float x, y, vx, vy, life, max;
    uint8_t type;
    uint16_t color;
} part_t;

typedef struct {
    bool on;
    uint8_t type;
    float x, y, vx, vy, life, cool;
} item_t;

// ---------------------------------------------------------------- state
static save_t s_save;
static bool s_loaded = false;
static uint8_t s_hat, s_col, s_itm, s_snd, s_tmc, s_wxc, s_evc; // mirrored from config (settings live in the normal config/JSON)

static struct {
    float x, y, vx, vy;
    float ux, uy;        // smoothed "up" (opposite of gravity), unit vector
    float gx, gy;        // smoothed gravity in g
    float sq, sq_v;      // squash (+) / stretch (-) spring
    float look_x, look_y;
    float blink, blink_next;
    float walk_goal, walk_wait, hop_cd;
    float zgx, zgy;      // zero-g wander goal
    float dizzy, shake, fall_t;
    float eat_t, trip_t, ouch_t, happy_t, wake_t, nap_t, trick_t, spin_t;
    bool asleep;
    int ev;
    float ev_t, ev_dur, ev_next, ev_tick;
    float anim;
    float say_next, save_next, stat_t, hint_t, time_next;
    float bf_x, bf_y, bf_t; // butterfly visitor
    float disco_phase;
    float sux, suy; // slow in-plane "up" direction the sky is aligned to (holds while the stick lies flat)
    float azs;      // smoothed out-of-plane gravity component
    float ctp, cphi, cphiv;  // clouds: delayed pitch target, lazy pitch, its swing speed
    float cta, cang, cangv;  // clouds: delayed roll target, lazy roll angle, its swing speed
    bool stuck;     // screen face down: glued to the glass
    float stuck_t, spin, slip_t, climb_say;
    float zd;       // depth toward the glass: 0 = standing normally, 1 = pressed against the screen (screen tilted face down)
    bool zd_say;
    uint8_t caf, alc, drink_kind; // caffeine level 0..4, alcohol level 0..4 (each drops one level per minute)
    float caf_t, alc_t, drink_t, tip_t, tip_next, lie;
    float quiet_t;  // seconds without any interaction: he gets calmer and quieter, silent after ~2 minutes
    bool passed;    // passed out (alcohol level 4)
    // building: while the stick stands very still he plants things and builds a house; moving it ruins everything
    uint8_t b_state, b_task, b_wall;
    int8_t b_idx;
    bool b_armed, b_flat, working;
    float b_t, b_site, b_stand, still_t, dot_s, gref[3], bn[3], work_tick, b_smash_t, cfg_t;
    bool b_fin;     // building is over for this visit (all done or ruined): at night he may go to sleep now
    uint8_t hs;     // house visit (HS_*): walks to the door, goes in, stays for 5..30 minutes, comes out again
    float hs_t, hs_dur, hs_f, hs_say; // time in state, length of the stay, door curtain 0..1, next chatter
    bool hs_want, hs_shk; // house finished: he wants to go in (after hs_pend s) / a shake is in progress
    float hs_grace, hs_pend, hs_cd, b_turbo; // delay until he goes in, crack cooldown, test: super fast building (seconds left)
    uint8_t hs_cr, hs_act; // cracks in the walls 0..3 (4th shake: it collapses), action waiting for him to come out
    uint8_t dv, tn; // dive state (DV_*) and tentacle state (TN_*)
    bool dv_tent;   // this dive ends in a tentacle attack
    bool dv_gog;    // diving goggles on
    bool gone;      // the tentacle has pulled him out of the picture
    int8_t tn_side; // which side the tentacle comes from (+1 / -1 along the room's horizontal)
    float dv_t, dv_lvl, dv_sub, dv_say, fish_next; // dive: time in state, water level 0..1, how far he is under water
    float tn_t, tn_coil, tn_bx, tn_by, tn_tx, tn_ty, tn_sx, tn_sy; // tentacle: time, grip, base (screen edge), tip, grab point
    float cry_t, cry_tick, ruin_t;
    bool flat;
    float phi;     // pitch of the screen above the horizon in degrees: 0 = upright, 90 = flat face up, < 0 = facing down
    float act;     // 1 right after an interaction, fades to 0 over ~60 s (calm)
    float wox, woy; // rain / snow drift, integrated along gravity so the drops never jump when the stick turns
    float flash, bolt_next, thunder_t; // storm: lightning flash, time to the next one, delay until the thunder
    uint32_t bolt_seed;
} M;
static int s_wx_code = -1; // cached weather code (-1 unknown)

static float calm_lerp(float calm, float active) { return calm + (active - calm) * M.act; }
static float caf_boost(void) { // coffee: speed multiplier per level (the last level is extreme)
    static const float b[5] = {1.0f, 1.7f, 2.6f, 6.0f, 9.0f};
    return b[M.caf > 4 ? 4 : M.caf];
}

static part_t s_part[NPART];
static item_t s_item[NITEM];
typedef enum { MN_NONE, MN_ACTIONS, MN_SETTINGS, MN_FEED, MN_PLAY } menu_t;
static int s_menu = MN_NONE;
static int s_menu_sel = 0;
static int s_tz = 0;
static bool s_time_ok = false;
static int64_t s_epoch = 0;
static struct tm s_tm;
static float s_sim_t = 0.0f;

// speech bubble (typewriter)
static char s_l1[20], s_l2[20];
static float s_say_t = -1.0f, s_say_hold = 0.0f;

#define ACT_COUNT 4   // Feed, Action, Nap, Stats
#define FEED_COUNT 6  // Random, Cookie, Star, Shroom, Coffee, Beer
#define PLAY_COUNT 8  // Party, Sing, Ball, Backflip, Tickle, Go Diving, Robot Fight, Space
#define CAF_MAX 4
#define ALC_MAX 4
#define SET_COUNT 7
static const char *HAT_NAMES[] = {"Auto", "None", "Party", "Crown", "Santa", "Sprout", "Shades"};
static const char *COL_NAMES[] = {"Auto", "Peach", "Lavender", "Sky", "Butter", "Pink", "Coral"};
static const char *ITEM_NAMES[] = {"Random", "Cookie", "Ball", "Star", "Shroom"};
static const char *SND_NAMES[] = {"Off", "Low", "Medium", "High"};
static const char *TIME_NAMES[] = {"System", "Day", "Night", "Sunrise", "Sunset"};
static const char *EVT_NAMES[] = {"Often", "Sometimes", "Rarely"};
static const char *WX_NAMES[] = {"System", "Sunny", "Cloudy", "Rain", "Downpour", "Storm", "Snow"};

// body color, dark rim, light highlight
static const uint8_t PAL[6][9] = {
    {255, 176, 140, 190, 98, 78, 255, 226, 208},   // peach
    {192, 164, 255, 112, 86, 190, 232, 220, 255},  // lavender
    {130, 202, 255, 54, 120, 196, 214, 238, 255},  // sky
    {255, 216, 112, 196, 140, 40, 255, 240, 190},  // butter
    {255, 146, 186, 196, 70, 120, 255, 214, 230},  // pink
    {255, 128, 112, 188, 64, 56, 255, 206, 196},   // coral
};

// ---------------------------------------------------------------- quips (short, English)
static const char *const Q_IDLE[] = {
    "Is it snack time yet?", "Drink some water!", "Posture check!", "Stretch your back!",
    "I live in a bottle.", "Glub glub.", "Ship it!", "Tabs. So many tabs.",
    "Works on my bottle.", "Have you tried a nap?", "Blink. You forgot.", "I believe in you!",
    "Coffee? Coffee.", "Let's refactor later.", "Is that a bug?", "Deploying on Friday? Bold.",
    "Meeting? I'm muted.", "I name this corner Bob.", "Wall. Wall. Floor. Wall.", "Psst. Take a break.",
    "100% water. Mostly.", "I counted the pixels.", "Cork's stuck again.", "Hello, human.",
    "Nice desk you have.", "Don't mind me.", "Ctrl+Z my day?", "It's not a bug, it's me.",
    "Rubber duck? I'm free.", "Hmm. Semicolon?",
};
static const char *const Q_HUNGRY[] = {"I'm hungry...", "Cookie? Please?", "Tummy says grumble.", "Feed me, human!", "Is that a cookie? No."};
static const char *const Q_SAD[] = {"Play with me?", "I'm a bit bored.", "Shake me a little?", "Press M5. Please?"};
static const char *const Q_HOME[] = {"Cozy in here.", "Nobody can find me.", "Best house ever.", "*yawn*", "Is it tea time?", "Home sweet home."};
static const char *const Q_NIGHT[] = {"Zzz... five more.", "It's so late...", "Go to bed, human.", "Counting sheep: 42.", "Night mode: cozy."};
static const char *const Q_MORNING[] = {"Good morning!", "Rise and shine!", "Coffee time!", "New day, new bugs."};
static const char *const Q_EVENING[] = {"Evening vibes.", "Almost done today?", "Dinner time soon?"};
static const char *const Q_DIZZY[] = {"Whoa... spinny.", "Room's spinning...", "Too much shake.", "I see stars!", "Ugh. Wobbly.", "Stop spinning me!"};
static const char *const Q_TREAT[] = {"Nom nom!", "Yummy!", "Best day ever!", "More please!", "Delicious!"};
static const char *const Q_BACK[] = {"You're back!", "I missed you!", "Where were you?", "Finally! Hi!"};
static const char *const Q_HAPPY[] = {"Life is good.", "I love it here.", "You're the best!", "Happy happy happy."};
static const char *const Q_OUCH[] = {"Ouch!", "Oof!", "My head!", "That hurt!", "Ow! Be gentle!", "Gravity is rude.", "I'm filing a complaint.", "Not the head!"};
static const char *const Q_STUCK[] = {"Flip me around please!", "I can't move!", "Mmmf! Squished!", "Help, I'm glued!", "Please flip me!", "It's so flat in here."};
static const char *const Q_CLIMB[] = {"Hff... so steep.", "Almost there...", "Why uphill?!", "Climbing... slowly..."};
static const char *const Q_SLIP[] = {"Whoa!", "Nooo!", "I slipped!", "Aaah!"};
static const char *const Q_FALL[] = {"Wheeee!", "Falling!!", "Aaaaah!"};
static const char *const Q_TIPSY[] = {"Hic! I'm fine.", "Ish all good!", "The room is moving.", "I love you, human!", "Hic... whoopsie."};
static const char *const Q_WIRED[] = {"Can't. Sit. Still.", "I can see sound!", "Let's GO go GO!", "Faster! Faster!", "Is it Monday? Yes."};
static const char *const Q_DIVE[] = {"Blub blub!", "Hello, fishies!", "So quiet down here.", "Look, a fish!", "I'm a mermaid!", "Glub glub."};
static const char *const Q_SMASH[] = {"BOOM!", "Wheee!", "Smash!", "Again!!", "Next one!"};
static const char *const Q_RUIN[] = {"My little world!", "Why?! Why?!", "It's all gone...", "I worked so hard...", "Noooo!"};
static const char *const Q_THUNDER[] = {"Eek! Thunder!", "Hold me!", "Make it stop!", "Boom?! Boom!"};
#define NQ(a) ((int)(sizeof(a) / sizeof((a)[0])))

// ---------------------------------------------------------------- helpers
static float frand(float a, float b) { return a + (b - a) * (float)(esp_random() % 10000u) / 10000.0f; }
static int irand(int n) { return n > 0 ? (int)(esp_random() % (uint32_t)n) : 0; }
static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static uint16_t rgb(const uint8_t *c) { return gfx_rgb(c[0], c[1], c[2]); }

static uint16_t hsv565(float h, float s, float v) {
    h = h - floorf(h);
    float r = 0, g = 0, b = 0;
    int i = (int)(h * 6.0f);
    float f = h * 6.0f - (float)i, p = v * (1 - s), q = v * (1 - f * s), t = v * (1 - (1 - f) * s);
    switch (i % 6) {
        case 0: r = v; g = t; b = p; break;
        case 1: r = q; g = v; b = p; break;
        case 2: r = p; g = v; b = t; break;
        case 3: r = p; g = q; b = v; break;
        case 4: r = t; g = p; b = v; break;
        default: r = v; g = p; b = q; break;
    }
    return gfx_rgb((uint8_t)(r * 255), (uint8_t)(g * 255), (uint8_t)(b * 255));
}

// Time: the clock (UTC offset of the Weather location) or a fixed Day / Night chosen in Matty's settings
static void refresh_time(void) {
    time_t t = time(NULL);
    s_time_ok = t > 1700000000;
    s_epoch = s_time_ok ? (int64_t)t : 0;
    if (s_time_ok) {
        time_t l = t + s_tz;
        gmtime_r(&l, &s_tm);
    }
}

// Hour of day as the sky sees it (unknown clock = day)
static float hour_eff(void) {
    if (s_tmc == 1) return 12.0f;
    if (s_tmc == 2) return 1.0f;
    if (s_tmc == 3) return 6.0f;  // sunrise
    if (s_tmc == 4) return 17.9f; // sunset
    return s_time_ok ? (float)s_tm.tm_hour + (float)s_tm.tm_min / 60.0f : 12.0f;
}

static phase_t phase_now(void) {
    float h = hour_eff();
    if (h >= 22.0f || h < 6.0f) return PH_NIGHT;
    if (h < 10.0f) return PH_MORNING;
    if (h < 17.0f) return PH_DAY;
    return PH_EVENING;
}

// Effective weather: the Weather tool's WMO code, or the kind chosen in Matty's settings
typedef struct {
    uint8_t clouds; // 0 clear, 1 few, 2 some, 3 overcast (hides sun / moon / stars)
    uint8_t precip; // 0 none, 1 rain, 2 heavy rain, 3 snow
    bool storm;
} wx_t;

// No weather data (no Wi-Fi / companion yet): a sky picked once per boot, fair weather is the most likely.
// It stays the same when the app is left and re-entered; a full restart picks a new one.
static wx_t wx_random(void) {
    static wx_t w;
    static bool set = false;
    if (!set) {
        set = true;
        int r = irand(100);
        w.clouds = 0; w.precip = 0; w.storm = false;
        if (r < 32) { /* clear */ }
        else if (r < 48) w.clouds = 1;
        else if (r < 62) w.clouds = 2;
        else if (r < 74) w.clouds = 3;
        else if (r < 86) { w.clouds = 3; w.precip = 1; }
        else if (r < 91) { w.clouds = 3; w.precip = 3; }
        else if (r < 96) { w.clouds = 3; w.precip = 2; }
        else { w.clouds = 3; w.precip = 2; w.storm = true; }
    }
    return w;
}

static wx_t wx_eff(void) {
    wx_t w = {0, 0, false};
    switch (s_wxc) {
        case 1: return w;
        case 2: w.clouds = 3; return w;
        case 3: w.clouds = 3; w.precip = 1; return w;
        case 4: w.clouds = 3; w.precip = 2; return w;
        case 5: w.clouds = 3; w.precip = 2; w.storm = true; return w;
        case 6: w.clouds = 3; w.precip = 3; return w;
        default: break;
    }
    int c = s_wx_code;
    if (c < 0) return wx_random();
    if (c == 0) return w;
    if (c == 1) w.clouds = 1;
    else if (c == 2) w.clouds = 2;
    else w.clouds = 3;
    if (c >= 95) { w.precip = 2; w.storm = true; }
    else if ((c >= 71 && c <= 77) || c == 85 || c == 86) w.precip = 3;
    else if (c == 65 || c == 67 || c == 82) w.precip = 2;
    else if ((c >= 51 && c <= 67) || (c >= 80 && c <= 82)) w.precip = 1;
    return w;
}

static bool is_december(void) { return s_time_ok && s_tm.tm_mon == 11; }

static int age_days(void) {
    if (!s_time_ok || s_save.born <= 0) return 0;
    int64_t d = (s_epoch - s_save.born) / 86400;
    return d < 0 ? 0 : (int)d;
}

static int level(void) { return 1 + (int)(s_save.xp / 25u); }

static void save_now(void) {
    if (!s_loaded) return;
    if (s_time_ok) s_save.last = s_epoch;
    matos_config_nv_set_blob("matty", &s_save, sizeof(s_save));
}

static void persist_choices(void) {
    matos_config_t *c = calloc(1, sizeof(matos_config_t));
    if (!c) return;
    matos_config_get(c);
    c->matty_hat = s_hat;
    c->matty_color = s_col;
    c->matty_item = s_itm;
    c->matty_sound = s_snd;
    c->matty_time = s_tmc;
    c->matty_weather = s_wxc;
    c->matty_events = s_evc;
    matos_config_save(c);
    free(c);
}

static void load_choices(void) {
    matos_config_t *c = calloc(1, sizeof(matos_config_t));
    if (!c) return;
    matos_config_get(c);
    s_hat = c->matty_hat <= 6 ? c->matty_hat : 0;
    s_col = c->matty_color <= 6 ? c->matty_color : 0;
    s_itm = c->matty_item <= 4 ? c->matty_item : 0;
    s_snd = c->matty_sound <= 3 ? c->matty_sound : 1;
    s_tmc = c->matty_time <= 4 ? c->matty_time : 0;
    s_wxc = c->matty_weather <= 6 ? c->matty_weather : 0;
    s_evc = c->matty_events <= 2 ? c->matty_events : 1;
    free(c);
}

static bool s_lvl_up = false;

static void gain_xp(int n) {
    uint32_t before = s_save.xp / 25u;
    s_save.xp += (uint32_t)n;
    if (s_save.xp / 25u > before) {
        M.happy_t = 2.0f;
        s_lvl_up = true;
    }
}

static void add_stat(uint8_t *v, int d) {
    int n = (int)*v + d;
    *v = (uint8_t)(n < 0 ? 0 : (n > 100 ? 100 : n));
}

// ---------------------------------------------------------------- sound
// Notes are queued and played one per frame. The amplifier is switched on only while sounds are pending: a freshly
// enabled amp swallows the first beep, so every burst starts with a short silent warm-up before the first note.
typedef struct {
    uint16_t f; // Hz, 0 = rest
    uint16_t ms;
    uint8_t rel; // loudness relative to the chosen sound level (0..100)
} note_t;

#define SQ_N 24
static note_t s_sq[SQ_N];
static int s_sq_h, s_sq_t;
static volatile bool s_spk_on = false; // owned by the sound task
static volatile bool s_stop_req = false;
static SemaphoreHandle_t s_sq_mu = NULL; // guards the note queue (game loop pushes, sound task pops)
static TaskHandle_t s_snd_h = NULL;
static StaticTask_t s_snd_tcb;
static float s_thud_cd = 0;
static int s_blip_idx = 0;
static bool s_fall_snd = false;

typedef enum {
    SFX_TICK, SFX_SELECT, SFX_TOSS, SFX_BOOP, SFX_EAT, SFX_STAR, SFX_SHROOM, SFX_OUCH, SFX_THUD, SFX_BOUNCE, SFX_WAKE,
    SFX_HOP, SFX_YAWN, SFX_HICCUP, SFX_SNEEZE, SFX_TRICK, SFX_LEVEL, SFX_NOTE, SFX_BEAT, SFX_SPIN, SFX_HELLO,
    SFX_RAIN, SFX_FALL, SFX_DIZZY, SFX_TWEET, SFX_KISS, SFX_SPLAT, SFX_RELIEF, SFX_SLIP, SFX_THUNDER, SFX_SLURP, SFX_ZING, SFX_TOK, SFX_SOB, SFX_RUIN, SFX_BLUB, SFX_SCREAM, SFX_PLOP, SFX_ALERT, SFX_UFO, SFX_WHOOSH, SFX_WHALE, SFX_ZAP, SFX_WIN, SFX_FAIL, SFX_PUNCH,
    SFX_ROBOT, SFX_DING, SFX_BOOM, SFX_BEEP
} sfx_t;

static uint8_t snd_vol(uint8_t rel) {
    static const uint8_t base[4] = {0, 25, 50, 80}; // same scale as the Pomodoro countdown beeps (battery-safe)
    int v = base[s_snd & 3] * rel / 100;
    return (uint8_t)(v < 6 ? 6 : v);
}

static bool s_loud; // announcement sounds ignore the quiet-fade
static void snd_note(uint16_t f, uint16_t ms, uint8_t rel) {
    if (s_snd == 0) return;
    if (esp_timer_get_time() < 10000000) return; // silent while the stick is still booting (amp + radios at once can brown out)
    float qf = s_loud ? 1.0f : 1.0f - M.quiet_t / 120.0f; // ever quieter while nobody touches the stick, silent after ~2 minutes (announcements stay loud)
    if (qf < 0.12f) return;
    rel = (uint8_t)((float)rel * qf);
    if (!s_snd_h || !s_sq_mu || xSemaphoreTake(s_sq_mu, pdMS_TO_TICKS(2)) != pdTRUE) return;
    int n = (s_sq_t + 1) % SQ_N;
    if (n != s_sq_h) { // (queue full: drop)
        s_sq[s_sq_t].f = f;
        s_sq[s_sq_t].ms = ms;
        s_sq[s_sq_t].rel = rel;
        s_sq_t = n;
    }
    xSemaphoreGive(s_sq_mu);
    xTaskNotifyGive(s_snd_h);
}

// Silence right away: the sound task drops the queue and switches the amp off (waits for its acknowledgement).
static void snd_stop(void) {
    if (!s_snd_h) return;
    s_stop_req = true;
    xTaskNotifyGive(s_snd_h);
    for (int i = 0; i < 60 && s_stop_req; i++) vTaskDelay(pdMS_TO_TICKS(10));
}

static void sfx(sfx_t id) {
    if (s_snd == 0) return;
    static const uint16_t penta[6] = {523, 587, 659, 784, 880, 1047};
    switch (id) {
        case SFX_TICK: snd_note(1900, 14, 55); break;
        case SFX_SELECT: snd_note(1200, 30, 80); snd_note(1700, 40, 80); break;
        case SFX_TOSS: snd_note(500, 25, 70); snd_note(800, 30, 70); break;
        case SFX_BOOP: snd_note(1500, 35, 90); snd_note(2000, 45, 90); break;
        case SFX_EAT:
            snd_note(420, 40, 80); snd_note(0, 50, 0); snd_note(480, 40, 80); snd_note(0, 50, 0);
            snd_note(540, 50, 80); snd_note(900, 80, 90);
            break;
        case SFX_STAR: snd_note(1175, 50, 80); snd_note(1568, 50, 80); snd_note(1976, 50, 80); snd_note(2349, 90, 90); break;
        case SFX_SHROOM:
            snd_note(400, 60, 80); snd_note(600, 60, 80); snd_note(500, 60, 80);
            snd_note(800, 60, 80); snd_note(450, 60, 80); snd_note(900, 80, 80);
            break;
        case SFX_OUCH: snd_note(320, 70, 90); snd_note(210, 120, 90); break;
        case SFX_THUD: snd_note(160, 45, 85); break;
        case SFX_BOUNCE: snd_note(260, 25, 60); break;
        case SFX_WAKE: snd_note(700, 50, 75); snd_note(1000, 70, 75); break;
        case SFX_HOP: snd_note(600, 30, 60); snd_note(900, 35, 60); break;
        case SFX_YAWN: snd_note(700, 90, 55); snd_note(600, 90, 55); snd_note(500, 90, 55); snd_note(400, 120, 55); break;
        case SFX_HICCUP: snd_note(1100, 30, 80); snd_note(1500, 25, 80); break;
        case SFX_SNEEZE: snd_note(500, 70, 55); snd_note(650, 70, 65); snd_note(260, 170, 90); break;
        case SFX_TRICK: snd_note(500, 40, 75); snd_note(700, 40, 75); snd_note(900, 40, 75); snd_note(1200, 60, 85); break;
        case SFX_LEVEL: snd_note(784, 70, 85); snd_note(988, 70, 85); snd_note(1175, 70, 85); snd_note(1568, 160, 95); break;
        case SFX_NOTE: snd_note(penta[irand(6)], 90, 70); break;
        case SFX_BEAT: snd_note(180, 50, 90); snd_note(0, 60, 0); snd_note(360, 40, 70); break;
        case SFX_SPIN:
            for (int i = 0; i < 6; i++) snd_note((uint16_t)(500 + i * 100), 35, 70);
            break;
        case SFX_HELLO: snd_note(880, 60, 70); snd_note(1175, 60, 70); snd_note(1480, 100, 75); break;
        case SFX_RAIN: snd_note(440, 100, 50); snd_note(392, 100, 50); snd_note(330, 160, 50); break;
        case SFX_FALL:
            for (int i = 0; i < 5; i++) snd_note((uint16_t)(1300 - i * 160), 30, 70);
            break;
        case SFX_DIZZY: snd_note(500, 50, 70); snd_note(430, 50, 70); snd_note(500, 50, 70); snd_note(430, 50, 70); break;
        case SFX_TWEET: snd_note(1568, 25, 55); snd_note(1760, 25, 55); snd_note(1568, 40, 55); break;
        case SFX_KISS: snd_note(900, 40, 65); snd_note(1300, 50, 65); break;
        case SFX_SPLAT: snd_note(130, 60, 95); snd_note(90, 110, 95); snd_note(0, 120, 0); snd_note(300, 80, 60); snd_note(240, 140, 60); break;
        case SFX_RELIEF: snd_note(500, 60, 75); snd_note(700, 60, 75); snd_note(1000, 120, 80); break;
        case SFX_SLIP: snd_note(900, 30, 70); snd_note(700, 30, 70); snd_note(500, 50, 70); break;
        case SFX_SLURP:
            snd_note(380, 40, 70); snd_note(0, 25, 0); snd_note(330, 40, 70); snd_note(0, 25, 0); snd_note(430, 55, 70);
            break;
        case SFX_ZING:
            for (int i = 0; i < 6; i++) snd_note((uint16_t)(700 + i * 220), 22, 65);
            break;
        case SFX_TOK: snd_note(300, 16, 45); break;
        case SFX_SOB: snd_note(440, 90, 55); snd_note(400, 90, 55); snd_note(350, 150, 55); break;
        case SFX_RUIN: snd_note(260, 60, 85); snd_note(180, 80, 85); snd_note(120, 160, 85); break;
        case SFX_BLUB:
            for (int i = 0; i < 6; i++) snd_note((uint16_t)(420 + (i % 3) * 170 + i * 30), 24, 45);
            break;
        case SFX_SCREAM:
            snd_note(1700, 70, 70); snd_note(1450, 70, 70); snd_note(1200, 90, 70); snd_note(950, 120, 65); snd_note(750, 160, 55);
            break;
        case SFX_PLOP: snd_note(320, 40, 60); snd_note(210, 70, 60); break;
        case SFX_ALERT: // loud and attention-grabbing: two rising calls
            for (int r = 0; r < 2; r++) { snd_note(880, 90, 100); snd_note(1175, 90, 100); snd_note(1568, 150, 100); snd_note(0, 70, 0); }
            break;
        case SFX_UFO: for (int i = 0; i < 8; i++) snd_note((uint16_t)(600 + (i % 2) * 190 + i * 25), 45, 65); break;
        case SFX_WHOOSH: for (int i = 0; i < 5; i++) snd_note((uint16_t)(1900 - i * 300), 22, 55); break;
        case SFX_WHALE: snd_note(180, 260, 65); snd_note(250, 320, 65); snd_note(200, 440, 60); break;
        case SFX_ZAP: for (int i = 0; i < 4; i++) snd_note((uint16_t)(250 + irand(2300)), 28, 55); break;
        case SFX_WIN: snd_note(523, 90, 85); snd_note(659, 90, 85); snd_note(784, 90, 85); snd_note(1047, 240, 90); break;
        case SFX_FAIL: snd_note(400, 120, 75); snd_note(330, 120, 75); snd_note(260, 120, 75); snd_note(180, 320, 75); break;
        case SFX_PUNCH: snd_note(150, 40, 90); snd_note(520, 20, 70); break;
        case SFX_ROBOT: snd_note(900, 30, 55); snd_note(700, 30, 55); snd_note(1100, 40, 55); break;
        case SFX_DING: snd_note(1568, 50, 75); snd_note(2093, 100, 75); break;
        case SFX_BOOM: snd_note(120, 80, 90); snd_note(80, 120, 90); snd_note(60, 280, 85); break;
        case SFX_BEEP: snd_note(1000, 130, 95); break;
        case SFX_THUNDER:
            snd_note(140, 70, 90); snd_note(100, 110, 90); snd_note(120, 60, 80); snd_note(80, 180, 85); snd_note(65, 260, 70);
            break;
    }
}

// Tones are played blocking (the I2S write returns only once the samples are queued), so they run in their own task:
// otherwise a 260 ms thunder note would freeze the game loop for 260 ms. The task never touches flash.
static void snd_task(void *arg) {
    (void)arg;
    uint32_t idle_ms = 0;
    while (true) {
        ulTaskNotifyTake(pdTRUE, s_spk_on ? pdMS_TO_TICKS(50) : portMAX_DELAY);
        while (true) {
            if (s_stop_req || s_snd == 0) {
                xSemaphoreTake(s_sq_mu, portMAX_DELAY);
                s_sq_h = s_sq_t = 0;
                xSemaphoreGive(s_sq_mu);
                if (s_spk_on) {
                    bsp_spk_set_active(false);
                    s_spk_on = false;
                }
                s_stop_req = false;
                idle_ms = 0;
                break;
            }
            note_t n = {0};
            bool have = false;
            xSemaphoreTake(s_sq_mu, portMAX_DELAY);
            if (s_sq_h != s_sq_t) {
                n = s_sq[s_sq_h];
                s_sq_h = (s_sq_h + 1) % SQ_N;
                have = true;
            }
            xSemaphoreGive(s_sq_mu);
            if (!have) {
                if (s_spk_on) { // amp stays warm for a moment, then goes off
                    idle_ms += 50;
                    if (idle_ms > 1500) {
                        bsp_spk_set_active(false);
                        s_spk_on = false;
                        idle_ms = 0;
                    }
                }
                break;
            }
            if (!s_spk_on) {
                bsp_spk_set_active(true);
                s_spk_on = true;
                int16_t z[160] = {0};
                for (int i = 0; i < 7; i++) bsp_spk_write(z, 160, 50); // ~70 ms of silence through the DAC
            }
            if (n.f == 0) vTaskDelay(pdMS_TO_TICKS(n.ms));
            else bsp_spk_play_tone(n.f, n.ms, snd_vol(n.rel));
            idle_ms = 0;
        }
    }
}

// ---------------------------------------------------------------- speech
static void put_line(char *dst, const char *src, int max) {
    int i = 0;
    for (; i < max && src[i]; i++) dst[i] = src[i];
    dst[i] = '\0';
}

static void say(const char *txt, float hold) {
    if (!txt) return;
    int n = (int)strlen(txt);
    s_l2[0] = '\0';
    if (n <= 17) {
        put_line(s_l1, txt, 17);
    } else {
        int cut = 17;
        while (cut > 6 && txt[cut] != ' ') cut--;
        if (txt[cut] != ' ') cut = 17;
        put_line(s_l1, txt, cut);
        put_line(s_l2, txt + cut + (txt[cut] == ' ' ? 1 : 0), 17);
    }
    s_say_t = 0.0f;
    s_say_hold = hold;
    s_blip_idx = 0;
}

static void say_pick(const char *const *tbl, int n, float hold) { say(tbl[irand(n)], hold); }

static bool speaking(void) {
    if (s_say_t < 0) return false;
    float total = (float)(strlen(s_l1) + strlen(s_l2)) / 24.0f + s_say_hold;
    return s_say_t < total;
}

// ---------------------------------------------------------------- particles / items
static void spawn(int type, float x, float y, float vx, float vy, float life, uint16_t color) {
    int slot = -1;
    for (int i = 0; i < NPART; i++) {
        if (s_part[i].life <= 0) { slot = i; break; }
    }
    if (slot < 0) slot = irand(NPART);
    part_t *p = &s_part[slot];
    p->x = x; p->y = y; p->vx = vx; p->vy = vy; p->life = life; p->max = life; p->type = (uint8_t)type; p->color = color;
}

static void burst(float x, float y, int n, int type, uint16_t color, float speed) {
    for (int i = 0; i < n; i++) {
        float a = frand(0, 6.2832f), s = frand(speed * 0.4f, speed);
        spawn(type, x, y, cosf(a) * s, sinf(a) * s, frand(0.5f, 1.0f), color);
    }
}

static void up_particle(int type, float x, float y, float speed, float life, uint16_t color) {
    float sx = -M.uy, sy = M.ux; // sideways
    float w = frand(-12, 12);
    spawn(type, x, y, M.ux * speed + sx * w, M.uy * speed + sy * w, life, color);
}

// A little jump along "up" - only possible while standing on a wall (gravity); lying flat he just squashes
static void hop(float v) {
    if (M.flat) {
        M.sq = fmaxf(M.sq, 0.25f);
        return;
    }
    M.vx += M.ux * v;
    M.vy += M.uy * v;
}

// req: item type, -1 = as chosen in the Treat setting, -2 = random (cookie / ball / star / shroom), -3 = random food (no ball)
static void drop_item_of(int req) {
    int slot = -1;
    for (int i = 0; i < NITEM; i++) {
        if (!s_item[i].on) { slot = i; break; }
    }
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < NITEM; i++) {
            if (s_item[i].life < s_item[slot].life) slot = i;
        }
    }
    int type = req;
    if (type == -1 && s_itm > 0) type = s_itm - 1;
    if (type < 0) {
        int r = irand(100);
        int cookie_w = s_save.hunger < 40 ? 60 : 35;
        if (r < cookie_w) type = IT_COOKIE;
        else if (type != -3 && r < cookie_w + 25) type = IT_BALL;
        else if (r < cookie_w + 45) type = IT_STAR;
        else type = IT_SHROOM;
    }
    item_t *it = &s_item[slot];
    memset(it, 0, sizeof(*it));
    it->on = true;
    it->type = (uint8_t)type;
    it->life = 45.0f;
    // falls in from the side opposite to gravity
    float cx = AX + AW * 0.5f, cy = AY + AH * 0.5f;
    it->x = cx + M.ux * (AH * 0.5f - 16) * (fabsf(M.uy) > 0.5f ? 1.0f : 0.5f) + frand(-30, 30) * fabsf(M.uy);
    it->y = cy + M.uy * (AH * 0.5f - 16) * (fabsf(M.uy) > 0.5f ? 1.0f : 0.5f) + frand(-40, 40) * fabsf(M.ux);
    it->x = clampf(it->x, AX + IR, AX + AW - IR);
    it->y = clampf(it->y, AY + IR, AY + AH - IR);
    it->vx = frand(-30, 30);
    it->vy = frand(-30, 30);
}

static void drop_item(void) { drop_item_of(-1); }

// ---------------------------------------------------------------- events
static void start_event(int ev) {
    M.ev = ev;
    M.ev_t = 0;
    M.ev_tick = 0;
    static const float dur[EV_COUNT] = {0, 2.2f, 3.5f, 3.5f, 2.2f, 1.6f, 4.5f, 1.6f, 9.0f, 0.5f, 6.0f, 3.0f, 4.5f};
    M.ev_dur = dur[ev];
    switch (ev) {
        case EV_YAWN: sfx(SFX_YAWN); break;
        case EV_SPIN: sfx(SFX_SPIN); break;
        case EV_WAVE: say("Hi there!", 1.2f); sfx(SFX_HELLO); hop(120.0f); break;
        case EV_BUTTERFLY:
            M.bf_x = (irand(2) ? AX : AX + AW);
            M.bf_y = frand(AY + 40, AY + AH - 40);
            M.bf_t = 0;
            sfx(SFX_TWEET);
            break;
        case EV_STARFALL:
            drop_item_of(IT_STAR);
            say("Look, a star!", 1.2f);
            sfx(SFX_STAR);
            break;
        case EV_RAIN: say("*sniff* rainy day...", 1.5f); sfx(SFX_RAIN); break;
        case EV_DISCO: say("Party time!", 1.2f); break;
        case EV_SNEEZE: M.ev_tick = 0; break;
        default: break;
    }
}

static void pick_event(void) {
    phase_t ph = phase_now();
    int w[EV_COUNT] = {0};
    w[EV_YAWN] = 8;
    w[EV_BUBBLES] = 10;
    w[EV_HICCUP] = 6;
    w[EV_WAVE] = 8;
    w[EV_SPIN] = 6;
    w[EV_SING] = s_save.joy > 55 ? 12 : 4;
    w[EV_SNEEZE] = 5;
    w[EV_BUTTERFLY] = ph == PH_NIGHT ? 0 : 8;
    w[EV_STARFALL] = 5;
    w[EV_RAIN] = s_save.joy < 45 ? 14 : 0;
    w[EV_HEARTS] = s_save.joy > 60 ? 8 : 2;
    w[EV_DISCO] = (s_save.joy > 70 ? 6 : 0) + 4 * M.caf;
    w[EV_HICCUP] += 12 * M.alc;
    w[EV_SING] += 5 * M.alc;
    w[EV_SPIN] += 4 * M.caf;
    int total = 0;
    for (int i = 1; i < EV_COUNT; i++) total += w[i];
    int r = irand(total > 0 ? total : 1);
    for (int i = 1; i < EV_COUNT; i++) {
        if (r < w[i]) { start_event(i); return; }
        r -= w[i];
    }
    start_event(EV_YAWN);
}

// ---------------------------------------------------------------- persistence / lifecycle
// Hunger and joy keep falling while the app is closed or the stick is off. The stick has no RTC: the elapsed time is the
// current clock (SNTP / HTTP Date once a network call succeeded) minus the saved "last seen" timestamp. When the clock is
// not known yet at app start (fresh boot), the gap is applied later, as soon as the time arrives.
static bool s_gap_pending = false;
static float s_pending_s = 0.0f; // seconds the app has been open while the clock was still unknown (already decayed live)

static bool apply_offline_gap(float skip_s) {
    bool back = false;
    if (s_save.born <= 0) s_save.born = s_epoch;
    if (s_save.last > 0 && s_epoch > s_save.last) {
        int64_t gap_min = ((s_epoch - s_save.last) - (int64_t)skip_s) / 60;
        if (gap_min < 0) gap_min = 0;
        int dh = (int)(gap_min / 9);
        int dj = (int)(gap_min / 14);
        int hun = (int)s_save.hunger - dh;
        int joy = (int)s_save.joy - dj;
        s_save.hunger = (uint8_t)(hun < 12 ? 12 : hun);
        s_save.joy = (uint8_t)(joy < 20 ? 20 : joy);
        back = gap_min > 360;
    }
    s_save.last = s_epoch;
    return back;
}

void matos_matty_init(void) {
    if (!s_snd_h) {
        s_sq_mu = xSemaphoreCreateMutex();
        if (s_sq_mu) s_snd_h = matos_task_start_psram(snd_task, "matty_snd", 6144, NULL, 4, &s_snd_tcb);
    }
    memset(&s_save, 0, sizeof(s_save));
    s_loaded = matos_config_nv_get_blob("matty", &s_save, sizeof(s_save)) && s_save.magic == SAVE_MAGIC;
    if (!s_loaded) {
        memset(&s_save, 0, sizeof(s_save));
        s_save.magic = SAVE_MAGIC;
        s_save.hunger = 80;
        s_save.joy = 70;
        s_loaded = true;
    }
    s_tz = matos_weather_utc_offset_s();
    load_choices();
}

// building structures (plants + a house on the "floor")
typedef struct {
    uint8_t kind; // 0 none, 1 tree, 2 flower, 3 house
    float t;      // position along the floor 0..1
    float age;    // seconds since planted (house: build progress 0..1)
} bstr_t;
enum { K_NONE, K_TREE, K_FLOWER, K_HOUSE };
enum { TASK_TREE, TASK_FLOWER, TASK_HOUSE };
enum { B_IDLE, B_REST, B_WALK, B_WORK };
enum { HS_OUT, HS_GO, HS_ENTER, HS_IN, HS_LEAVE };
#define NSTR 7
// surprise events ("happenings") and their mini games; ids from HP_MASH on need the buttons
enum { HP_NONE, HP_UFO, HP_METEOR, HP_GHOST, HP_WHALE, HP_GLITCH, HP_PIZZA, HP_MASH, HP_HOLD, HP_DRAW, HP_STILL, HP_SIMON, HP_ROBOT, HP_SPACE, HP_COUNT };
enum { RS_IN, RS_IDLE, RS_TELE, RS_STRIKE, RS_STUN, RS_DEAD, RS_WON };
typedef struct {
    uint8_t id, ph, rs, last, pn, pat[4];
    bool ok, pin;
    float next, t, dur, a, b, c, hold, inv, punch, cool, flash, mu, mh, mv, ru, tmo, kb;
    int cnt, goal, hp, rhp, stars;
} hp_t;
static hp_t H;
static bool s_pa, s_pb;
static uint16_t s_tst_seen; // last Studio test command seen
static bool s_tst_init;
static char s_bn[16], s_bs[28];
static uint16_t s_bnc;
typedef struct { float u, h, vu, vh, life; } met_t;
static met_t s_met[6];
typedef struct { float x, y; bool on; } star_t;
static star_t s_star[6];
static float hp_interval(void) { // approximate seconds between surprises: often ~5 min, sometimes ~15 min, rarely ~60 min
    static const float base[3] = {300.0f, 900.0f, 3600.0f};
    return base[s_evc > 2 ? 1 : s_evc];
}
enum { DV_NONE, DV_SUIT, DV_FILL, DV_FULL, DV_DRAIN, DV_RETURN };
enum { TN_NONE, TN_IN, TN_GRAB, TN_PULL, TN_AWAY, TN_BACK, TN_PLACE, TN_OUT };
#define DV_FILL_S 7.0f   // seconds until the screen is full of water
#define DV_HOLD_S 60.0f  // seconds the water stays
#define DV_DRAIN_S 15.0f // seconds until it has drained again
typedef struct { float x, y, vx, vy, gx, gy, ph, sz; uint16_t col; bool on; } fish_t;
#define NFISH 14
static fish_t s_fish[NFISH];
#define BUILD_WAIT_S 120.0f // he starts building after this long in one orientation
static bstr_t s_str[NSTR];

void matos_matty_enter(void) {
    load_choices();
    s_tz = matos_weather_utc_offset_s();
    refresh_time();
    memset(&M, 0, sizeof(M));
    memset(s_part, 0, sizeof(s_part));
    memset(s_item, 0, sizeof(s_item));
    M.x = AX + AW * 0.5f;
    M.y = AY + AH * 0.5f;
    M.ux = 0; M.uy = -1;
    M.gx = 0; M.gy = 0.6f;
    M.sux = 0; M.suy = -1;
    M.ctp = M.cphi = M.phi; M.cphiv = 0;
    M.cta = M.cang = -1.5708f; M.cangv = 0;
    M.blink_next = 2.0f;
    M.act = 1.0f;
    M.ev_next = frand(10, 20);
    M.zgx = M.x;
    M.zgy = M.y;
    M.walk_goal = M.x;
    {
        matos_weather_state_t wxs;
        matos_weather_get_state(&wxs);
        s_wx_code = wxs.valid ? wxs.weather_code : -1;
    }
    M.say_next = frand(14, 30);
    M.save_next = 120.0f;
    M.hint_t = 7.0f;
    M.bolt_next = frand(4, 9);
    M.b_idx = -1;
    memset(s_str, 0, sizeof(s_str));
    memset(s_fish, 0, sizeof(s_fish));
    memset(&H, 0, sizeof(H));
    memset(s_met, 0, sizeof(s_met));
    memset(s_star, 0, sizeof(s_star));
    H.next = hp_interval() * frand(0.25f, 0.6f);
    s_tst_init = false;
    s_bn[0] = s_bs[0] = 0;
    M.time_next = 30.0f;
    M.walk_wait = 1.0f;
    s_menu = MN_NONE;
    s_menu_sel = 0;
    s_say_t = -1.0f;
    snd_stop();
    s_blip_idx = 0;
    s_fall_snd = false;
    s_lvl_up = false;

    bool back = false;
    s_gap_pending = !s_time_ok;
    s_pending_s = 0.0f;
    if (s_time_ok) back = apply_offline_gap(0.0f);
    // Greeting by situation
    if (back) say_pick(Q_BACK, NQ(Q_BACK), 1.8f);
    else if (s_save.hunger < 30) say_pick(Q_HUNGRY, NQ(Q_HUNGRY), 1.8f);
    else if (phase_now() == PH_NIGHT) say_pick(Q_NIGHT, NQ(Q_NIGHT), 1.8f);
    else if (phase_now() == PH_MORNING) say_pick(Q_MORNING, NQ(Q_MORNING), 1.8f);
    else say("Hello, human!", 1.6f);
    if (phase_now() == PH_NIGHT) M.asleep = false; // first look: awake, drowsy
    M.wake_t = 30.0f;
    if (!M.asleep) sfx(SFX_HELLO);
}

void matos_matty_leave(void) {
    s_menu = MN_NONE;
    snd_stop();
    save_now();
}

void matos_matty_pause(void) {
    if (s_spk_on || s_sq_h != s_sq_t) snd_stop();
}

const char *matos_matty_mood_label(void) {
    refresh_time();
    if (!s_loaded) return "NEW";
    if (phase_now() == PH_NIGHT) return "SLEEPING";
    if (s_save.hunger < 30) return "HUNGRY";
    if (s_save.joy < 30) return "BORED";
    if (s_save.joy > 75) return "HAPPY";
    return "CHILL";
}

// ---------------------------------------------------------------- simulation
static int pick_item_target(void) {
    int best = -1;
    float bd = 1e9f;
    for (int i = 0; i < NITEM; i++) {
        if (!s_item[i].on) continue;
        float dx = s_item[i].x - M.x, dy = s_item[i].y - M.y;
        float d = dx * dx + dy * dy;
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

// ---------------------------------------------------------------- building (plants + a house on the "floor")
static float site_p(int wall, float t) {
    bool h = (wall == W_B || wall == W_T);
    return h ? AX + 22.0f + t * (AW - 44.0f) : AY + 22.0f + t * (AH - 44.0f);
}

// p = position along the floor edge, h = height above the floor
static void bpt(int wall, float p, float h, int *x, int *y) {
    switch (wall) {
        case W_T: *x = (int)p; *y = AY + (int)h; break;
        case W_L: *x = AX + (int)h; *y = (int)p; break;
        case W_R: *x = AX + AW - 1 - (int)h; *y = (int)p; break;
        default: *x = (int)p; *y = AY + AH - 1 - (int)h; break;
    }
}

static void brect(int wall, float p0, float p1, float h0, float h1, uint16_t col) {
    int x0, y0, x1, y1;
    bpt(wall, p0, h0, &x0, &y0);
    bpt(wall, p1, h1, &x1, &y1);
    int lx = x0 < x1 ? x0 : x1, ly = y0 < y1 ? y0 : y1;
    gfx_fill_rect(lx, ly, abs(x1 - x0) + 1, abs(y1 - y0) + 1, col);
}

static void bcirc(int wall, float p, float h, float r, uint16_t col) {
    int x, y;
    bpt(wall, p, h, &x, &y);
    int ri = (int)(r + 0.5f);
    if (ri >= 1) gfx_fill_circle(x, y, ri, col);
}

static int str_free_slot(void) {
    for (int i = 0; i < NSTR; i++) if (s_str[i].kind == K_NONE) return i;
    return -1;
}

static int str_house(void) {
    for (int i = 0; i < NSTR; i++) if (s_str[i].kind == K_HOUSE) return i;
    return -1;
}

static int str_plants(void) {
    int n = 0;
    for (int i = 0; i < NSTR; i++) if (s_str[i].kind == K_TREE || s_str[i].kind == K_FLOWER) n++;
    return n;
}

// a free spot along the floor, as far as possible from everything already built
static float pick_site(bool house) {
    float best = 0.5f, bd = -9.0f;
    for (int tries = 0; tries < 10; tries++) {
        float t = frand(0.1f, 0.9f);
        float md = 9.0f;
        for (int i = 0; i < NSTR; i++) {
            if (!s_str[i].kind) continue;
            float d = fabsf(s_str[i].t - t);
            if (s_str[i].kind == K_HOUSE || house) d -= 0.14f; // the house needs room
            md = fminf(md, d);
        }
        if (md > bd) { bd = md; best = t; }
    }
    return best;
}

static int pick_task(void) {
    int h = str_house();
    bool house_open = h < 0 || s_str[h].age < 1.0f;
    if (house_open && (M.b_turbo > 0 || irand(100) < (h < 0 ? 35 : 55))) return TASK_HOUSE;
    if (str_plants() >= NSTR - 1) return house_open ? TASK_HOUSE : -1;
    return irand(100) < 60 ? TASK_TREE : TASK_FLOWER;
}

static void house_eject(void);

// everything is ruined: debris flies, and he cries for 30 seconds (only when there was something to lose)
static void build_ruin(void) {
    house_eject(); // an earthquake throws him out of the house
    M.hs_cr = 0;
    M.hs_want = false;
    bool any = false;
    bool house = false;
    for (int i = 0; i < NSTR; i++) {
        if (!s_str[i].kind) continue;
        if (s_str[i].kind == K_HOUSE && s_str[i].age < 0.02f) continue;
        any = true;
        if (s_str[i].kind == K_HOUSE) house = true;
        int x, y;
        bpt(M.b_wall, site_p(M.b_wall, s_str[i].t), 6.0f, &x, &y);
        if (s_str[i].kind == K_HOUSE) burst((float)x, (float)y, 5, P_CRUMB, gfx_rgb(214, 176, 126), 90);
        else burst((float)x, (float)y, 3, P_SPARK, gfx_rgb(90, 190, 90), 80);
    }
    if (any) {
        M.ruin_t = 0.9f;
        M.cry_t = 30.0f;
        M.cry_tick = 2.0f;
        M.act = 1.0f;
        M.sq = 0.4f;
        sfx(SFX_RUIN);
        add_stat(&s_save.joy, -15);
        if (house) say("My house!! Nooo!", 2.5f);
        else say_pick(Q_RUIN, NQ(Q_RUIN), 2.5f);
    } else {
        memset(s_str, 0, sizeof(s_str));
    }
    M.b_armed = false;
    M.b_fin = true;
    M.b_state = B_IDLE;
    M.working = false;
    M.still_t = 0.0f;
}

// on a lot of coffee he builds (and grows plants) many times faster
static float build_mult(void) { return M.caf >= 3 ? 16.0f : (M.b_turbo > 0 ? 40.0f : 1.0f); }

// wired: he smashes his own work again, gleefully, no crying; then he runs around for a bit before the next round
static void build_smash(void) {
    house_eject();
    M.hs_cr = 0;
    M.hs_want = false;
    bool any = false;
    for (int i = 0; i < NSTR; i++) {
        if (!s_str[i].kind) continue;
        if (s_str[i].kind == K_HOUSE && s_str[i].age < 0.02f) continue;
        any = true;
        int x, y;
        bpt(M.b_wall, site_p(M.b_wall, s_str[i].t), 6.0f, &x, &y);
        if (s_str[i].kind == K_HOUSE) burst((float)x, (float)y, 5, P_CRUMB, gfx_rgb(214, 176, 126), 90);
        else burst((float)x, (float)y, 3, P_SPARK, gfx_rgb(90, 190, 90), 80);
    }
    if (any) {
        M.ruin_t = 0.9f;
        M.act = 1.0f;
        M.sq = 0.4f;
        M.hop_cd = 0;
        sfx(SFX_RUIN);
        say_pick(Q_SMASH, NQ(Q_SMASH), 1.4f);
    } else {
        memset(s_str, 0, sizeof(s_str));
    }
    M.b_state = B_REST;
    M.working = false;
    M.b_t = frand(4.0f, 9.0f) * build_mult();
    M.b_smash_t = frand(180.0f, 240.0f);
}

// one frame of the work cycle: rest -> walk to the site -> work -> rest ...
static void build_step(float dt, float minx, float maxx, float miny, float maxy) {
    bool horiz = (M.b_wall == W_B || M.b_wall == W_T);
    float lo = horiz ? minx : miny, hi = horiz ? maxx : maxy;
    float along = horiz ? M.x : M.y;
    if (M.b_state == B_REST) {
        M.working = false;
        M.b_t -= dt;
        if (M.b_t > 0) return;
        int task = pick_task();
        if (task < 0) {
            if (M.caf >= 3) build_smash(); else { M.b_t = 120.0f; M.b_fin = true; }
            return;
        }
        M.b_task = (uint8_t)task;
        if (task == TASK_HOUSE) {
            int idx = str_house();
            if (idx < 0) {
                idx = str_free_slot();
                if (idx < 0) { M.b_t = 60.0f; return; }
                s_str[idx].kind = K_HOUSE;
                s_str[idx].t = pick_site(true);
                s_str[idx].age = 0.0f;
            }
            M.b_idx = (int8_t)idx;
            M.b_site = s_str[idx].t;
        } else {
            M.b_site = pick_site(false);
        }
        float p = site_p(M.b_wall, M.b_site);
        M.b_stand = clampf(p + (M.b_site < 0.5f ? 28.0f : -28.0f), lo, hi);
        M.b_state = B_WALK;
        return;
    }
    // walking to / working at the site: he keeps his goal there
    M.walk_wait = 5.0f;
    if (M.b_flat) { M.zgx = M.b_stand; M.zgy = maxy; } else { M.walk_goal = M.b_stand; }
    float err = fabsf(along - M.b_stand);
    if (M.b_state == B_WALK) {
        M.working = false;
        if (err < 5.0f) {
            M.b_state = B_WORK;
            M.b_t = M.b_task == TASK_HOUSE ? 26.0f : 18.0f;
            M.work_tick = 0.3f;
        }
        return;
    }
    if (err > 14.0f) { M.b_state = B_WALK; M.working = false; return; }
    M.working = true;
    M.b_t -= dt;
    M.work_tick -= dt / build_mult();
    if (M.work_tick <= 0) {
        M.work_tick = M.b_task == TASK_HOUSE ? 0.55f : 0.9f;
        M.sq = 0.22f;
        int x, y;
        bpt(M.b_wall, site_p(M.b_wall, M.b_site), 2.0f, &x, &y);
        burst((float)x, (float)y, 2, P_CRUMB, M.b_task == TASK_HOUSE ? gfx_rgb(214, 176, 126) : gfx_rgb(120, 84, 50), 35);
        if (irand(2) == 0) sfx(SFX_TOK);
    }
    if (M.b_task == TASK_HOUSE && M.b_idx >= 0) {
        bstr_t *h = &s_str[M.b_idx];
        float before = h->age;
        h->age = fminf(1.0f, h->age + 0.1f / 26.0f * dt); // the house visibly grows while he hammers
        if (before < 1.0f && h->age >= 1.0f) {
            if (M.caf >= 3) M.b_smash_t = fminf(M.b_smash_t, frand(25.0f, 45.0f)); // finished: it stands for a while, then he tears it down
            say("Home sweet home!", 2.0f);
            sfx(SFX_LEVEL);
            burst(M.x, M.y - 8, 6, P_HEART, gfx_rgb(255, 110, 150), 50);
            add_stat(&s_save.joy, 10);
            gain_xp(5);
            M.hs_cr = 0;
            M.hs_want = true; // he moves in for a while, 1..10 minutes from now
            M.hs_pend = M.b_turbo > 0 ? 3.0f : frand(60.0f, 600.0f);
        }
    }
    if (M.b_t <= 0) {
        if (M.b_task != TASK_HOUSE) {
            int slot = str_free_slot();
            if (slot >= 0) {
                s_str[slot].kind = M.b_task == TASK_TREE ? K_TREE : K_FLOWER;
                s_str[slot].t = M.b_site;
                s_str[slot].age = 0.0f;
            }
        }
        M.working = false;
        M.b_state = B_REST;
        M.b_t = frand(40.0f, 100.0f);
    }
}


// ---------------------------------------------------------------- the house: he goes in, the screen shows the inside
static void room_pt(float u, float h, int *x, int *y);

static float house_door_p(void) {
    int h = str_house();
    return site_p(M.b_wall, h >= 0 ? s_str[h].t : 0.5f);
}

static void house_place_out(void) { // in front of the door
    int x, y;
    bpt(M.b_wall, house_door_p(), MR, &x, &y);
    M.x = (float)x;
    M.y = (float)y;
    M.vx = M.vy = 0;
}

static void house_eject(void) { // the house is ruined: he is out at once
    if (M.hs == HS_OUT) return;
    bool in = M.hs == HS_IN || M.hs == HS_LEAVE;
    M.hs = HS_OUT;
    M.hs_f = 0;
    M.hs_act = 0;
    if (in) house_place_out();
}

#define HS_ACT_DIVE 100
#define HS_ACT_RANDOM 101
static void dive_start(void);
static void hp_start(int id);
static void hp_pick(void);

// Something big is coming up: he comes out first and then it starts on its own. false = he is not inside, go ahead.
static bool house_call_out(int act) {
    if (M.hs == HS_OUT) return false;
    if (M.hs == HS_GO) { M.hs = HS_OUT; return false; }
    M.hs_act = (uint8_t)act;
    if (M.hs == HS_IN) {
        M.hs = HS_LEAVE;
        M.hs_t = 0;
        say("Okay, I'm coming out!", 1.6f);
    }
    return true;
}

static void house_go(void) {
    M.hs = HS_GO;
    M.hs_t = 0;
    M.hs_dur = frand(300.0f, 1800.0f);
    M.hs_want = false;
    M.working = false;
    M.b_state = B_REST;
    M.b_t = 60.0f;
}

static void house_step(float dt, float minx, float maxx, float miny, float maxy, int fw, bool flat) {
    if (M.b_turbo > 0) M.b_turbo -= dt;
    if (M.hs_grace > 0) M.hs_grace -= dt;
    if (M.hs == HS_OUT) {
        if (M.hs_f > 0) M.hs_f = fmaxf(0.0f, M.hs_f - dt * 2.5f);
        if (M.hs_want) {
            int h = str_house();
            if (h < 0 || !M.b_armed) { M.hs_want = false; return; }
            M.hs_pend -= dt;
            if (M.hs_pend <= 0 && s_str[h].age >= 1.0f && M.caf < 3 && !M.asleep && M.cry_t <= 0 && H.id == HP_NONE && M.dv == DV_NONE &&
                s_menu == MN_NONE && !M.stuck && M.eat_t <= 0 && M.dizzy < 0.3f)
                house_go();
        }
        return;
    }
    M.hs_t += dt;
    const bool horiz = (M.b_wall == W_B || M.b_wall == W_T);
    if (M.hs == HS_IN || M.hs == HS_LEAVE) { // turning the stick is fine in there: the house turns with it
        float bl = sqrtf(M.bn[0] * M.bn[0] + M.bn[1] * M.bn[1] + M.bn[2] * M.bn[2]);
        if (bl > 0.1f) { M.gref[0] = M.bn[0] / bl; M.gref[1] = M.bn[1] / bl; M.gref[2] = M.bn[2] / bl; }
        M.b_flat = flat; // the world outside is built on the real floor
        M.b_wall = (uint8_t)(flat ? W_B : fw);
        M.dot_s = 1.0f;
    }
    switch (M.hs) {
        case HS_GO: {
            if (!M.b_armed || str_house() < 0 || M.caf >= 3) { M.hs = HS_OUT; break; }
            float stand = clampf(house_door_p(), horiz ? minx : miny, horiz ? maxx : maxy);
            M.walk_wait = 5.0f;
            if (M.b_flat) { M.zgx = stand; M.zgy = maxy; } else { M.walk_goal = stand; }
            if (fabsf((horiz ? M.x : M.y) - stand) < 6.0f || M.hs_t > 40.0f) { // at the door
                M.hs = HS_ENTER;
                M.hs_t = 0;
                sfx(SFX_TOK);
            }
            break;
        }
        case HS_ENTER:
            M.hs_f += dt * 2.5f;
            if (M.hs_f >= 1.0f) {
                M.hs_f = 1.0f;
                M.hs = HS_IN;
                M.hs_t = 0;
                M.hs_say = frand(12.0f, 30.0f);
                int x, y;
                room_pt(0.0f, MR, &x, &y);
                M.x = (float)x;
                M.y = (float)y;
                M.vx = M.vy = 0;
                M.act = 1.0f;
                if (!M.hs_act) say("Finally, some peace.", 2.0f);
            }
            break;
        case HS_IN: {
            if (M.hs_f > 0) M.hs_f = fmaxf(0.0f, M.hs_f - dt * 2.5f);
            if (M.hs_act || M.caf >= 3) { M.hs = HS_LEAVE; M.hs_t = 0; break; }
            // shaking cracks the walls: stop... shake again... 4th time it collapses
            if (M.hs_cd > 0) M.hs_cd -= dt;
            if (M.shake < 0.5f) {
                M.hs_shk = false;
            } else if (M.shake > 1.3f && !M.hs_shk && M.hs_cd <= 0) {
                M.hs_shk = true;
                M.hs_cd = 1.0f;
                M.hs_cr++;
                if (M.hs_cr >= 4) { build_ruin(); break; }
                static const char *const Q_STOP[] = {"Hey! Stop that!", "STOP! The walls!", "The house is cracking!!"};
                say(Q_STOP[M.hs_cr - 1], 2.0f);
                sfx(M.hs_cr == 1 ? SFX_OUCH : SFX_SCREAM);
                M.sq = 0.4f;
                M.act = 1.0f;
                burst(M.x, M.y - 10, 6, P_CRUMB, gfx_rgb(214, 190, 150), 70);
                break;
            }
            M.hs_say -= dt;
            if (M.hs_say <= 0) {
                M.hs_say = frand(25.0f, 60.0f);
                if (!M.asleep && !speaking() && s_menu == MN_NONE) say_pick(Q_HOME, NQ(Q_HOME), 2.0f);
            }
            if (M.hs_t >= M.hs_dur && !M.asleep && s_menu == MN_NONE && M.dv == DV_NONE && H.id == HP_NONE) {
                M.hs = HS_LEAVE;
                M.hs_t = 0;
            }
            break;
        }
        case HS_LEAVE:
            M.hs_f += dt * 2.5f;
            if (M.hs_f >= 1.0f) {
                M.hs_f = 1.0f;
                M.hs = HS_OUT;
                M.hs_grace = 1.5f; // gravity swings back to the real one: no ruin from that
                house_place_out();
                M.b_state = B_REST;
                M.b_t = frand(30.0f, 80.0f);
                M.act = 1.0f;
                int a = M.hs_act;
                M.hs_act = 0;
                if (a == HS_ACT_DIVE) dive_start();
                else if (a == HS_ACT_RANDOM) hp_pick();
                else if (a > 0) hp_start(a);
                else say("Back to work!", 1.8f);
            }
            break;
        default: break;
    }
}

// ---------------------------------------------------------------- diving: water fills the screen, fish, a tentacle
static float dv_h(float x, float y) { return x * M.ux + y * M.uy; } // height along "up"

static void dv_range(float *lo, float *hi) {
    float c0 = 0.0f, c1 = SW * M.ux, c2 = SH * M.uy, c3 = SW * M.ux + SH * M.uy;
    *lo = fminf(fminf(c0, c1), fminf(c2, c3));
    *hi = fmaxf(fmaxf(c0, c1), fmaxf(c2, c3));
}

static float dv_surface(void) { // height of the water surface along "up"
    float lo, hi;
    dv_range(&lo, &hi);
    return lo - 4.0f + M.dv_lvl * (hi - lo + 8.0f);
}

static void fish_spawn(void) {
    static const uint8_t pal[5][3] = {{255, 150, 60}, {255, 215, 70}, {90, 210, 200}, {255, 140, 170}, {130, 160, 255}};
    for (int i = 0; i < NFISH; i++) {
        fish_t *f = &s_fish[i];
        if (f->on) continue;
        float surf = dv_surface();
        bool right = irand(2) == 0;
        float x = right ? SW + 6.0f : -6.0f, y = frand(LID + 14, SH - 10);
        float over = dv_h(x, y) - (surf - 14.0f);
        if (over > 0) { x -= M.ux * over; y -= M.uy * over; }
        f->x = x;
        f->y = clampf(y, LID + 12.0f, SH - 8.0f);
        f->vx = right ? -frand(18, 30) : frand(18, 30);
        f->vy = 0;
        f->gx = SW * 0.5f; f->gy = f->y;
        f->ph = frand(0, 6.28f);
        f->sz = frand(3.0f, 5.5f);
        const uint8_t *c = pal[irand(5)];
        f->col = gfx_rgb(c[0], c[1], c[2]);
        f->on = true;
        return;
    }
}

static void fish_step(float dt) {
    float surf = dv_surface();
    for (int i = 0; i < NFISH; i++) {
        fish_t *f = &s_fish[i];
        if (!f->on) continue;
        if (M.dv_lvl < 0.12f) { // the water is gone: so are they
            burst(f->x, f->y, 2, P_BUBBLE, gfx_rgb(210, 238, 255), 25);
            f->on = false;
            continue;
        }
        float dx = f->gx - f->x, dy = f->gy - f->y, d = hypotf(dx, dy);
        if (d < 9.0f || frand(0, 1) < dt * 0.12f) {
            float gx = frand(8, SW - 8), gy = frand(LID + 14, SH - 8);
            float over = dv_h(gx, gy) - (surf - 18.0f);
            if (over > 0) { gx -= M.ux * over; gy -= M.uy * over; }
            f->gx = clampf(gx, 6.0f, SW - 6.0f);
            f->gy = clampf(gy, LID + 12.0f, SH - 6.0f);
            dx = f->gx - f->x; dy = f->gy - f->y; d = hypotf(dx, dy);
        }
        float sp = 20.0f + f->sz * 4.0f;
        if (d > 1.0f) {
            float k = fminf(1.0f, dt * 2.2f);
            f->vx += (dx / d * sp - f->vx) * k;
            f->vy += (dy / d * sp - f->vy) * k;
        }
        f->x += f->vx * dt;
        f->y += f->vy * dt;
        f->ph += dt * 9.0f;
        float over = dv_h(f->x, f->y) - (surf - 6.0f); // never above the surface
        if (over > 0) { f->x -= M.ux * over; f->y -= M.uy * over; }
    }
}

static void draw_fish(void) {
    for (int i = 0; i < NFISH; i++) {
        const fish_t *f = &s_fish[i];
        if (!f->on) continue;
        float sp = hypotf(f->vx, f->vy);
        float dx = sp > 1.0f ? f->vx / sp : 1.0f, dy = sp > 1.0f ? f->vy / sp : 0.0f;
        float px = -dy, py = dx, r = f->sz;
        float wag = sinf(f->ph) * r * 0.5f;
        int x = (int)f->x, y = (int)f->y;
        float bx = f->x - dx * r * 0.9f, by = f->y - dy * r * 0.9f; // rear of the body
        float tx = f->x - dx * r * 1.7f, ty = f->y - dy * r * 1.7f; // root of the tail
        float ex = tx - dx * r * 0.9f + px * wag, ey = ty - dy * r * 0.9f + py * wag;
        uint16_t dark = gfx_blend(f->col, 0, 90);
        gfx_line((int)tx, (int)ty, (int)(ex + px * r * 0.9f), (int)(ey + py * r * 0.9f), dark);
        gfx_line((int)tx, (int)ty, (int)(ex - px * r * 0.9f), (int)(ey - py * r * 0.9f), dark);
        gfx_line((int)(ex + px * r * 0.9f), (int)(ey + py * r * 0.9f), (int)(ex - px * r * 0.9f), (int)(ey - py * r * 0.9f), dark);
        gfx_fill_circle((int)bx, (int)by, (int)(r * 0.8f), f->col);
        gfx_fill_circle(x, y, (int)r, f->col);
        gfx_pixel((int)(f->x + dx * r * 0.45f - px * r * 0.35f), (int)(f->y + dy * r * 0.45f - py * r * 0.35f), gfx_rgb(255, 255, 255));
    }
}

// Water fills from the floor ("down" = where gravity points) up to the top. Per column (or per row when the stick lies
// on its side) one run below the wavy surface; a bright foam line and a lighter band under it.
static void draw_water(void) {
    if (M.dv_lvl < 0.002f) return;
    float lo, hi;
    dv_range(&lo, &hi);
    float h0 = dv_surface();
    const uint16_t foam = gfx_rgb(200, 232, 248), top = gfx_rgb(46, 128, 196), deep = gfx_rgb(24, 84, 152);
    float t = s_sim_t;
    bool cols = fabsf(M.uy) >= fabsf(M.ux);
    int n = cols ? SW : SH;
    for (int i = 0; i < n; i++) {
        float wv = 2.2f * sinf((float)i * 0.17f + t * 2.3f) + 1.4f * sinf((float)i * 0.33f - t * 1.7f);
        float h = h0 + wv;
        float edge; // screen coordinate of the surface along the sweep's other axis
        int a, b;
        if (cols) {
            edge = (h - (float)i * M.ux) / M.uy;
            if (M.uy < 0) { a = (int)ceilf(edge); b = SH; } else { a = 0; b = (int)edge; }
        } else {
            edge = (h - (float)i * M.uy) / M.ux;
            if (M.ux < 0) { a = (int)ceilf(edge); b = SW; } else { a = 0; b = (int)edge; }
        }
        int lim = cols ? SH : SW;
        if (a < 0) a = 0;
        if (b > lim) b = lim;
        if (b <= a) continue;
        bool surf_at_a = cols ? (M.uy < 0) : (M.ux < 0); // is the surface at the low end of the run?
        int len = b - a;
        int fo = len < 2 ? len : 2, tp = len < 16 ? len : 16;
        int top_at = surf_at_a ? a : b - tp, foam_at = surf_at_a ? a : b - fo;
        if (cols) {
            gfx_fill_rect(i, a, 1, len, deep);
            gfx_fill_rect(i, top_at, 1, tp, top);
            gfx_fill_rect(i, foam_at, 1, fo, foam);
        } else {
            gfx_fill_rect(a, i, len, 1, deep);
            gfx_fill_rect(top_at, i, tp, 1, top);
            gfx_fill_rect(foam_at, i, fo, 1, foam);
        }
    }
}

static void tn_edge(float fx, float fy, int side, float *ox, float *oy) { // screen edge along the room's horizontal
    float dx = -M.uy * (float)side, dy = M.ux * (float)side, t = 1e9f;
    if (dx > 0.01f) t = fminf(t, (SW + 16.0f - fx) / dx); else if (dx < -0.01f) t = fminf(t, (-16.0f - fx) / dx);
    if (dy > 0.01f) t = fminf(t, (SH + 16.0f - fy) / dy); else if (dy < -0.01f) t = fminf(t, (-16.0f - fy) / dy);
    *ox = fx + dx * t;
    *oy = fy + dy * t;
}

static void draw_tentacle(void) {
    if (M.tn == TN_NONE || M.tn == TN_AWAY) return;
    float dx = M.tn_tx - M.tn_bx, dy = M.tn_ty - M.tn_by, len = hypotf(dx, dy);
    if (len < 2.0f) return;
    float px = -dy / len, py = dx / len;
    const uint16_t body = gfx_rgb(142, 62, 196), dk = gfx_rgb(88, 30, 132), hi = gfx_rgb(188, 124, 234), cup = gfx_rgb(236, 204, 250);
    const int N = 18;
    float calm = 1.0f - M.tn_coil * 0.6f;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i <= N; i++) {
            float sN = (float)i / (float)N;
            float w = sinf(sN * 9.0f - s_sim_t * 5.0f) * (2.0f + 7.0f * sN) * calm;
            int x = (int)(M.tn_bx + dx * sN + px * w), y = (int)(M.tn_by + dy * sN + py * w);
            int r = (int)(6.5f - 4.0f * sN);
            if (pass == 0) {
                gfx_fill_circle(x, y, r + 1, dk);
            } else {
                gfx_fill_circle(x, y, r, body);
                if (r >= 3) gfx_fill_circle(x - (int)(px * 1.5f), y - (int)(py * 1.5f), r / 2, hi);
                if ((i & 1) && i > 2) gfx_pixel(x + (int)(px * (float)(r - 1)), y + (int)(py * (float)(r - 1)), cup);
            }
        }
    }
    if (M.tn_coil > 0.02f) { // wound around him
        int turns = (int)(10.0f * M.tn_coil);
        for (int pass = 0; pass < 2; pass++) {
            for (int k = 0; k < turns; k++) {
                float a = (float)k * 0.72f + s_sim_t * 1.6f;
                float rr = 12.5f + 1.2f * sinf((float)k) ;
                int x = (int)(M.tn_tx + cosf(a) * rr), y = (int)(M.tn_ty + sinf(a) * rr * 0.9f);
                int r = 4 - k / 5;
                if (pass == 0) gfx_fill_circle(x, y, r + 1, dk);
                else gfx_fill_circle(x, y, r, body);
            }
        }
    }
}

static void dive_end(bool taken) {
    M.dv = DV_NONE;
    M.tn = TN_NONE;
    M.dv_lvl = 0;
    M.dv_sub = 0;
    M.dv_gog = false;
    M.gone = false;
    memset(s_fish, 0, sizeof(s_fish));
    M.act = 1.0f;
    M.wake_t = 20.0f;
    if (taken) {
        add_stat(&s_save.joy, 2);
    } else {
        add_stat(&s_save.joy, 12);
        gain_xp(4);
        say("That was fun!", 2.0f);
        sfx(SFX_LEVEL);
        burst(M.x, M.y - 6, 6, P_HEART, gfx_rgb(255, 110, 150), 50);
    }
}

static void dive_start(void) {
    s_menu = MN_NONE;
    if (house_call_out(HS_ACT_DIVE)) return;
    if (M.dv != DV_NONE || M.alc >= ALC_MAX || M.stuck) return;
    M.ev = EV_NONE;
    M.asleep = false;
    M.nap_t = 0;
    M.dv = DV_SUIT;
    M.dv_t = 0;
    M.dv_lvl = 0;
    M.dv_sub = 0;
    M.dv_gog = true;
    M.dv_tent = irand(100) < 30;
    M.dv_say = frand(6.0f, 10.0f);
    M.tn = TN_NONE;
    M.gone = false;
    memset(s_fish, 0, sizeof(s_fish));
    M.act = 1.0f;
    M.sq = 0.4f;
    hop(130.0f);
    sfx(SFX_TRICK);
    say("Let's go diving!", 1.8f);
}

static void dive_step(float dt) {
    if (M.dv == DV_NONE) return;
    M.dv_t += dt;
    bool under = dv_h(M.x, M.y) <= dv_surface() - 5.0f;
    M.dv_sub += (((under && !M.gone) ? 1.0f : 0.0f) - M.dv_sub) * fminf(1.0f, dt * 4.0f);
    switch (M.dv) {
        case DV_SUIT:
            if (M.dv_t > 1.8f) {
                M.dv = DV_FILL;
                M.dv_t = 0;
                sfx(SFX_BLUB);
                say("Here comes the water!", 1.6f);
            }
            break;
        case DV_FILL: {
            float f = clampf(M.dv_t / DV_FILL_S, 0.0f, 1.0f);
            M.dv_lvl = f * f * (3.0f - 2.0f * f);
            if (irand(100) < 3) sfx(SFX_BLUB);
            if (f >= 1.0f) { M.dv = DV_FULL; M.dv_t = 0; M.fish_next = 0.5f; }
            break;
        }
        case DV_FULL:
            M.dv_lvl = 1.0f;
            if (M.dv_t >= DV_HOLD_S) { M.dv = DV_DRAIN; M.dv_t = 0; sfx(SFX_BLUB); }
            break;
        case DV_DRAIN: {
            float f = clampf(M.dv_t / DV_DRAIN_S, 0.0f, 1.0f);
            M.dv_lvl = 1.0f - f * f * (3.0f - 2.0f * f);
            if (f >= 1.0f) {
                M.dv_lvl = 0;
                if (M.gone) { // the tentacle brings him back
                    M.dv = DV_RETURN;
                    M.tn = TN_BACK;
                    M.tn_t = 0;
                    M.tn_side = irand(2) ? 1 : -1;
                    M.dv_gog = false;
                    // set him down on the floor in the middle
                    float tu = 1e9f;
                    if (fabsf(M.ux) > 0.01f) tu = fminf(tu, SW * 0.5f / fabsf(M.ux));
                    if (fabsf(M.uy) > 0.01f) tu = fminf(tu, SH * 0.5f / fabsf(M.uy));
                    M.tn_sx = clampf(SW * 0.5f - M.ux * (tu - MR - 3.0f), AX + MR, AX + AW - MR);
                    M.tn_sy = clampf(SH * 0.5f - M.uy * (tu - MR - 3.0f), AY + MR, AY + AH - MR);
                    tn_edge(M.tn_sx, M.tn_sy, M.tn_side, &M.tn_bx, &M.tn_by);
                    M.tn_tx = M.tn_bx;
                    M.tn_ty = M.tn_by;
                    M.tn_coil = 1.0f;
                    M.gone = false; // visible again, carried at the tip
                    M.x = M.tn_bx;
                    M.y = M.tn_by;
                } else {
                    dive_end(false);
                }
            }
            break;
        }
        default: break;
    }
    if (M.dv != DV_NONE && M.dv_lvl > 0.3f) { // more and more fish
        M.fish_next -= dt;
        int count = 0;
        for (int i = 0; i < NFISH; i++) if (s_fish[i].on) count++;
        int want = 2 + (int)(10.0f * clampf(M.dv_t / DV_HOLD_S, 0.0f, 1.0f));
        if (M.dv == DV_FULL && M.fish_next <= 0 && count < want) {
            fish_spawn();
            M.fish_next = frand(2.0f, 4.5f);
        }
        if (M.dv == DV_FILL && count < 2 && M.dv_lvl > 0.6f && M.fish_next <= 0) { fish_spawn(); M.fish_next = 1.0f; }
    }
    fish_step(dt);
    if (M.dv_sub > 0.5f && !M.gone && frand(0, 1) < dt * 2.5f) up_particle(P_BUBBLE, M.x + M.ux * 6, M.y + M.uy * 6, 26, 2.0f, gfx_rgb(210, 238, 255));
    if (M.dv == DV_FULL && M.tn == TN_NONE && !M.gone) { // a thought now and then
        M.dv_say -= dt;
        if (M.dv_say <= 0) {
            M.dv_say = frand(8.0f, 14.0f);
            if (!speaking()) say_pick(Q_DIVE, NQ(Q_DIVE), 1.8f);
        }
    }

    // ---- the tentacle: appears ~10 s after the water is full, grabs him, drags him out; brings him back when it's dry
    if (M.dv_tent && M.tn == TN_NONE && !M.gone && M.dv == DV_FULL && M.dv_t >= 10.0f) {
        M.dv_tent = false;
        M.tn = TN_IN;
        M.tn_t = 0;
        M.tn_side = irand(2) ? 1 : -1;
        tn_edge(M.x, M.y, M.tn_side, &M.tn_bx, &M.tn_by);
        M.tn_tx = M.tn_bx;
        M.tn_ty = M.tn_by;
        M.tn_coil = 0;
        sfx(SFX_BLUB);
    }
    switch (M.tn) {
        case TN_IN: {
            M.tn_t += dt;
            float f = clampf(M.tn_t / 1.2f, 0.0f, 1.0f);
            f = f * f * (3.0f - 2.0f * f);
            M.tn_tx = M.tn_bx + (M.x - M.tn_bx) * f;
            M.tn_ty = M.tn_by + (M.y - M.tn_by) * f;
            if (M.tn_t >= 1.2f) {
                M.tn = TN_GRAB;
                M.tn_t = 0;
                M.tn_sx = M.x;
                M.tn_sy = M.y;
                say("AAAAAAH!!", 2.0f);
                sfx(SFX_SCREAM);
            }
            break;
        }
        case TN_GRAB:
            M.tn_t += dt;
            M.tn_coil = clampf(M.tn_t / 0.5f, 0.0f, 1.0f);
            M.tn_tx = M.tn_sx;
            M.tn_ty = M.tn_sy;
            if (M.tn_t >= 0.9f) { M.tn = TN_PULL; M.tn_t = 0; }
            break;
        case TN_PULL: {
            M.tn_t += dt;
            float f = clampf(M.tn_t / 0.9f, 0.0f, 1.0f);
            f = f * f;
            M.tn_tx = M.tn_sx + (M.tn_bx - M.tn_sx) * f;
            M.tn_ty = M.tn_sy + (M.tn_by - M.tn_sy) * f;
            if (frand(0, 1) < dt * 18.0f) up_particle(P_BUBBLE, M.tn_tx, M.tn_ty, 20, 1.4f, gfx_rgb(210, 238, 255));
            if (M.tn_t >= 0.9f) {
                M.tn = TN_AWAY;
                M.gone = true;
                M.dv_gog = false;
            }
            break;
        }
        case TN_BACK: {
            M.tn_t += dt;
            float f = clampf(M.tn_t / 1.6f, 0.0f, 1.0f);
            f = 1.0f - (1.0f - f) * (1.0f - f);
            M.tn_tx = M.tn_bx + (M.tn_sx - M.tn_bx) * f;
            M.tn_ty = M.tn_by + (M.tn_sy - M.tn_by) * f;
            if (M.tn_t >= 1.6f) {
                M.tn = TN_PLACE;
                M.tn_t = 0;
                M.dizzy = 1.4f;
                M.sq = 0.35f;
                say("Blargh... never... again...", 2.6f);
                sfx(SFX_PLOP);
                sfx(SFX_DIZZY);
            }
            break;
        }
        case TN_PLACE:
            M.tn_t += dt;
            M.tn_coil = 1.0f - clampf(M.tn_t / 0.7f, 0.0f, 1.0f);
            if (M.tn_t >= 1.0f) { M.tn = TN_OUT; M.tn_t = 0; }
            break;
        case TN_OUT: {
            M.tn_t += dt;
            float f = clampf(M.tn_t / 1.0f, 0.0f, 1.0f);
            f = f * f;
            M.tn_tx = M.tn_sx + (M.tn_bx - M.tn_sx) * f;
            M.tn_ty = M.tn_sy + (M.tn_by - M.tn_sy) * f;
            if (M.tn_t >= 1.0f) { M.tn = TN_NONE; dive_end(true); }
            break;
        }
        default: break;
    }
}

// the tentacle carries him: his position follows its tip; while he is away he waits at the edge
static void dive_pin(void) {
    if (M.dv == DV_NONE) return;
    if (M.tn == TN_GRAB || M.tn == TN_PULL || M.tn == TN_BACK) {
        M.x = M.tn_tx;
        M.y = M.tn_ty;
        M.vx = M.vy = 0;
    } else if (M.tn == TN_PLACE) {
        M.x = M.tn_sx;
        M.y = M.tn_sy;
        M.vx = M.vy = 0;
    } else if (M.gone) {
        M.x = M.tn_bx;
        M.y = M.tn_by;
        M.vx = M.vy = 0;
    }
}

// ---------------------------------------------------------------- surprise events + mini games
// Room frame: u = sideways along the room's horizontal, h = height above the floor (follows gravity).
static float room_half(void) { // half width of the room along its horizontal
    float r = 1e9f, rx = -M.uy, ry = M.ux;
    if (fabsf(rx) > 0.01f) r = fminf(r, AW * 0.5f / fabsf(rx));
    if (fabsf(ry) > 0.01f) r = fminf(r, AH * 0.5f / fabsf(ry));
    return r;
}

static float room_top(void) { // height of the room along its vertical
    float tu = 1e9f;
    if (fabsf(M.ux) > 0.01f) tu = fminf(tu, AW * 0.5f / fabsf(M.ux));
    if (fabsf(M.uy) > 0.01f) tu = fminf(tu, AH * 0.5f / fabsf(M.uy));
    return 2.0f * tu;
}

static void room_pt(float u, float h, int *x, int *y) {
    float tu = 1e9f;
    if (fabsf(M.ux) > 0.01f) tu = fminf(tu, AW * 0.5f / fabsf(M.ux));
    if (fabsf(M.uy) > 0.01f) tu = fminf(tu, AH * 0.5f / fabsf(M.uy));
    float ox = AX + AW * 0.5f - M.ux * tu, oy = AY + AH * 0.5f - M.uy * tu;
    *x = (int)lroundf(ox - M.uy * u + M.ux * h);
    *y = (int)lroundf(oy + M.ux * u + M.uy * h);
}

static void hp_resched(void) { // the interval setting changed: never wait longer than the new interval
    float cap = hp_interval() * 1.2f;
    if (H.next > cap) H.next = cap;
}

static const struct { const char *title, *sub; uint16_t col; } HPI[HP_COUNT] = {
    [HP_NONE] = {"", "", 0},
    [HP_UFO] = {"UFO ALERT!", "Something is landing", 0x07FF},
    [HP_METEOR] = {"STAR SHOWER!", "Quick, make a wish!", 0xFFE0},
    [HP_GHOST] = {"SPOOKY!", "Lights are flickering", 0x8010},
    [HP_WHALE] = {"LOOK UP!", "A sky whale is passing", 0x041F},
    [HP_GLITCH] = {"SYSTEM ERROR", "Reality is buffering", 0xF800},
    [HP_PIZZA] = {"DELIVERY!", "A drone has a package", 0xFD20},
    [HP_MASH] = {"HEAVY ROCK!", "Mash M5 to push it!", 0xFD20},
    [HP_HOLD] = {"ROCKET!", "Hold M5 exactly 5 s", 0xF81F},
    [HP_DRAW] = {"SHOWDOWN!", "Press M5 on DRAW!", 0xFD20},
    [HP_STILL] = {"SHHH!", "Don't touch anything!", 0x07E0},
    [HP_SIMON] = {"ALIEN CODE!", "Copy the pattern", 0x07FF},
    [HP_ROBOT] = {"AI ROBOT!", "M5 punch / Side dodge", 0xF800},
    [HP_SPACE] = {"SPACE!", "Tilt & grab the stars", 0x781F},
};
static const char *const Q_ROBOT[] = {"As an AI, I can't lose", "Hallucinating a win...", "Rate limit? Never!", "404: mercy not found", "Calculating pain...", "I was trained on you"};
static const char *const Q_ROBOT_HIT[] = {"Ouch.exe stopped", "Unexpected input!", "Error: fist detected", "My warranty!"};

static void bn_set(const char *title, const char *sub) {
    snprintf(s_bn, sizeof(s_bn), "%s", title);
    snprintf(s_bs, sizeof(s_bs), "%s", sub);
}

// Start a surprise. alert = a random event: loud jingle and a longer announcement; user-started ones are quicker.
static void hp_begin(int id, bool alert) {
    float nxt = H.next;
    uint8_t last = (uint8_t)id;
    memset(&H, 0, sizeof(H));
    H.next = nxt;
    H.last = last;
    H.id = (uint8_t)id;
    H.dur = alert ? 3.2f : 1.4f;
    s_bnc = HPI[id].col;
    bn_set(HPI[id].title, HPI[id].sub);
    s_menu = MN_NONE;
    M.ev = EV_NONE;
    M.quiet_t = 0;
    M.act = 1.0f;
    M.sq = 0.4f;
    memset(s_met, 0, sizeof(s_met));
    if (id == HP_SPACE) { // tilting around must not ruin a house
        M.b_armed = false;
        M.working = false;
        M.b_state = B_IDLE;
        M.still_t = 0.0f;
    }
    if (alert) {
        s_loud = true;
        sfx(SFX_ALERT);
        s_loud = false;
    } else {
        sfx(SFX_SELECT);
    }
}

static void interact_wake(void);

static void hp_start(int id) { // from the Action menu
    s_menu = MN_NONE;
    if (house_call_out(id)) return;
    if (H.id != HP_NONE || M.dv != DV_NONE || M.stuck || M.alc >= ALC_MAX) return;
    interact_wake();
    hp_begin(id, false);
}

static void hp_end(void) {
    H.id = HP_NONE;
    H.pin = false;
    H.next = hp_interval() * frand(0.6f, 1.4f);
    s_bn[0] = s_bs[0] = 0;
    M.act = 1.0f;
    M.wake_t = 20.0f;
}

static void hp_result(bool ok, const char *title, const char *sub, int joy, int xp) {
    H.ph = 2;
    H.t = 0;
    H.dur = 3.2f;
    H.ok = ok;
    bn_set(title, sub);
    s_bnc = ok ? 0x07E0 : 0xF800;
    sfx(ok ? SFX_WIN : SFX_FAIL);
    add_stat(&s_save.joy, ok ? joy : -joy / 2);
    if (ok) gain_xp(xp);
    if (ok) burst(M.x, M.y - 8, 8, P_HEART, gfx_rgb(255, 110, 150), 70);
}

static bool hp_captures(void) { return H.id >= HP_MASH; }

static void hp_pick(void) {
    static const uint8_t w[HP_COUNT] = {0, 8, 8, 6, 6, 5, 5, 7, 7, 6, 6, 6, 7, 0};
    int total = 0;
    for (int i = 1; i < HP_COUNT; i++) total += (i == H.last ? 0 : w[i]);
    int r = irand(total > 0 ? total : 1);
    for (int i = 1; i < HP_COUNT; i++) {
        int wi = (i == H.last ? 0 : w[i]);
        if (r < wi) { hp_begin(i, true); return; }
        r -= wi;
    }
}

static void hp_run_init(void) { // the announcement is over: set the scene
    H.t = 0;
    M.quiet_t = 0;
    if (H.id < HP_MASH && H.id != HP_GLITCH) s_bn[0] = s_bs[0] = 0; // passive scenes: the banner only announces
    switch (H.id) {
        case HP_UFO: sfx(SFX_UFO); break;
        case HP_METEOR: H.a = 0.4f; break;
        case HP_GHOST: say("W-who's there?!", 2.0f); break;
        case HP_WHALE: H.cnt = irand(2) ? 1 : -1; sfx(SFX_WHALE); start_event(EV_WAVE); break;
        case HP_PIZZA: break;
        case HP_MASH: H.pin = true; H.goal = 30; H.dur = 10.0f; H.ru = -4.0f; H.mu = -34.0f; break;
        case HP_HOLD: H.pin = true; H.mu = -34.0f; H.dur = 13.0f; break;
        case HP_DRAW: H.pin = true; H.mu = -38.0f; H.a = frand(2.5f, 6.0f); H.dur = 14.0f; bn_set("WAIT...", "Steady..."); break;
        case HP_STILL: H.pin = true; H.mu = -34.0f; H.dur = 10.0f; M.sq = -0.2f; break;
        case HP_SIMON:
            H.pin = true; H.mu = 0.0f; H.pn = 4; H.dur = 22.0f; H.c = -1.0f;
            for (int i = 0; i < 4; i++) H.pat[i] = (uint8_t)irand(2);
            bn_set("WATCH...", "Remember the pads");
            break;
        case HP_ROBOT:
            H.pin = true; H.hp = 3; H.rhp = 6; H.rs = RS_IN; H.ru = room_half() + 40.0f; H.mu = -34.0f; H.dur = 75.0f; H.a = 0;
            bn_set("FIGHT!", "M5 punch / Side dodge");
            break;
        case HP_SPACE:
            H.dur = 70.0f;
            H.stars = 0;
            for (int i = 0; i < 6; i++) {
                s_star[i].x = frand(14, SW - 14);
                s_star[i].y = frand(LID + 50, SH - 50);
                s_star[i].on = true;
            }
            M.vx = M.vy = 0;
            say("Houston, we have Matty!", 2.0f);
            break;
        default: break;
    }
}

static void hp_step(float dt, const bsp_buttons_t *btn) {
    bool a_dn = btn->a_down && !s_pa, b_dn = btn->b_down && !s_pb;
    s_pa = btn->a_down;
    s_pb = btn->b_down;
    // Matty sinks into the floating pose in space
    float sub_t = (H.id == HP_SPACE && H.ph == 1) ? 1.0f : (M.dv == DV_NONE ? 0.0f : M.dv_sub);
    if (M.dv == DV_NONE) M.dv_sub += (sub_t - M.dv_sub) * fminf(1.0f, dt * 3.0f);
    if (H.id == HP_NONE) {
        bool free_now = !M.asleep && !M.stuck && M.dv == DV_NONE && M.hs == HS_OUT && s_menu == MN_NONE && M.cry_t <= 0 && M.tip_t <= 0 &&
                        M.dizzy < 0.3f && M.eat_t <= 0 && M.zd < 0.05f && M.drink_t <= 0 && M.alc < 3;
        if (free_now) {
            H.next -= dt;
            if (H.next <= 0) { hp_pick(); if (H.id == HP_NONE) H.next = 60.0f; }
        }
        return;
    }
    if (a_dn || b_dn) M.quiet_t = 0;
    H.t += dt;
    if (H.ph == 0) { // announcement
        if (H.t >= H.dur) { H.ph = 1; hp_run_init(); }
        return;
    }
    if (H.ph == 2) { // result
        if (H.t >= H.dur) hp_end();
        return;
    }
    const float tr = room_half();
    const float t = H.t;
    switch (H.id) {
        case HP_UFO: {
            float f = clampf(t / 4.0f, 0.0f, 1.0f);
            f = 1.0f - (1.0f - f) * (1.0f - f);
            H.a = (tr + 30.0f) + (-30.0f - (tr + 30.0f)) * f;
            if (t > 18.0f) H.a = -30.0f - (t - 18.0f) * (t - 18.0f) * 22.0f;
            H.b = 150.0f + 5.0f * sinf(t * 3.0f);
            H.c = clampf((t - 6.0f) / 10.0f, 0.0f, 1.0f) * 135.0f;
            if (t > 4.9f && H.cnt == 0) { H.cnt = 1; sfx(SFX_UFO); }
            if (t > 7.0f && H.cnt == 1) { H.cnt = 2; say("Moo?!", 1.6f); }
            if (t > 18.0f && H.cnt == 2) { H.cnt = 3; sfx(SFX_WHOOSH); say("Take me next time!", 2.0f); }
            if (t >= 25.0f) { add_stat(&s_save.joy, 3); hp_end(); }
            break;
        }
        case HP_METEOR: {
            H.a -= dt;
            if (H.a <= 0 && t < 20.0f) {
                H.a = frand(0.8f, 2.0f);
                for (int i = 0; i < 6; i++) {
                    if (s_met[i].life > 0) continue;
                    float dir = irand(2) ? 1.0f : -1.0f;
                    s_met[i].u = frand(-tr, tr);
                    s_met[i].h = 225.0f;
                    s_met[i].vu = dir * frand(60, 130);
                    s_met[i].vh = -frand(120, 190);
                    s_met[i].life = 2.2f;
                    sfx(SFX_WHOOSH);
                    break;
                }
            }
            for (int i = 0; i < 6; i++) {
                if (s_met[i].life <= 0) continue;
                s_met[i].life -= dt;
                s_met[i].u += s_met[i].vu * dt;
                s_met[i].h += s_met[i].vh * dt;
            }
            if (t > 21.0f && H.cnt == 0) { H.cnt = 1; say("Wish granted!", 2.0f); drop_item_of(IT_STAR); sfx(SFX_DING); }
            if (t >= 25.0f) { add_stat(&s_save.joy, 3); hp_end(); }
            break;
        }
        case HP_GHOST: {
            H.a = (tr + 26.0f) - clampf(t / 19.0f, 0.0f, 1.0f) * (2.0f * tr + 52.0f);
            H.b = 90.0f + 28.0f * sinf(t * 1.7f);
            M.sq = 0.06f * sinf(t * 38.0f);
            if (t > 9.5f && H.cnt == 0) { H.cnt = 1; bn_set("BOO!", "Behind you..."); M.ouch_t = 0.8f; sfx(SFX_SCREAM); say("EEEEK!", 1.6f); }
            if (t > 14.0f && H.cnt == 1) { H.cnt = 2; say("I'm... not scared...", 2.0f); }
            if (t >= 21.0f) { say("Phew...", 1.4f); add_stat(&s_save.joy, 2); hp_end(); }
            break;
        }
        case HP_WHALE: {
            float span = tr + 130.0f; // the whale is huge: it enters and leaves completely
            H.a = (float)(-H.cnt) * span + (float)H.cnt * clampf(t / 42.0f, 0.0f, 1.0f) * 2.0f * span;
            H.b = clampf(room_top() * 0.55f, 70.0f, 120.0f) + 8.0f * sinf(t * 0.6f);
            if (t > 18.0f && H.mv == 0) { H.mv = 1; sfx(SFX_WHALE); }
            if (fmodf(t, 2.5f) < dt) { int x, y; room_pt(H.a + 30.0f * (float)H.cnt, H.b + 46.0f, &x, &y); spawn(P_BUBBLE, (float)x, (float)y, M.ux * 30.0f, M.uy * 30.0f, 1.6f, gfx_rgb(210, 238, 255)); }
            if (t >= 46.0f) { add_stat(&s_save.joy, 3); hp_end(); }
            break;
        }
        case HP_GLITCH:
            if (fmodf(t, 0.2f) < dt) sfx(SFX_ZAP);
            if (t >= 7.0f) { say("Did you see that?!", 2.0f); hp_end(); }
            break;
        case HP_PIZZA:
            H.a = clampf(t / 3.0f, 0.0f, 1.0f);
            if (t > 4.0f && H.cnt == 0) { H.cnt = 1; say("Pizza time!", 1.6f); sfx(SFX_DING); }
            if (H.cnt >= 1 && H.cnt <= 3 && t > 4.0f + 1.4f * (float)H.cnt) { H.cnt++; drop_item_of(IT_COOKIE); }
            if (t >= 14.0f) { hp_end(); }
            break;
        case HP_MASH: {
            if (a_dn && H.cnt < H.goal) { H.cnt++; M.sq = 0.22f; sfx(SFX_TOK); }
            float p = (float)H.cnt / (float)H.goal;
            H.b += (p - H.b) * fminf(1.0f, dt * 8.0f);
            H.ru = -4.0f + H.b * (tr + 60.0f);
            H.mu = fminf(H.ru - 30.0f, -22.0f);
            if (H.cnt >= H.goal) { hp_result(true, "YOU DID IT!", "Treasure unlocked!", 12, 5); drop_item_of(IT_STAR); }
            else if (t >= H.dur) hp_result(false, "TOO WEAK...", "The rock won", 8, 0);
            else { char b[40]; snprintf(b, sizeof(b), "MASH! %d/%d", H.cnt, H.goal); bn_set(b, "Mash M5 to push it!"); }
            break;
        }
        case HP_HOLD: {
            if (a_dn && H.cnt == 0) { H.cnt = 1; H.hold = 0; sfx(SFX_BEEP); }
            if (H.cnt == 1) {
                H.hold += dt;
                if (fmodf(H.hold, 1.0f) < dt) sfx(SFX_TICK);
                char b[40];
                snprintf(b, sizeof(b), "HOLD %.1fs", H.hold);
                bn_set(b, "Release at exactly 5.0");
                if (!btn->a_down || H.hold > 7.0f) {
                    H.cnt = 2;
                    if (H.hold >= 4.5f && H.hold <= 5.5f) hp_result(true, "LIFT OFF!", "Perfect timing!", 14, 6);
                    else if (H.hold < 4.5f) { hp_result(false, "FIZZLE...", "Too early", 6, 0); H.rs = 1; }
                    else { hp_result(false, "KABOOM!", "Too late", 6, 0); H.rs = 2; sfx(SFX_BOOM); M.ouch_t = 1.0f; }
                }
            } else if (H.cnt == 0 && t >= H.dur) hp_result(false, "ABORTED", "Nobody pressed", 4, 0);
            break;
        }
        case HP_DRAW: {
            if (H.cnt == 0) {
                if (a_dn) { H.cnt = 2; hp_result(false, "TOO EARLY!", "He shot first", 6, 0); }
                else if (t >= H.a) { H.cnt = 1; H.b = 0; bn_set("DRAW!!!", "NOW!"); s_bnc = 0xF800; sfx(SFX_BEEP); sfx(SFX_BEEP); }
            } else if (H.cnt == 1) {
                H.b += dt;
                if (a_dn) {
                    H.cnt = 2;
                    char b[40];
                    snprintf(b, sizeof(b), "%d ms - fast!", (int)(H.b * 1000.0f));
                    hp_result(true, "YOU WIN!", b, 14, 6);
                    sfx(SFX_BOOM);
                } else if (H.b > 0.8f) { H.cnt = 2; hp_result(false, "TOO SLOW!", "He shot first", 6, 0); }
            }
            break;
        }
        case HP_STILL: {
            int left = (int)(H.dur - t) + 1;
            char b[40];
            snprintf(b, sizeof(b), "SHHH! %d", left);
            bn_set(b, "Don't touch anything!");
            if (fmodf(t, 1.4f) < dt) up_particle(P_Z, M.x + 40, M.y - 10, 14, 2.2f, gfx_rgb(200, 215, 255));
            if (a_dn || b_dn) { H.cnt = 1; hp_result(false, "RAAAAH!", "You woke the giant", 8, 0); sfx(SFX_SCREAM); M.ouch_t = 1.2f; hop(180.0f); }
            else if (t >= H.dur) { hp_result(true, "PHEW!", "Giant sleeps on", 10, 4); drop_item_of(IT_STAR); }
            break;
        }
        case HP_SIMON: {
            if (H.cnt == 0) { // show the pattern: each pad lights for 0.55 s, gap 0.3 s
                int i = (int)(H.b / 0.85f);
                float ph = H.b - (float)i * 0.85f;
                float prev = H.b;
                H.b += dt;
                if (i < 4) {
                    H.c = ph < 0.55f ? (float)H.pat[i] : -1.0f;
                    if (ph < dt || (prev == 0.0f && i == 0)) sfx(H.pat[i] ? SFX_ROBOT : SFX_DING);
                } else { H.cnt = 1; H.goal = 0; H.c = -1.0f; H.b = 0; bn_set("YOUR TURN!", "M5 = pink  Side = cyan"); sfx(SFX_BEEP); }
            } else if (H.cnt == 1) {
                H.b += dt;
                int v = a_dn ? 0 : (b_dn ? 1 : -1);
                if (v >= 0) {
                    H.c = (float)v;
                    H.tmo = 0.25f;
                    sfx(v ? SFX_ROBOT : SFX_DING);
                    if (H.pat[H.goal] != v) { H.cnt = 2; hp_result(false, "WRONG!", "The aliens laugh", 6, 0); }
                    else if (++H.goal >= 4) { H.cnt = 2; hp_result(true, "CODE CRACKED!", "Aliens are impressed", 14, 6); }
                } else if (H.tmo > 0) { H.tmo -= dt; if (H.tmo <= 0) H.c = -1.0f; }
                if (H.cnt == 1 && H.b > 12.0f) { H.cnt = 2; hp_result(false, "TIME'S UP", "Too slow", 4, 0); }
            }
            break;
        }
        case HP_ROBOT: {
            if (H.inv > 0) H.inv -= dt;
            if (H.cool > 0) H.cool -= dt;
            if (H.punch > 0) H.punch -= dt;
            if (H.flash > 0) H.flash -= dt;
            if (H.tmo > 0) { H.tmo -= dt; if (H.tmo <= 0 && H.rs != RS_DEAD && H.rs != RS_WON) bn_set("FIGHT!", "M5 punch / Side dodge"); }
            H.mv -= 520.0f * dt; // hop physics for the dodge
            H.mh += H.mv * dt;
            if (H.mh < 0) { H.mh = 0; H.mv = 0; }
            H.kb *= 1.0f - fminf(1.0f, dt * 6.0f);
            float lunge = H.punch > 0 ? 22.0f * sinf(3.14159f * (1.0f - H.punch / 0.2f)) : 0.0f;
            H.mu = -34.0f - H.kb + lunge;
            if (H.rs != RS_DEAD && H.rs != RS_WON && H.rs != RS_IN) {
                if (b_dn) { H.inv = 0.6f; H.mv = 150.0f; sfx(SFX_WHOOSH); }
                if (a_dn && H.cool <= 0) {
                    H.cool = 0.28f;
                    H.punch = 0.2f;
                    if (H.rs == RS_IDLE || H.rs == RS_TELE || H.rs == RS_STUN) {
                        H.rhp -= H.rs == RS_STUN ? 2 : 1;
                        H.flash = 0.18f;
                        sfx(SFX_PUNCH);
                        { int x, y; room_pt(H.ru - 8.0f, 30.0f, &x, &y); burst((float)x, (float)y, 5, P_SPARK, gfx_rgb(255, 230, 120), 90); }
                        bn_set("FIGHT!", Q_ROBOT_HIT[irand(4)]);
                        H.tmo = 1.2f;
                        if (H.rhp <= 0) { H.rs = RS_DEAD; H.a = 0; sfx(SFX_BOOM); say("Take that, AI!", 2.0f); }
                    } else {
                        sfx(SFX_TICK);
                    }
                }
            }
            H.a += dt;
            switch (H.rs) {
                case RS_IN:
                    H.ru = (tr + 40.0f) + (34.0f - (tr + 40.0f)) * clampf(H.a / 1.8f, 0.0f, 1.0f);
                    if (fmodf(H.a, 0.4f) < dt) sfx(SFX_ROBOT);
                    if (H.a >= 1.8f) { H.rs = RS_IDLE; H.a = 0; H.b = frand(0.8f, 1.5f); bn_set("FIGHT!", Q_ROBOT[irand(6)]); H.tmo = 1.8f; }
                    break;
                case RS_IDLE:
                    if (H.a >= H.b) { H.rs = RS_TELE; H.a = 0; sfx(SFX_ROBOT); }
                    break;
                case RS_TELE:
                    if (H.a >= clampf(0.5f + 0.12f * (float)H.rhp, 0.55f, 1.2f)) {
                        H.rs = RS_STRIKE; H.a = 0;
                        if (H.inv > 0) { bn_set("NICE DODGE!", "Robot is stunned!"); H.tmo = 1.5f; say("Too slow, bot!", 1.2f); }
                        else {
                            H.hp--;
                            H.kb = 22.0f;
                            H.flash = 0.18f;
                            M.ouch_t = 0.7f;
                            sfx(SFX_PUNCH);
                            sfx(SFX_OUCH);
                            if (H.hp <= 0) { H.rs = RS_WON; H.a = 0; }
                        }
                    }
                    break;
                case RS_STRIKE:
                    if (H.a >= 0.3f) {
                        if (H.inv > 0) { H.rs = RS_STUN; H.a = 0; } else { H.rs = RS_IDLE; H.a = 0; H.b = frand(0.7f, 1.4f); }
                    }
                    break;
                case RS_STUN:
                    if (H.a >= 1.8f) { H.rs = RS_IDLE; H.a = 0; H.b = frand(0.6f, 1.2f); }
                    break;
                case RS_DEAD:
                    if (fmodf(H.a, 0.12f) < dt && H.a < 1.6f) { int x, y; room_pt(H.ru + frand(-6, 6), frand(8, 34), &x, &y); burst((float)x, (float)y, 3, P_SPARK, gfx_rgb(255, 190, 60), 80); }
                    if (H.a >= 2.5f) { hp_result(true, "YOU WIN!", "ERR 404: dignity", 18, 10); H.mu = -34.0f; }
                    break;
                case RS_WON:
                    if (H.a >= 0.8f && H.ph == 1) { hp_result(false, "K.O.!", "As an AI, I win.", 10, 0); M.dizzy = 1.0f; }
                    break;
                default: break;
            }
            if (H.ph == 1 && t >= H.dur) hp_result(false, "DRAW", "Robot needs an update", 4, 0);
            break;
        }
        case HP_SPACE: {
            int got = 0;
            for (int i = 0; i < 6; i++) if (!s_star[i].on) got++;
            H.stars = got;
            if (a_dn) { // jetpack puff toward the nearest star
                float bd = 1e9f, tx = M.x, ty = M.y - 40.0f;
                for (int i = 0; i < 6; i++) {
                    if (!s_star[i].on) continue;
                    float d = hypotf(s_star[i].x - M.x, s_star[i].y - M.y);
                    if (d < bd) { bd = d; tx = s_star[i].x; ty = s_star[i].y; }
                }
                float dx = tx - M.x, dy = ty - M.y, dl = fmaxf(hypotf(dx, dy), 1.0f);
                M.vx += dx / dl * 130.0f;
                M.vy += dy / dl * 130.0f;
                H.punch = 0.3f;
                sfx(SFX_WHOOSH);
            }
            if (H.punch > 0) H.punch -= dt;
            if (b_dn) { M.trick_t = 0.9f; sfx(SFX_TRICK); }
            for (int i = 0; i < 6; i++) {
                if (!s_star[i].on) continue;
                if (hypotf(s_star[i].x - M.x, s_star[i].y - M.y) < 17.0f) {
                    s_star[i].on = false;
                    sfx(SFX_DING);
                    burst(s_star[i].x, s_star[i].y, 6, P_STAR, gfx_rgb(255, 230, 90), 80);
                    if (!speaking()) say("Got one!", 0.8f);
                }
            }
            if (fmodf(t, 17.0f) < dt && t > 10.0f) { say("Hello, aliens!", 1.6f); sfx(SFX_UFO); }
            char b[40];
            snprintf(b, sizeof(b), "Stars %d/6   %ds left", got, (int)(H.dur - t));
            bn_set("SPACE!", b);
            if (got >= 6) { hp_result(true, "ALL STARS!", "Mission complete", 12 + 6, 8); say("One small step!", 2.0f); }
            else if (t >= H.dur) { hp_result(got >= 3, "BACK TO EARTH", "Landing...", 8, 3 + got); }
            break;
        }
        default: hp_end(); break;
    }
}

// pinned scenes: his place in the room is set by the mini game
static void hp_pin(void) {
    if (H.id == HP_NONE || !H.pin) return;
    int x, y;
    room_pt(H.mu, MR + H.mh, &x, &y);
    M.x = (float)x;
    M.y = (float)y;
    M.vx = M.vy = 0;
}

// Studio test buttons (Companion → Matty): 1..13 an event, 20 dive, 21 build super fast, 22 go into the house, 23 come out, 30 random event

static void matty_test_run(int cmd) {
    if (M.dv != DV_NONE || M.stuck) return;
    interact_wake();
    s_menu = MN_NONE;
    if (cmd >= HP_UFO && cmd <= HP_SPACE) {
        if (house_call_out(cmd)) return;
        if (H.id != HP_NONE) hp_end();
        hp_begin(cmd, true);
    } else if (cmd == 30) {
        if (house_call_out(HS_ACT_RANDOM)) return;
        if (H.id != HP_NONE) hp_end();
        hp_pick();
    } else if (cmd == 20) {
        dive_start();
    } else if (cmd == 21) { // house and trees within seconds
        if (M.hs != HS_OUT || H.id != HP_NONE) return;
        memset(s_str, 0, sizeof(s_str));
        M.b_armed = false;
        M.b_state = B_IDLE;
        M.working = false;
        M.hs_want = false;
        M.hs_cr = 0;
        M.cry_t = 0;
        M.ruin_t = 0;
        M.b_fin = false;
        M.b_turbo = 60.0f;
        say("Building time!", 1.6f);
    } else if (cmd == 22) {
        int h = str_house();
        if (M.hs != HS_OUT || H.id != HP_NONE) return;
        if (h < 0 || s_str[h].age < 1.0f || !M.b_armed) { say("No house yet!", 1.6f); return; }
        house_go();
    } else if (cmd == 23) {
        if (M.hs == HS_OUT) say("I'm not inside.", 1.4f);
        else house_call_out(0);
    }
}

static void boop(void) {
    M.sq = 0.45f;
    if (!M.flat) M.vx += frand(-60, 60);
    hop(90.0f);
    burst(M.x, M.y - 6, 5, P_HEART, gfx_rgb(255, 110, 150), 40);
    add_stat(&s_save.joy, 2);
    gain_xp(1);
    sfx(SFX_BOOP);
    if (irand(3) == 0) say("Hehe, that tickles!", 1.2f);
}

static void do_drink(int kind) {
    s_menu = MN_NONE;
    if (M.alc >= ALC_MAX || M.stuck) return;
    if (kind == 0) {
        if (M.caf >= CAF_MAX) { say("No more! I can't!", 1.4f); return; }
        static const char *const l[CAF_MAX] = {"Mmm, coffee!", "Jitter jitter!", "WOOOOO!!!", "I CAN SEE SOUNDS!!!"};
        M.caf++;
        M.caf_t = 120.0f;
        say(l[M.caf - 1], 1.4f);
        sfx(SFX_SLURP);
        sfx(SFX_ZING);
        burst(M.x, M.y - 8, 6, P_SPARK, gfx_rgb(255, 190, 80), 70);
    } else {
        static const char *const l[ALC_MAX] = {"Cheers!", "Hic! Whoa...", "Ish... fine... hic", "I... zzz..."};
        M.alc++;
        M.alc_t = 60.0f;
        if (M.alc == 3) M.tip_next = frand(3.0f, 6.0f);
        say(l[M.alc - 1], 1.4f);
        sfx(SFX_SLURP);
        for (int i = 0; i < 4; i++) up_particle(P_BUBBLE, M.x + frand(-6, 6), M.y + frand(-4, 4), 28, 1.6f, gfx_rgb(255, 214, 110));
    }
    M.drink_kind = (uint8_t)kind;
    M.drink_t = 1.3f;
    M.asleep = false;
    M.nap_t = 0;
    M.wake_t = 40.0f;
    M.act = 1.0f;
}

static void do_feed(int row) {
    if (row >= 4) { do_drink(row - 4); return; } // Coffee / Beer
    s_menu = MN_NONE;
    static const int type[4] = {-3, IT_COOKIE, IT_STAR, IT_SHROOM};
    drop_item_of(type[row]);
    sfx(SFX_TOSS);
}

static void do_play(int row) {
    switch (row) {
        case 0: start_event(EV_DISCO); break;
        case 1: start_event(EV_SING); break;
        case 2:
            drop_item_of(IT_BALL);
            M.act = 1.0f;
            M.happy_t = 3.0f;
            sfx(SFX_TOSS);
            say("Let's play!", 1.2f);
            break;
        case 3:
            M.trick_t = 0.9f;
            hop(230.0f);
            gain_xp(1);
            sfx(SFX_TRICK);
            say("Ta-da!", 1.0f);
            break;
        case 4: boop(); break;
        case 5: dive_start(); break;
        case 6: hp_start(HP_ROBOT); break;
        case 7: hp_start(HP_SPACE); break;
        default: break;
    }
    s_menu = MN_NONE;
}

static void do_action(int a) { // top level
    switch (a) {
        case 0: s_menu = MN_FEED; s_menu_sel = 0; return;
        case 1: s_menu = MN_PLAY; s_menu_sel = 0; return;
        case 2: // sleeps until something wakes him: food, a shake or any button
            if (M.alc < ALC_MAX) { M.nap_t = 36000.0f; M.asleep = true; sfx(SFX_YAWN); }
            break;
        case 3: M.stat_t = 5.0f; break;
        default: break;
    }
    s_menu = MN_NONE;
}

static void do_setting(int row) {
    switch (row) {
        case 0:
            s_snd = (uint8_t)((s_snd + 1) % 4);
            sfx(SFX_SELECT); // preview at the new level (silent when Off)
            break;
        case 1: s_hat = (uint8_t)((s_hat + 1) % 7); break;
        case 2: s_col = (uint8_t)((s_col + 1) % 7); break;
        case 3: s_itm = (uint8_t)((s_itm + 1) % 5); break;
        case 4:
            s_tmc = (uint8_t)((s_tmc + 1) % 5);
            M.wake_t = 0; // lets him settle into the new time of day
            break;
        case 5: s_wxc = (uint8_t)((s_wxc + 1) % 7); break;
        case 6: s_evc = (uint8_t)((s_evc + 1) % 3); hp_resched(); break;
        default: return;
    }
    persist_choices();
}

static void interact_wake(void) {
    if (M.alc >= ALC_MAX) return; // passed out: nothing wakes him
    if (M.asleep) {
        M.asleep = false;
        M.nap_t = 0;
        M.ouch_t = 0;
        sfx(SFX_WAKE);
        say("...huh? I'm up!", 1.2f);
    }
    M.wake_t = 40.0f;
}

bool matos_matty_step(const bsp_imu_data_t *imu, const bsp_buttons_t *btn, float dt) {
    if (dt < 0.001f) dt = 0.001f;
    if (dt > 0.08f) dt = 0.08f;
    s_sim_t += dt;
    M.anim += dt * (1.0f + 0.4f * (float)M.caf);

    M.cfg_t -= dt;
    if (M.cfg_t <= 0) {   // settings changed from outside (Companion / Studio) apply within two seconds, also while he is open
        M.cfg_t = 2.0f;
        uint8_t cv[7];
        matos_config_get_matty(cv);
        if (cv[0] <= 6 && cv[1] <= 6 && cv[2] <= 4 && cv[3] <= 3 && cv[4] <= 4 && cv[5] <= 6 && cv[6] <= 2 &&
            (cv[0] != s_hat || cv[1] != s_col || cv[2] != s_itm || cv[3] != s_snd || cv[4] != s_tmc || cv[5] != s_wxc || cv[6] != s_evc)) {
            if (cv[4] != s_tmc) M.wake_t = 0;
            s_hat = cv[0]; s_col = cv[1]; s_itm = cv[2]; s_snd = cv[3]; s_tmc = cv[4]; s_wxc = cv[5];
            if (cv[6] != s_evc) { s_evc = cv[6]; hp_resched(); }
        }
    }

    {   // Studio test button: a new command value (cmd + 256 * counter); the one from before he was opened is ignored
        uint16_t tv = matos_config_matty_test();
        if (!s_tst_init) { s_tst_seen = tv; s_tst_init = true; }
        else if (tv != s_tst_seen) { s_tst_seen = tv; matty_test_run(tv & 255); }
    }

    // ---- buttons
    bool exit_req = false;
    if (s_menu != MN_NONE) {
        int cnt = s_menu == MN_SETTINGS ? SET_COUNT : (s_menu == MN_FEED ? FEED_COUNT : (s_menu == MN_PLAY ? PLAY_COUNT : ACT_COUNT));
        if (btn->a_short_press) { s_menu_sel = (s_menu_sel + 1) % cnt; sfx(SFX_TICK); }
        if (btn->b_short_press) { s_menu_sel = (s_menu_sel + cnt - 1) % cnt; sfx(SFX_TICK); }
        if (btn->a_long_press) {
            if (s_menu == MN_SETTINGS) {
                do_setting(s_menu_sel);
            } else if (s_menu == MN_FEED) {
                interact_wake();
                do_feed(s_menu_sel);
            } else if (s_menu == MN_PLAY) {
                interact_wake();
                do_play(s_menu_sel);
            } else {
                do_action(s_menu_sel);
            }
        }
        if (btn->b_long_press) {
            if (s_menu == MN_FEED || s_menu == MN_PLAY) { s_menu_sel = s_menu == MN_FEED ? 0 : 1; s_menu = MN_ACTIONS; } else s_menu = MN_NONE;
            sfx(SFX_TICK);
        }
    } else {
        if (btn->a_short_press) {
            if (M.stuck) {
                say("Can't reach! Flip me!", 1.5f);
            } else if (M.dv != DV_NONE) {
                if (!M.gone) say("Not now, I'm diving!", 1.2f);
            } else if (hp_captures()) {
                // the mini game owns M5
            } else {
                interact_wake();
                drop_item();
                sfx(SFX_TOSS);
            }
        }
        if (btn->a_long_press && M.dv == DV_NONE && !hp_captures()) {
            s_menu = MN_ACTIONS;
            s_menu_sel = 0;
            sfx(SFX_TICK);
        }
        if (btn->b_short_press && !hp_captures()) {
            s_menu = MN_SETTINGS;
            s_menu_sel = 0;
            sfx(SFX_TICK);
        }
        if (btn->b_long_press) exit_req = true;
    }

    if (btn->a_short_press || btn->a_long_press || btn->b_short_press || btn->b_long_press) { M.act = 1.0f; M.quiet_t = 0.0f; }

    // ---- IMU -> gravity / shake
    float ax = 0.0f, ay = 0.6f, total = 1.0f, gyro = 0.0f;
    if (imu && imu->ok) {
        ax = clampf(-imu->ay_g, -3.0f, 3.0f);
        ay = clampf(-imu->ax_g, -3.0f, 3.0f);
        total = imu->total_g;
        gyro = fabsf(imu->gx_dps) + fabsf(imu->gy_dps) + fabsf(imu->gz_dps);
    }
    const bool inh_g = M.hs == HS_IN || M.hs == HS_LEAVE;
    const float rax = ax, ray = ay; // the real gravity; the house itself is static: inside, "down" is the bottom of the screen
    if (inh_g) { ax = 0.0f; ay = 1.0f; }
    float k = fminf(1.0f, dt * 8.0f);
    M.gx += (ax - M.gx) * k;
    M.gy += (ay - M.gy) * k;
    float gmag = hypotf(M.gx, M.gy);
    if (M.flat) { if (gmag > 0.4f) M.flat = false; } else if (gmag < 0.3f) M.flat = true;
    {   // Sky: pitch of the screen above the horizon (0 = upright, 90 = flat). It comes from the out-of-plane
        // gravity component, which is calm when the stick stands upright (an in-plane magnitude would jitter there).
        // The sky only follows while the stick is held calmly: turning or shaking it by hand adds accelerometer noise.
        bool calm = gyro < 50.0f && fabsf(total - 1.0f) < 0.1f;
        if (calm) {
            M.azs += (((imu && imu->ok) ? imu->az_g : 0.0f) - M.azs) * fminf(1.0f, dt * 3.0f);
            float sphi = clampf(fabsf(M.azs) / fmaxf(total, 0.5f), 0.0f, 1.0f);
            M.phi += (asinf(sphi) * 57.2958f - M.phi) * fminf(1.0f, dt * 3.0f);
            if (gmag > 0.35f) { // in-plane "up" for the sky: slow, and frozen while the stick lies flat
                float kx = fminf(1.0f, dt * 2.5f);
                M.sux += (-M.gx / gmag - M.sux) * kx;
                M.suy += (-M.gy / gmag - M.suy) * kx;
                float sn = hypotf(M.sux, M.suy);
                if (sn > 0.01f) { M.sux /= sn; M.suy /= sn; }
            }
        }
    }
    {   // Clouds: the sky target first drifts through a slow delay, then a soft spring lets them swing after it
        float cdt = fminf(dt, 0.05f);
        float kd = fminf(1.0f, cdt / 1.6f);
        float ta = atan2f(M.suy, M.sux);
        float da = ta - M.cta;
        while (da > 3.14159f) da -= 6.28318f;
        while (da < -3.14159f) da += 6.28318f;
        M.cta += da * kd;
        M.ctp += (M.phi - M.ctp) * kd;
        const float w2 = 2.0f, zeta = 0.45f; // spring: w^2 and damping ratio
        float ea = M.cta - M.cang;
        while (ea > 3.14159f) ea -= 6.28318f;
        while (ea < -3.14159f) ea += 6.28318f;
        M.cangv += (ea * w2 * w2 - 2.0f * zeta * w2 * M.cangv) * cdt;
        M.cang += M.cangv * cdt;
        M.cphiv += ((M.ctp - M.cphi) * w2 * w2 - 2.0f * zeta * w2 * M.cphiv) * cdt;
        M.cphi += M.cphiv * cdt;
    }
    float tx = 0, ty = -1;
    if (gmag > 0.25f) { tx = -M.gx / gmag; ty = -M.gy / gmag; }
    float ku = fminf(1.0f, dt * 7.0f);
    M.ux += (tx - M.ux) * ku;
    M.uy += (ty - M.uy) * ku;
    float un = hypotf(M.ux, M.uy);
    if (un > 0.01f) { M.ux /= un; M.uy /= un; } else { M.ux = 0; M.uy = -1; }
    if (inh_g) { M.ux = 0.0f; M.uy = -1.0f; }

    float se = fabsf(total - 1.0f) * 1.8f + gyro / 700.0f;
    M.shake += (se - M.shake) * fminf(1.0f, dt * 10.0f);
    if (M.shake > 0.5f) M.act = 1.0f;
    M.spin += (gyro - M.spin) * fminf(1.0f, dt * 6.0f);
    if (M.spin > 260.0f) M.act = 1.0f;
    if (M.shake > 0.3f || M.spin > 40.0f) M.quiet_t = 0.0f; else M.quiet_t += dt;
    M.act = fmaxf(0.0f, M.act - dt / 60.0f);
    if (imu && imu->ok && total < 0.35f) M.fall_t += dt; else M.fall_t = fmaxf(0.0f, M.fall_t - dt * 3.0f);
    if (M.shake > 1.1f || M.spin > 260.0f) {
        float prev = M.dizzy;
        float rate = (M.shake > 1.1f ? (M.shake - 1.1f) * 1.1f : 0.0f) + (M.spin > 260.0f ? (M.spin - 260.0f) / 500.0f : 0.0f);
        M.dizzy += rate * dt;
        if (M.dizzy > 1.4f) M.dizzy = 1.4f;
        if (prev < 0.5f && M.dizzy >= 0.5f) {
            sfx(SFX_DIZZY);
            if (!speaking()) say_pick(Q_DIZZY, NQ(Q_DIZZY), 1.6f);
        }
        if (M.asleep) interact_wake();
    } else if (M.shake > 0.35f) {
        M.happy_t = 0.6f;
        if (M.asleep && M.shake > 0.8f) interact_wake();
        if (s_save.joy < 100) {
            static float acc = 0;
            acc += dt * 2.0f;
            if (acc >= 1.0f) { acc = 0; add_stat(&s_save.joy, 1); }
        }
    }
    if (M.shake < 0.6f && M.spin < 200.0f) M.dizzy = fmaxf(0.0f, M.dizzy - dt * 0.18f);
    if (M.fall_t > 0.15f && !s_fall_snd) {
        s_fall_snd = true;
        sfx(SFX_FALL);
    } else if (M.fall_t <= 0.0f) {
        s_fall_snd = false;
    }
    if (M.fall_t > 0.15f && !speaking() && irand(40) == 0) say_pick(Q_FALL, NQ(Q_FALL), 0.8f);
    if (s_thud_cd > 0) s_thud_cd -= dt;

    // ---- sleep logic
    phase_t ph = phase_now();
    if (M.nap_t > 0) {
        M.nap_t -= dt;
        if (M.nap_t <= 0) { M.asleep = false; M.wake_t = 20.0f; }
    } else {
        if (M.wake_t > 0) M.wake_t -= dt;
        // at night he builds first (stick standing steadily, or already building) and goes to sleep afterwards
        bool build_first = (!M.b_fin && (M.b_armed || M.still_t > 0.0f) && M.cry_t <= 0) || M.dv != DV_NONE || H.id != HP_NONE || M.hs == HS_GO || M.hs == HS_ENTER;
        if (!M.asleep && !M.stuck && ph == PH_NIGHT && M.wake_t <= 0 && M.dizzy < 0.2f && !build_first) { M.asleep = true; sfx(SFX_YAWN); }
        if (M.asleep && ph != PH_NIGHT) M.asleep = false;
    }
    // ---- drinks wear off one level per minute; at the top alcohol level he passes out
    if (M.drink_t > 0) M.drink_t -= dt;
    if (M.caf > 0) {
        M.act = 1.0f;
        M.caf_t -= dt;
        if (M.caf_t <= 0) {
            M.caf--;
            M.caf_t = 120.0f;
            say(M.caf == 0 ? "Crash... so sleepy." : "Calming down...", 1.6f);
        }
    }
    if (M.alc > 0) {
        M.alc_t -= dt;
        if (M.alc_t <= 0) {
            M.alc--;
            M.alc_t = 60.0f;
            if (M.alc == ALC_MAX - 1) {
                M.passed = false;
                M.asleep = false;
                M.dizzy = fmaxf(M.dizzy, 0.6f);
                M.wake_t = 20.0f;
                sfx(SFX_WAKE);
                say("Ugh... my head.", 1.8f);
            } else if (M.alc == 0) {
                say("Sober again. Mostly.", 1.6f);
            }
        }
    }
    if (M.alc >= ALC_MAX && M.drink_t <= 0) {
        M.nap_t = 0;
        M.ev = EV_NONE;
        if (!M.passed) { M.passed = true; sfx(SFX_YAWN); }
        M.asleep = true;
    }
    if (M.tip_t > 0) M.tip_t -= dt;
    if (M.alc == 3 && M.tip_t <= 0 && !M.asleep && !M.stuck && M.drink_t <= 0) { // drunk: now and then he topples over
        M.tip_next -= dt;
        if (M.tip_next <= 0) {
            M.tip_next = frand(6.0f, 12.0f);
            M.tip_t = 1.8f;
            M.sq = 0.4f;
            sfx(SFX_THUD);
            say("Whoops!", 1.0f);
        }
    }
    {
        float lie_t = (M.passed || M.tip_t > 0.4f) ? 1.0f : 0.0f; // lying down, or toppled over until he gets up again
        M.lie += (lie_t - M.lie) * fminf(1.0f, dt * 6.0f);
    }

    // ---- tilting the screen face down: he drifts toward the glass. A slight tilt past vertical brings him a little
    // closer, a full flip brings him quickly all the way, pressed flat against the screen.
    {
        float az = (imu && imu->ok) ? imu->az_g / fmaxf(total, 0.5f) : 1.0f; // screen up = +1 (the emulator model and the roll formula agree)
        float zt = inh_g ? 0.0f : clampf((-az - 0.34f) / 0.585f, 0.0f, 1.0f); // starts at ~20 degrees past vertical, fully pressed at ~68 degrees
        float zr = zt > M.zd ? 0.6f + 9.0f * zt : 3.0f;
        M.zd += (zt - M.zd) * fminf(1.0f, zr * dt);
        if (M.zd < 0.12f) M.zd_say = false;
        if (!M.stuck) {
            if (M.zd > 0.4f && !M.zd_say) {
                M.zd_say = true;
                if (!speaking() && !M.asleep) say("Whoa, getting close!", 1.4f);
            }
            if (M.zd > 0.96f) {
                M.stuck = true;
                M.stuck_t = 0;
                M.asleep = false;
                M.nap_t = 0;
                M.ev = EV_NONE;
                M.dizzy = 0;
                M.x = SW * 0.5f;
                M.y = SH * 0.5f;
                M.vx = M.vy = 0;
                M.act = 1.0f;
                s_menu = MN_NONE;
                burst(M.x, M.y, 8, P_PUFF, gfx_rgb(220, 230, 245), 90);
                sfx(SFX_SPLAT);
                say(Q_STUCK[0], 3.0f);
                M.say_next = 7.0f;
            }
        } else {
            M.stuck_t += dt;
            if (M.zd < 0.7f) {
                M.stuck = false;
                M.sq = -0.3f;
                M.wake_t = 20.0f;
                sfx(SFX_RELIEF);
                say("Phew! Thank you!", 1.8f);
            }
        }
    }

    bool dizzy = M.dizzy > 0.3f;
    bool busy_eat = M.eat_t > 0 || M.drink_t > 0;
    bool can_walk = !M.asleep && !dizzy && !busy_eat && !M.stuck && M.tip_t <= 0 && M.cry_t <= 0;

    // ---- forces
    float fax = ax, fay = ay;
    if (M.flat) { // lying on its back: tiny tilts must not make him slide
        fax = fabsf(ax) > 0.12f ? ax - (ax > 0 ? 0.12f : -0.12f) : 0.0f;
        fay = fabsf(ay) > 0.12f ? ay - (ay > 0 ? 0.12f : -0.12f) : 0.0f;
    }
    dive_step(dt);
    hp_step(dt, btn);
    const bool space = H.id == HP_SPACE && H.ph == 1; // zero-g: the tilt only nudges him, the jetpack steers
    const float gscale = space ? 0.18f : 1.0f - M.dv_sub; // no gravity under water: he floats and swims
    M.vx += fax * G_PX * dt * gscale;
    M.vy += fay * G_PX * dt * gscale;
    if (dizzy) {
        M.vx += frand(-1, 1) * 260.0f * M.dizzy * dt;
        M.vy += frand(-1, 1) * 260.0f * M.dizzy * dt;
    }

    float minx = AX + MR, maxx = AX + AW - MR, maxy = AY + AH - MR;
    float miny = AY + MR + 8.0f * clampf(-M.uy, 0.0f, 1.0f); // upright: leave room for ears and hat under the lid

    // floor wall from smoothed gravity
    wall_t fw = W_NONE;
    bool on_floor = false;
    if (!M.flat) {
        if (fabsf(M.gx) > fabsf(M.gy)) fw = M.gx > 0 ? W_R : W_L;
        else fw = M.gy > 0 ? W_B : W_T;
        float dist = fw == W_R ? maxx - M.x : fw == W_L ? M.x - minx : fw == W_B ? maxy - M.y : M.y - miny;
        on_floor = dist < 2.5f;
    }

    int tgt = pick_item_target();
    item_t *ti = tgt >= 0 ? &s_item[tgt] : NULL;
    if (M.hop_cd > 0) M.hop_cd -= dt;

    bool falling = M.fall_t > 0.1f;

    // ---- building: when the stick stays in one orientation (portrait / landscape / flat) for two minutes he starts to
    // plant things and build a house, all very slowly. Light wobbling is fine; turning or tilting the stick to another
    // orientation (or shaking it hard) ruins it and he cries for 30 seconds.
    {
        bool bimu = imu && imu->ok;
        float nx = 0.0f, ny = 0.0f, nz = 1.0f;
        if (bimu) {
            float tn = fmaxf(total, 0.5f);
            nx = imu->ax_g / tn;
            ny = imu->ay_g / tn;
            nz = imu->az_g / tn;
        }
        float kb = fminf(1.0f, dt * 6.0f);
        if (M.bn[0] == 0.0f && M.bn[1] == 0.0f && M.bn[2] == 0.0f) { M.bn[0] = nx; M.bn[1] = ny; M.bn[2] = nz; }
        M.bn[0] += (nx - M.bn[0]) * kb;
        M.bn[1] += (ny - M.bn[1]) * kb;
        M.bn[2] += (nz - M.bn[2]) * kb;
        float bl = sqrtf(M.bn[0] * M.bn[0] + M.bn[1] * M.bn[1] + M.bn[2] * M.bn[2]);
        float bx = bl > 0.1f ? M.bn[0] / bl : 0.0f, by = bl > 0.1f ? M.bn[1] / bl : 0.0f, bz = bl > 0.1f ? M.bn[2] / bl : 1.0f;
        if (M.ruin_t > 0) {
            M.ruin_t -= dt;
            if (M.ruin_t <= 0) memset(s_str, 0, sizeof(s_str));
        }
        if (M.cry_t > 0) {
            M.cry_t -= dt;
            M.cry_tick -= dt;
            if (M.cry_tick <= 0) {
                M.cry_tick = frand(4.0f, 7.0f);
                sfx(SFX_SOB);
                if (!speaking()) say("*sob*", 1.2f);
            }
            if (M.cry_t <= 0) say("Okay... I'll try again.", 1.8f);
        }
        bool calm_ok = bimu && H.id == HP_NONE && M.hs == HS_OUT && !M.asleep && M.cry_t <= 0 && M.ruin_t <= 0 && s_menu == MN_NONE && !M.stuck && M.zd < 0.05f &&
                       M.dv == DV_NONE && M.drink_t <= 0 && (M.caf == 0 || M.caf >= 3) && M.alc == 0 && M.dizzy < 0.3f && M.eat_t <= 0 && !falling;
        bool wired = M.caf >= 3; // lots of coffee: builds right away, super fast, and smashes it all again
        if (!M.b_armed) {
            bool axis = M.flat || fmaxf(fabsf(M.gx), fabsf(M.gy)) > 0.93f * gmag; // the floor is one of the screen edges
            float d = bx * M.gref[0] + by * M.gref[1] + bz * M.gref[2];
            bool arm = false;
            if (wired) {
                arm = calm_ok && axis;
                if (arm) { M.gref[0] = bx; M.gref[1] = by; M.gref[2] = bz; }
            } else if (!bimu || !axis || d < 0.9f) { // another orientation: start counting again from here
                M.gref[0] = bx; M.gref[1] = by; M.gref[2] = bz;
                M.still_t = 0.0f;
            } else if (calm_ok) {
                M.still_t += dt;
                arm = M.still_t >= BUILD_WAIT_S;
            }
            if (!arm && M.b_turbo > 0 && calm_ok) { // test: no waiting
                M.gref[0] = bx; M.gref[1] = by; M.gref[2] = bz;
                arm = true;
            }
            if (arm) {
                M.b_armed = true;
                M.b_flat = M.flat;
                M.b_wall = (uint8_t)(M.flat ? W_B : fw);
                M.dot_s = 1.0f;
                M.b_state = B_REST;
                M.b_t = wired ? frand(0.3f, 1.0f) * build_mult() : frand(2.0f, 6.0f);
                M.b_smash_t = frand(180.0f, 240.0f);
            }
        } else {
            M.dot_s = bimu ? bx * M.gref[0] + by * M.gref[1] + bz * M.gref[2] : 1.0f;
            const bool in_house = M.hs == HS_IN || M.hs == HS_LEAVE || M.hs_grace > 0; // in there, turning is fine and shaking only cracks the walls
            if (!in_house && (M.dot_s < 0.9f || M.spin > 300.0f || M.shake > 1.3f || M.flat != M.b_flat)) {
                if (wired) { // too hyper to be sad: he smashes it himself and starts over in the new orientation
                    build_smash();
                    M.b_armed = false;
                } else {
                    build_ruin();
                }
            } else {
                float bm = build_mult();
                for (int i = 0; i < NSTR; i++) {
                    if (s_str[i].kind == K_TREE || s_str[i].kind == K_FLOWER) s_str[i].age += dt * bm; // growing
                }
                if (calm_ok) {
                    if (wired) {
                        M.b_smash_t -= dt;
                        if (M.b_smash_t <= 0) build_smash();
                    }
                    build_step(dt * bm, minx, maxx, miny, maxy);
                } else {
                    M.working = false;
                }
            }
        }
    }
    {
        const bool rflat = hypotf(rax, ray) < 0.3f;
        const int rfw = rflat ? W_B : (fabsf(rax) > fabsf(ray) ? (rax > 0 ? W_R : W_L) : (ray > 0 ? W_B : W_T));
        house_step(dt, minx, maxx, miny, maxy, rfw, rflat);
    }
    if (M.slip_t > 0) M.slip_t -= dt;
    const bool swim = M.dv_sub > 0.4f && !M.gone && M.tn <= TN_IN;
    if (space) {
        // floating in space: nothing but the tilt and the jetpack moves him
    } else if (swim) { // under water: swims slowly to ever new spots below the surface
        M.walk_wait -= dt;
        float gdx = M.zgx - M.x, gdy = M.zgy - M.y, gd = hypotf(gdx, gdy);
        if (gd < 8.0f || M.walk_wait <= 0) {
            float gx = frand(minx, maxx), gy = frand(miny, maxy);
            float over = dv_h(gx, gy) - (dv_surface() - 16.0f);
            if (over > 0) { gx -= M.ux * over; gy -= M.uy * over; }
            M.zgx = clampf(gx, minx, maxx);
            M.zgy = clampf(gy, miny, maxy);
            M.walk_wait = frand(2.5f, 6.0f);
        }
        float sp = fminf(gd * 1.5f, 38.0f), vdx = 0, vdy = 0;
        if (gd > 1.0f) { vdx = gdx / gd * sp; vdy = gdy / gd * sp; }
        float am = 90.0f * dt;
        M.vx += clampf(vdx - M.vx, -am, am);
        M.vy += clampf(vdy - M.vy, -am, am);
    } else if (can_walk && !falling && M.flat && M.slip_t <= 0) {
        // lying on its back: strolls around the whole screen
        bool seeking = ti != NULL;
        float gx = seeking ? ti->x : M.zgx, gy = seeking ? ti->y : M.zgy;
        float dx = gx - M.x, dy = gy - M.y, d = hypotf(dx, dy);
        float spd = fminf(M.caf >= 4 ? 340.0f : 260.0f, (seeking ? calm_lerp(35.0f, 80.0f) : calm_lerp(7.0f, 22.0f) + 0.05f * (float)s_save.joy) * caf_boost());
        float vdx = 0, vdy = 0;
        if (d > 4.0f) {
            float sp = fminf(spd, d * 2.0f);
            vdx = dx / d * sp;
            vdy = dy / d * sp;
        } else if (!seeking) {
            M.walk_wait -= dt;
            if (M.walk_wait <= 0) {
                M.zgx = frand(minx, maxx);
                M.zgy = frand(miny, maxy);
                M.walk_wait = frand(1.5f, 5.0f) * calm_lerp(2.0f, 1.0f) / caf_boost();
            }
        }
        if (M.alc > 0) { // drunk: weaves sideways while strolling
            float vm0 = hypotf(vdx, vdy);
            if (vm0 > 1.0f) {
                float wv = sinf(M.anim * (1.4f + 0.3f * (float)M.alc)) * (8.0f + 10.0f * (float)M.alc);
                float ox = vdx, oy = vdy;
                vdx += -oy / vm0 * wv;
                vdy += ox / vm0 * wv;
            }
        }
        {   // slightly tilted: climbing uphill is slow and hard, and he may slip back down
            float sl = hypotf(M.gx, M.gy);
            float vm = hypotf(vdx, vdy);
            if (sl > 0.12f && vm > 1.0f) {
                float ugx = -M.gx / sl, ugy = -M.gy / sl;
                float upk = (vdx * ugx + vdy * ugy) / vm; // 1 = straight uphill
                if (upk > 0.2f) {
                    float hard = clampf((sl - 0.1f) / 0.3f, 0.0f, 1.0f);
                    float f = 1.0f - 0.75f * hard * upk;
                    vdx *= f;
                    vdy *= f;
                    if (!speaking() && frand(0, 1) < dt * hard * upk * 0.12f) say_pick(Q_CLIMB, NQ(Q_CLIMB), 1.8f);
                    if (frand(0, 1) < dt * hard * upk * 0.5f) {
                        M.slip_t = 1.2f;
                        M.vx -= ugx * 70.0f;
                        M.vy -= ugy * 70.0f;
                        M.sq = 0.3f;
                        sfx(SFX_SLIP);
                        say_pick(Q_SLIP, NQ(Q_SLIP), 1.0f);
                    }
                }
            }
        }
        float am = calm_lerp(100.0f, 300.0f) * caf_boost() * dt;
        M.vx += clampf(vdx - M.vx, -am, am);
        M.vy += clampf(vdy - M.vy, -am, am);
        if (hypotf(vdx, vdy) > 5.0f) M.sq = 0.06f * sinf(M.anim * 11.0f) + M.sq * 0.5f;
    } else if (can_walk && !falling && on_floor) {
        bool horiz = (fw == W_B || fw == W_T);
        float p = horiz ? M.x : M.y;
        float lo = horiz ? minx : miny, hi = horiz ? maxx : maxy;
        float *vt = horiz ? &M.vx : &M.vy;
        float goal = M.walk_goal;
        bool seeking = ti != NULL;
        if (seeking) goal = horiz ? ti->x : ti->y;
        float err = goal - p;
        float spd = fminf(M.caf >= 4 ? 340.0f : 260.0f, (seeking ? calm_lerp(45.0f, 95.0f) : calm_lerp(8.0f, 28.0f) + 0.08f * (float)s_save.joy) * caf_boost());
        float vdes = 0;
        if (fabsf(err) > 3.0f) {
            vdes = clampf(err * 2.5f, -spd, spd);
        } else if (!seeking) {
            M.walk_wait -= dt;
            if (M.walk_wait <= 0) {
                M.walk_goal = frand(lo, hi);
                M.walk_wait = frand(1.5f, 5.0f) * calm_lerp(2.0f, 1.0f) / caf_boost();
            }
        }
        if (M.alc > 0) { // drunk: sways, staggers and loses the straight line
            float a = (float)M.alc;
            vdes = vdes * (1.0f - 0.12f * a) + sinf(M.anim * (1.2f + 0.3f * a)) * (6.0f + 12.0f * a);
            if (frand(0, 1) < dt * 0.25f * a) *vt += frand(-1, 1) * (50.0f + 30.0f * a);
        }
        float acc_max = calm_lerp(110.0f, 380.0f) * caf_boost() * dt;
        float dv = clampf(vdes - *vt, -acc_max, acc_max);
        *vt += dv;
        if (fabsf(vdes) > 5.0f) M.sq = 0.06f * sinf(M.anim * 13.0f) + M.sq * 0.5f;
        if (seeking) {
            float h = (ti->x - M.x) * M.ux + (ti->y - M.y) * M.uy;
            if (h > 24.0f && fabsf(err) < 36.0f && M.hop_cd <= 0) {
                float v0 = sqrtf(2.0f * G_PX * gmag * (h + 8.0f));
                v0 = fminf(v0, 380.0f);
                M.vx += M.ux * v0;
                M.vy += M.uy * v0;
                M.hop_cd = 0.9f;
                if (irand(2) == 0) sfx(SFX_HOP);
            }
        } else if (M.hop_cd <= 0 && !M.working && !(M.caf >= 3 && M.b_armed && M.b_state >= B_WALK) &&
                   frand(0, 1) < dt * (calm_lerp(0.015f, 0.12f) + 0.3f * (float)(M.caf * M.caf) * (M.caf >= 3 ? 3.0f : 1.0f))) {
            float v0 = fminf(300.0f, frand(90, 150) * (1.0f + 0.5f * (float)M.caf));
            M.hop_cd = frand(2.0f, 5.0f) * calm_lerp(2.5f, 1.0f) / (1.0f + 2.0f * (float)M.caf + (M.caf >= 3 ? 6.0f : 0.0f));
            if (M.caf >= 3) { // wired: bounces from the floor to the ceiling and off the walls, nonstop
                float hi = M.caf >= 4 ? 560.0f : 480.0f;
                v0 = frand(hi - 170.0f, hi);
                float kick = frand(-200.0f, 200.0f);
                M.vx += -M.uy * kick;
                M.vy += M.ux * kick;
                M.hop_cd = frand(0.02f, 0.18f);
                M.sq = 0.3f;
            }
            M.vx += M.ux * v0;
            M.vy += M.uy * v0;
            if (irand(M.caf >= 3 ? 2 : 4) == 0) sfx(SFX_HOP);
        }
    }

    if (M.stuck) { // glued to the glass in the middle
        M.vx = M.vy = 0;
        M.x = SW * 0.5f;
        M.y = SH * 0.5f;
    }

    // drag / friction
    float drag = on_floor ? 2.6f : 0.55f;
    if (M.flat && !falling) drag = 3.0f;
    if (M.dv_sub > 0.3f) drag = 1.6f;
    if (space) drag = 0.4f;
    float dfac = 1.0f / (1.0f + drag * dt);
    M.vx *= dfac;
    M.vy *= dfac;

    // integrate + walls
    M.x += M.vx * dt;
    M.y += M.vy * dt;
    float imp = 0;
    const float rest = M.caf >= 3 ? 0.88f : REST; // wired: bounces like a rubber ball
    if (M.x < minx) { M.x = minx; if (M.vx < 0) { imp = fmaxf(imp, -M.vx); M.vx = -M.vx * rest; if (fabsf(M.vx) < 25) M.vx = 0; } }
    if (M.x > maxx) { M.x = maxx; if (M.vx > 0) { imp = fmaxf(imp, M.vx); M.vx = -M.vx * rest; if (fabsf(M.vx) < 25) M.vx = 0; } }
    if (M.y < miny) { M.y = miny; if (M.vy < 0) { imp = fmaxf(imp, -M.vy); M.vy = -M.vy * rest; if (fabsf(M.vy) < 25) M.vy = 0; } }
    if (M.y > maxy) { M.y = maxy; if (M.vy > 0) { imp = fmaxf(imp, M.vy); M.vy = -M.vy * rest; if (fabsf(M.vy) < 25) M.vy = 0; } }
    if (M.caf >= 3 && imp > 220.0f) imp = 220.0f; // too wired to feel it: no ouch, no dizziness from bouncing
    dive_pin();
    hp_pin();
    if (imp > 70.0f) {
        M.sq = fminf(0.5f, imp / 650.0f);
        M.sq_v = 0;
        if (imp > 220.0f) burst(M.x, M.y, 4, P_PUFF, gfx_rgb(220, 230, 245), 30);
        if (imp > 220.0f && s_thud_cd <= 0) {
            sfx(imp > 360.0f ? SFX_OUCH : SFX_THUD);
            s_thud_cd = 0.4f;
        }
        if (imp > 360.0f) { // a long fall hurts and he complains about it
            M.dizzy = fminf(1.4f, M.dizzy + (imp > 560.0f ? 0.5f : 0.2f));
            M.ouch_t = imp > 560.0f ? 1.6f : 0.9f;
            if (imp > 560.0f) burst(M.x, M.y - 6, 5, P_STAR, gfx_rgb(255, 230, 90), 70);
            say_pick(Q_OUCH, NQ(Q_OUCH), 1.4f);
        }
    }
    // squash/stretch spring
    float speed = hypotf(M.vx, M.vy);
    float target = -fminf(0.3f, speed / 1200.0f) * (M.fall_t > 0.1f ? 0.5f : 1.0f);
    if (M.asleep) target += 0.04f * sinf(M.anim * 2.2f); // breathing
    M.sq_v += (-(M.sq - target) * 230.0f - M.sq_v * 14.0f) * dt;
    M.sq += M.sq_v * dt;
    M.sq = clampf(M.sq, -0.45f, 0.55f);

    // ---- blink / look
    M.blink_next -= dt;
    if (M.blink_next <= 0) { M.blink = 0.14f; M.blink_next = frand(1.8f, 5.0f) / (1.0f + (float)M.caf); }
    if (M.blink > 0) M.blink -= dt;
    {
        float lx = 0, ly = 0;
        if (ti) { lx = ti->x - M.x; ly = ti->y - M.y; }
        else if (M.ev == EV_BUTTERFLY) { lx = M.bf_x - M.x; ly = M.bf_y - M.y; }
        else if (M.ev == EV_WAVE) { lx = 0; ly = 50; }
        else { lx = M.vx * 0.15f; ly = M.vy * 0.15f; }
        float ln = hypotf(lx, ly);
        if (ln > 1.0f) { lx /= ln; ly /= ln; }
        M.look_x += (lx - M.look_x) * fminf(1.0f, dt * 8.0f);
        M.look_y += (ly - M.look_y) * fminf(1.0f, dt * 8.0f);
    }

    // ---- items
    for (int i = 0; i < NITEM; i++) {
        item_t *it = &s_item[i];
        if (!it->on) continue;
        it->life -= dt;
        if (it->cool > 0) it->cool -= dt;
        if (it->life <= 0) { it->on = false; continue; }
        it->vx += fax * G_PX * dt;
        it->vy += fay * G_PX * dt;
        float f = 1.0f / (1.0f + (M.flat ? 3.0f : 0.7f) * dt);
        it->vx *= f; it->vy *= f;
        it->x += it->vx * dt;
        it->y += it->vy * dt;
        if (it->x < AX + IR) { it->x = AX + IR; it->vx = -it->vx * 0.55f; }
        if (it->x > AX + AW - IR) { it->x = AX + AW - IR; it->vx = -it->vx * 0.55f; }
        if (it->y < AY + IR) { it->y = AY + IR; it->vy = -it->vy * 0.55f; }
        if (it->y > AY + AH - IR) { it->y = AY + AH - IR; it->vy = -it->vy * 0.55f; }
        if (fabsf(it->vx) < 8 && fabsf(it->vy) < 8 && (M.flat || gmag > 0.3f)) { it->vx = 0; it->vy = 0; }

        float dx = it->x - M.x, dy = it->y - M.y;
        float d = hypotf(dx, dy);
        if (d < MR + IR + 1.0f && !M.asleep) {
            if (it->type == IT_COOKIE && M.eat_t <= 0) {
                it->on = false;
                M.eat_t = 1.4f;
                add_stat(&s_save.hunger, 35);
                add_stat(&s_save.joy, 5);
                s_save.treats++;
                gain_xp(2);
                burst(M.x, M.y - 2, 6, P_CRUMB, gfx_rgb(214, 164, 92), 70);
                sfx(SFX_EAT);
                if (!speaking()) say_pick(Q_TREAT, NQ(Q_TREAT), 1.2f);
            } else if (it->type == IT_BALL && it->cool <= 0) {
                float nx = d > 0.1f ? dx / d : 1.0f, ny = d > 0.1f ? dy / d : 0.0f;
                it->vx = nx * (230.0f + speed * 0.5f);
                it->vy = ny * (230.0f + speed * 0.5f);
                it->cool = 0.35f;
                M.vx -= nx * 40.0f;
                M.vy -= ny * 40.0f;
                add_stat(&s_save.joy, 2);
                gain_xp(1);
                burst(it->x, it->y, 3, P_SPARK, gfx_rgb(255, 240, 160), 50);
                sfx(SFX_BOUNCE);
            } else if (it->type == IT_STAR) {
                it->on = false;
                add_stat(&s_save.joy, 12);
                gain_xp(3);
                burst(M.x, M.y, 10, P_STAR, gfx_rgb(255, 230, 90), 90);
                sfx(SFX_STAR);
                if (!speaking()) say("Shiny!", 1.0f);
            } else if (it->type == IT_SHROOM) {
                it->on = false;
                M.trip_t = 12.0f;
                add_stat(&s_save.joy, 6);
                gain_xp(2);
                burst(M.x, M.y, 8, P_STAR, gfx_rgb(255, 120, 200), 80);
                sfx(SFX_SHROOM);
                say("Whoa... colors.", 1.6f);
            }
        }
    }
    if (M.eat_t > 0) {
        M.eat_t -= dt;
        if (M.eat_t <= 0 && s_save.hunger > 96) say("Burp! Excuse me.", 1.2f);
    }
    if (M.trip_t > 0) {
        M.trip_t -= dt;
        if (frand(0, 1) < dt * 5.0f) spawn(P_STAR, M.x + frand(-20, 20), M.y + frand(-20, 20), 0, 0, 0.7f, hsv565(frand(0, 1), 0.7f, 1.0f));
        if (M.hop_cd <= 0 && on_floor && frand(0, 1) < dt * 1.2f) { hop(150.0f); M.hop_cd = 1.0f; }
    }
    if (M.ouch_t > 0) M.ouch_t -= dt;
    if (M.happy_t > 0) M.happy_t -= dt;
    if (M.trick_t > 0) M.trick_t -= dt;
    if (M.stat_t > 0) M.stat_t -= dt;
    if (M.hint_t > 0) M.hint_t -= dt;

    // ---- events
    if (M.ev == EV_NONE) {
        if (!M.asleep && !dizzy && !busy_eat && !M.stuck && M.trip_t <= 0 && s_menu == MN_NONE && M.cry_t <= 0 && M.b_state < B_WALK && M.dv == DV_NONE && H.id == HP_NONE) {
            M.ev_next -= dt;
            if (M.ev_next <= 0) { pick_event(); M.ev_next = frand(10, 24) * calm_lerp(2.4f, 1.0f) / (1.0f + 0.5f * (float)(M.caf + M.alc)) * (1.0f + M.quiet_t / 90.0f); }
        }
    } else {
        M.ev_t += dt;
        M.ev_tick -= dt;
        switch (M.ev) {
            case EV_BUBBLES:
                if (M.ev_tick <= 0) { up_particle(P_BUBBLE, M.x + M.ux * 6, M.y + M.uy * 6, 30, 2.4f, gfx_rgb(210, 238, 255)); M.ev_tick = 0.22f; }
                break;
            case EV_HICCUP:
                if (M.ev_tick <= 0) { hop(95.0f); M.sq = 0.25f; say("hic!", 0.4f); sfx(SFX_HICCUP); M.ev_tick = 0.8f; }
                break;
            case EV_SING:
                if (M.ev_tick <= 0) { up_particle(P_NOTE, M.x + M.ux * 14, M.y + M.uy * 14, 38, 1.8f, hsv565(frand(0, 1), 0.5f, 1.0f)); M.ev_tick = 0.45f; M.sq = 0.12f; sfx(SFX_NOTE); }
                break;
            case EV_HEARTS:
                if (M.ev_tick <= 0) { up_particle(P_HEART, M.x + M.ux * 10, M.y + M.uy * 10, 32, 1.8f, gfx_rgb(255, 100, 140)); M.ev_tick = 0.3f; if (irand(4) == 0) sfx(SFX_KISS); }
                break;
            case EV_SNEEZE:
                if (M.ev_t > 0.9f && M.ev_tick > -50.0f) {
                    M.ev_tick = -100.0f; // once
                    burst(M.x, M.y, 7, P_PUFF, gfx_rgb(230, 240, 255), 90);
                    M.vx -= M.ux * 40 + M.look_x * 150;
                    M.vy -= M.uy * 40 + M.look_y * 150;
                    M.sq = 0.4f;
                    say("ACHOO!", 0.8f);
                    sfx(SFX_SNEEZE);
                }
                break;
            case EV_DISCO:
                M.disco_phase += dt;
                if (M.ev_tick <= 0) {
                    M.ev_tick = 0.45f;
                    hop(120.0f);
                    sfx(SFX_BEAT);
                    sfx(SFX_NOTE);
                    up_particle(P_NOTE, M.x, M.y, 30, 1.4f, hsv565(frand(0, 1), 0.8f, 1.0f));
                }
                break;
            case EV_RAIN:
                if (M.ev_tick <= 0) {
                    float cx = M.x + M.ux * 34, cy = M.y + M.uy * 34;
                    spawn(P_DROP, cx + frand(-9, 9), cy + frand(-3, 3), M.gx * 60, M.gy * 60, 1.0f, gfx_rgb(120, 190, 255));
                    M.ev_tick = 0.1f;
                }
                if (M.ev_t > M.ev_dur - 0.1f) add_stat(&s_save.joy, 3);
                break;
            case EV_BUTTERFLY: {
                M.bf_t += dt;
                float prog = M.ev_t / M.ev_dur;
                float tx2 = (M.bf_x < AX + AW * 0.5f) ? AX + AW + 10 : AX - 10;
                M.bf_x += (tx2 - M.bf_x) * dt * 0.28f;
                M.bf_y += sinf(M.bf_t * 2.1f) * 40.0f * dt;
                M.bf_y = clampf(M.bf_y, AY + 20, AY + AH - 20);
                if (prog > 0.55f && M.ev_tick <= 0) { burst(M.bf_x, M.bf_y, 1, P_SPARK, gfx_rgb(255, 220, 120), 20); M.ev_tick = 0.2f; }
                break;
            }
            default: break;
        }
        if (M.ev_t >= M.ev_dur) {
            if (M.ev == EV_BUTTERFLY || M.ev == EV_DISCO || M.ev == EV_SING) {
                burst(M.x, M.y - 8, 4, P_HEART, gfx_rgb(255, 110, 150), 40);
                add_stat(&s_save.joy, 3);
            }
            if (M.ev == EV_SPIN) M.dizzy = fminf(1.4f, M.dizzy + 0.25f);
            M.ev = EV_NONE;
        }
    }
    if (M.ev == EV_SPIN) { M.spin_t += dt * 9.0f; }

    if (s_lvl_up) {
        s_lvl_up = false;
        char lb[24];
        snprintf(lb, sizeof(lb), "Level %d! Yay!", level());
        say(lb, 1.6f);
        sfx(SFX_LEVEL);
        burst(M.x, M.y - 6, 8, P_STAR, gfx_rgb(255, 230, 90), 90);
    }

    // ---- idle chatter
    if (M.stuck) {
        M.say_next -= dt;
        if (M.say_next <= 0) {
            M.say_next = frand(7, 11);
            say_pick(Q_STUCK, NQ(Q_STUCK), 2.5f);
        }
    } else if (!M.asleep && M.dv == DV_NONE && H.id == HP_NONE) {
        M.say_next -= dt;
        if (M.say_next <= 0) {
            M.say_next = frand(22, 55) / (1.0f + 0.5f * (float)(M.caf + M.alc)) * (1.0f + M.quiet_t / 60.0f);
            if (!speaking() && s_menu == MN_NONE && M.cry_t <= 0) {
                matos_weather_state_t wx;
                matos_weather_get_state(&wx);
                int r = irand(100);
                if (M.alc > 0 && r < 50) say_pick(Q_TIPSY, NQ(Q_TIPSY), 2.0f);
                else if (M.caf > 0 && r < 50) say_pick(Q_WIRED, NQ(Q_WIRED), 2.0f);
                else if (s_save.hunger < 35 && r < 55) say_pick(Q_HUNGRY, NQ(Q_HUNGRY), 2.0f);
                else if (s_save.joy < 35 && r < 55) say_pick(Q_SAD, NQ(Q_SAD), 2.0f);
                else if (ph == PH_NIGHT && r < 50) say_pick(Q_NIGHT, NQ(Q_NIGHT), 2.0f);
                else if (ph == PH_MORNING && r < 30) say_pick(Q_MORNING, NQ(Q_MORNING), 2.0f);
                else if (ph == PH_EVENING && r < 25) say_pick(Q_EVENING, NQ(Q_EVENING), 2.0f);
                else if (r < 40) {
                    wx_t w = wx_eff();
                    if (w.storm) say("Thunder?! Hold me.", 2.0f);
                    else if (w.precip == 3) say("Snow! Let it snow!", 2.0f);
                    else if (w.precip) say("Rain! I'm safe in here.", 2.0f);
                    else if (s_wxc == 0 && wx.valid && wx.temp_c < 3.0f) say("Brr, so cold out there!", 2.0f);
                    else if (s_wxc == 0 && wx.valid && wx.temp_c > 28.0f) say("Phew, so hot today!", 2.0f);
                    else say_pick(Q_IDLE, NQ(Q_IDLE), 2.0f);
                } else if (s_save.joy > 75 && r < 70) say_pick(Q_HAPPY, NQ(Q_HAPPY), 2.0f);
                else say_pick(Q_IDLE, NQ(Q_IDLE), 2.0f);
            }
        }
    } else if (M.ev == EV_NONE) {
        // zzz
        M.ev_tick -= dt;
        if (M.ev_tick <= 0) { up_particle(P_Z, M.x + M.ux * 12, M.y + M.uy * 12, 14, 2.2f, gfx_rgb(200, 215, 255)); M.ev_tick = 1.3f; }
    }
    if (s_say_t >= 0) {
        s_say_t += dt;
        if (s_snd) { // typewriter voice: a short blip for every other letter, pitch follows the letter and the mood
            int n1 = (int)strlen(s_l1), n2 = (int)strlen(s_l2);
            int shown = (int)(s_say_t * 24.0f);
            if (shown > n1 + n2) shown = n1 + n2;
            for (; s_blip_idx < shown; s_blip_idx++) {
                char c = s_blip_idx < n1 ? s_l1[s_blip_idx] : s_l2[s_blip_idx - n1];
                if (c == ' ' || (s_blip_idx & 1)) continue;
                int f = 430 + ((unsigned char)c * 29) % 300;
                if (strchr("aeiouAEIOU", c)) f += 90;
                if (s_save.joy > 70) f += 110;
                else if (s_save.joy < 30 || s_save.hunger < 25) f -= 90;
                snd_note((uint16_t)f, 26, 45);
            }
        }
        if (!speaking()) s_say_t = -1.0f;
    }

    // ---- slow needs decay (while the app is open)
    {
        static float acc_h = 0, acc_j = 0;
        acc_h += dt / 150.0f; // 1 hunger point per 2.5 min
        acc_j += dt / 220.0f;
        if (acc_h >= 1.0f) { acc_h = 0; if (s_save.hunger > 12) s_save.hunger--; }
        if (acc_j >= 1.0f) { acc_j = 0; if (s_save.joy > 20) s_save.joy--; }
    }
    M.time_next -= dt;
    if (M.time_next <= 0) {
        M.time_next = 30.0f;
        s_tz = matos_weather_utc_offset_s();
        matos_weather_state_t wxs;
        matos_weather_get_state(&wxs);
        s_wx_code = wxs.valid ? wxs.weather_code : -1;
    }
    {
        static float rt = 0;
        rt -= dt;
        if (rt <= 0) {
            rt = 1.0f;
            refresh_time();
            if (s_gap_pending) {
                if (s_time_ok) {
                    s_gap_pending = false;
                    if (apply_offline_gap(s_pending_s) && !speaking()) say_pick(Q_BACK, NQ(Q_BACK), 1.8f);
                } else {
                    s_pending_s += 1.0f;
                }
            }
        }
    }
    M.save_next -= dt;
    if (M.save_next <= 0) { M.save_next = 180.0f; save_now(); }

    // ---- weather: lightning + thunder, rain / snow drift along gravity
    {
        wx_t w = wx_eff();
        if (w.storm) {
            M.bolt_next -= dt;
            if (M.bolt_next <= 0) {
                M.bolt_next = frand(7, 16);
                M.flash = 0.3f;
                M.bolt_seed = esp_random();
                M.thunder_t = frand(0.5f, 1.4f);
            }
        }
        if (M.flash > 0) M.flash -= dt;
        if (M.thunder_t > 0) {
            M.thunder_t -= dt;
            if (M.thunder_t <= 0 && !M.asleep && !M.stuck) {
                sfx(SFX_THUNDER);
                M.sq = 0.45f;
                M.sq_v = 0;
                M.act = 1.0f;
                if (!speaking() && irand(2) == 0) say_pick(Q_THUNDER, NQ(Q_THUNDER), 1.4f);
            }
        }
        float gl = hypotf(M.gx, M.gy);
        float dgx = gl > 0.25f ? M.gx / gl : 0.0f, dgy = gl > 0.25f ? M.gy / gl : 1.0f;
        float base = w.precip == 1 ? 55.0f : (w.precip == 2 ? 90.0f : 9.0f);
        M.wox = fmodf(M.wox + dgx * base * dt + (float)AW, (float)AW);
        M.woy = fmodf(M.woy + dgy * base * dt + (float)AH, (float)AH);
    }

    // ---- particles
    float gux = hypotf(M.gx, M.gy) > 0.25f ? M.gx / hypotf(M.gx, M.gy) : 0.0f;
    float guy = hypotf(M.gx, M.gy) > 0.25f ? M.gy / hypotf(M.gx, M.gy) : 0.0f;
    for (int i = 0; i < NPART; i++) {
        part_t *p = &s_part[i];
        if (p->life <= 0) continue;
        p->life -= dt;
        if (p->type == P_CRUMB || p->type == P_DROP || p->type == P_SNOW) {
            p->vx += gux * 300.0f * dt;
            p->vy += guy * 300.0f * dt;
        }
        p->x += p->vx * dt;
        p->y += p->vy * dt;
        if (p->type == P_BUBBLE) p->x += sinf(p->life * 6.0f + (float)i) * 6.0f * dt;
    }
    return exit_req;
}

// ---------------------------------------------------------------- drawing
// local frame: lx = along "right", ly = along "up" (up follows gravity, so Matty always stands feet-down)
static float s_rux, s_ruy; // render-time up vector (includes the backflip spin)
static float s_scx = 1.0f, s_scy = 1.0f; // draw scale (grows when he is squashed against the glass)
static int sr(float r) { return (int)(r * 0.5f * (s_scx + s_scy) + 0.5f); }

static float s_lift = 0.0f; // local offset along "up": a lying Matty rests on the floor instead of sinking into it

static void P(float lx, float ly, int *sx, int *sy) {
    float rx = -s_ruy, ry = s_rux;
    lx *= s_scx;
    ly = (ly + s_lift) * s_scy;
    *sx = (int)lroundf(M.x + rx * lx + s_rux * ly);
    *sy = (int)lroundf(M.y + ry * lx + s_ruy * ly);
}

static void ccircle(float lx, float ly, int r, uint16_t col) {
    int sx, sy;
    P(lx, ly, &sx, &sy);
    gfx_fill_circle(sx, sy, sr((float)r), col);
}

static int s_lth = 0; // extra line thickness (used when he fills the whole screen)

static void lline(float x0, float y0, float x1, float y1, uint16_t col) {
    int a, b, c, d;
    P(x0, y0, &a, &b);
    P(x1, y1, &c, &d);
    if (s_lth == 0) {
        gfx_line(a, b, c, d, col);
        return;
    }
    for (int t = -s_lth; t <= s_lth; t++) {
        gfx_line(a + t, b, c + t, d, col);
        gfx_line(a, b + t, c, d + t, col);
    }
}

static bool sky_visible(int x, int y) { return x > -24 && x < SW + 24 && y > AY - 24 && y < SH + 24; }

// The sky is a window onto fixed spots of the world: every object has a fixed elevation and a fixed sideways spot.
// Tilting the stick back (pitch) slides them toward the middle, rolling it in the plane turns the whole sky the other
// way (they stay put in the room), turning the stick around its vertical axis changes nothing. Beyond an object's
// elevation it stays near the middle (k = how far it may still slide down). Everything is continuous.
static void sky_pt_o(float ux, float uy, float phi, float lat, float elev, float k, int *x, int *y) {
    const float hw = AW * 0.5f, hh = AH * 0.5f, cx = AX + hw, cy = AY + hh; // the sky is centered in the arena below the lid
    float rx = -uy, ry = ux;
    float tu = 1e9f, tr = 1e9f; // distance from the middle to the edge along "up" / "right"
    if (fabsf(ux) > 0.01f) tu = fminf(tu, hw / fabsf(ux));
    if (fabsf(uy) > 0.01f) tu = fminf(tu, hh / fabsf(uy));
    if (fabsf(rx) > 0.01f) tr = fminf(tr, hw / fabsf(rx));
    if (fabsf(ry) > 0.01f) tr = fminf(tr, hh / fabsf(ry));
    float d = elev - phi;
    if (d < 0) d *= k;
    float along = d / 50.0f * (tu - 12.0f);
    float side = lat * (tr - 18.0f);
    *x = (int)lroundf(cx + ux * along + rx * side);
    *y = (int)lroundf(cy + uy * along + ry * side);
}

static void sky_pt(float lat, float elev, float k, int *x, int *y) { sky_pt_o(M.sux, M.suy, M.phi, lat, elev, k, x, y); }

static bool lit_now(void) { return M.flash > 0.22f || (M.flash > 0.08f && M.flash < 0.15f); } // lightning: a double flash

static float smooth01(float x) { x = clampf(x, 0.0f, 1.0f); return x * x * (3.0f - 2.0f * x); }

// 0 = night .. 1 = day; the twilight takes about 1.5 hours on either side of sunrise (6:00) and sunset (18:00)
static float day_bright(float h) {
    return h < 12.0f ? smooth01((h - 4.5f) / 3.0f) : 1.0f - smooth01((h - 16.5f) / 3.0f);
}

// paints every arena pixel with (p - c) . u < lim
static void fill_half(float cx, float cy, float ux, float uy, float lim, uint16_t col) {
    for (int y = AY; y < AY + AH; y++) {
        float dy = ((float)y + 0.5f - cy) * uy;
        if (fabsf(ux) < 0.02f) {
            if (dy < lim) gfx_hline(0, y, SW, col);
            continue;
        }
        int xi = (int)floorf(cx + (lim - dy) / ux);
        if (ux > 0) {
            if (xi > 0) gfx_hline(0, y, xi > SW ? SW : xi, col);
        } else {
            int x0 = xi < 0 ? 0 : xi;
            if (x0 < SW) gfx_hline(x0, y, SW - x0, col);
        }
    }
}

static void draw_decor(void) {
    float hf = hour_eff();
    wx_t w = wx_eff();
    bool overcast = w.clouds >= 3;
    bool wet = w.precip > 0;
    bool day = hf >= 6.0f && hf < 18.0f;
    int x, y;
    const float br = day_bright(hf), tw = 1.0f - fabsf(2.0f * br - 1.0f); // brightness, twilight weight
    uint16_t sky = 0;
    if (!lit_now()) { // sky and a meadow whose horizon rises and sinks lazily with the tilt, like the clouds
        const uint16_t dusk = gfx_rgb(222, 120, 100);
        const uint16_t clear = wet ? gfx_rgb(96, 108, 130) : (overcast ? gfx_rgb(150, 160, 176) : gfx_rgb(120, 192, 246));
        sky = br < 0.5f ? gfx_blend(0, dusk, (uint8_t)(br * 2.0f * 255.0f)) : gfx_blend(dusk, clear, (uint8_t)((br - 0.5f) * 2.0f * 255.0f));
        gfx_fill_rect(AX, AY, AW, AH, sky);
        const float cx = AX + AW * 0.5f, cy = AY + AH * 0.5f, cux = cosf(M.cang), cuy = sinf(M.cang);
        float tu = 1e9f;
        if (fabsf(cux) > 0.01f) tu = fminf(tu, AW * 0.5f / fabsf(cux));
        if (fabsf(cuy) > 0.01f) tu = fminf(tu, AH * 0.5f / fabsf(cuy));
        const float hz = (-16.0f - M.cphi) / 50.0f * (tu - 12.0f); // the horizon: height above the middle along the lazy "up"
        if (tw > 0.05f) { // glow above the horizon at dawn and dusk
            fill_half(cx, cy, cux, cuy, hz + 34.0f, gfx_blend(sky, dusk, (uint8_t)(tw * 70.0f)));
            fill_half(cx, cy, cux, cuy, hz + 16.0f, gfx_blend(sky, dusk, (uint8_t)(tw * 140.0f)));
        }
        const uint8_t gb = (uint8_t)(br * 255.0f);
        fill_half(cx, cy, cux, cuy, hz, gfx_blend(0, gfx_rgb(126, 208, 112), gb));
        fill_half(cx, cy, cux, cuy, hz - 6.0f, gfx_blend(0, gfx_rgb(92, 182, 92), gb));
        fill_half(cx, cy, cux, cuy, hz - 20.0f, gfx_blend(0, gfx_rgb(70, 156, 78), gb));
        fill_half(cx, cy, cux, cuy, hz - 46.0f, gfx_blend(0, gfx_rgb(54, 132, 66), gb));
    }
    if (!overcast) {
        float f = day ? (hf - 6.0f) / 12.0f : (hf >= 18.0f ? hf - 18.0f : hf + 6.0f) / 12.0f;
        float hgt = sinf(3.14159f * f);
        sky_pt((f * 2.0f - 1.0f) * 0.5f, 10.0f + 30.0f * hgt, 0.0f, &x, &y);
        if (sky_visible(x, y)) {
            if (day) { // sun: low = orange, high = yellow
                uint16_t sc = gfx_blend(gfx_rgb(255, 120, 40), gfx_rgb(255, 226, 100), (uint8_t)(hgt * 255.0f));
                gfx_fill_circle(x, y, 8, sc);
                for (int i = 0; i < 8; i++) {
                    float a = (float)i * 0.7854f;
                    gfx_line(x + (int)(cosf(a) * 11), y + (int)(sinf(a) * 11), x + (int)(cosf(a) * 15), y + (int)(sinf(a) * 15), sc);
                }
            } else {
                gfx_fill_circle(x, y, 9, gfx_rgb(238, 238, 210));
                gfx_fill_circle(x + 4, y - 3, 8, sky);
            }
        }
        if (br < 0.15f) { // a few fixed stars
            static const float st[5][2] = {{-0.7f, 26.0f}, {0.62f, 34.0f}, {-0.25f, 40.0f}, {0.2f, 18.0f}, {0.8f, 46.0f}};
            for (int i = 0; i < 5; i++) {
                int sx, sy;
                sky_pt(st[i][0], st[i][1], 0.1f, &sx, &sy);
                if (!sky_visible(sx, sy)) continue;
                uint16_t c = gfx_rgb(190, 195, 215);
                gfx_pixel(sx, sy, c);
                gfx_pixel(sx - 1, sy, c);
                gfx_pixel(sx + 1, sy, c);
                gfx_pixel(sx, sy - 1, c);
                gfx_pixel(sx, sy + 1, c);
            }
        }
    }
    if (w.clouds) { // clouds hang in the room but follow the orientation lazily, with a little swing
        static const float cl[3][2] = {{-0.55f, 18.0f}, {0.5f, 28.0f}, {-0.05f, 38.0f}};
        uint16_t cc = gfx_blend(wet ? gfx_rgb(60, 66, 86) : gfx_rgb(70, 76, 96), wet ? gfx_rgb(104, 114, 136) : gfx_rgb(238, 242, 250), (uint8_t)(br * 255.0f));
        for (int c = 0; c < w.clouds; c++) {
            float cs = clampf((72.0f - M.cphi) / 22.0f, 0.0f, 1.0f); // no clouds when the stick lies flat: they shrink away
            if (cs < 0.15f) continue;
            float cux = cosf(M.cang), cuy = sinf(M.cang); // the cloud itself turns with the room: flat side down, bump up
            sky_pt_o(cux, cuy, M.cphi, cl[c][0], cl[c][1], 0.15f, &x, &y);
            if (!sky_visible(x, y)) continue;
            int sx = (int)lroundf(cuy * 8.0f * cs), sy = (int)lroundf(cux * 8.0f * cs);
            gfx_fill_circle(x + sx, y - sy, (int)lroundf(6.0f * cs), cc);
            gfx_fill_circle(x + (int)lroundf(cux * 3.0f * cs), y + (int)lroundf(cuy * 3.0f * cs), (int)lroundf(7.0f * cs), cc);
            gfx_fill_circle(x - sx, y + sy, (int)lroundf(6.0f * cs), cc);
        }
    }
    if (M.ev == EV_DISCO) { // colored light spots instead of a colored background
        for (int i = 0; i < 4; i++) {
            float a = M.disco_phase * 1.3f + (float)i * 1.57f;
            gfx_fill_circle((int)(AW * 0.5f + cosf(a) * 45.0f), (int)(AY + AH * 0.5f + sinf(a * 0.8f) * 70.0f), 16,
                            hsv565(M.disco_phase * 0.6f + (float)i * 0.25f, 0.8f, 0.45f));
        }
    }
    // rain / snow falls along gravity; it fades away when the stick lies flat
    if (w.precip && M.phi < 70.0f) {
        float gl = hypotf(M.gx, M.gy);
        float gx = gl > 0.25f ? M.gx / gl : 0.0f, gy = gl > 0.25f ? M.gy / gl : 1.0f;
        int n = w.precip == 1 ? 14 : (w.precip == 2 ? 30 : 16);
        uint16_t rc = w.precip == 2 ? gfx_rgb(140, 196, 255) : gfx_rgb(104, 164, 240);
        for (int i = 0; i < n; i++) {
            uint32_t h = (uint32_t)(i + 1) * 2654435761u;
            h ^= h >> 13;
            h *= 1274126177u;
            h ^= h >> 16;
            int f = 1 + (i % 3); // integer speed factors keep the wrap-around seamless
            int fx = (int)fmodf((float)(h % AW) + (float)f * M.wox, (float)AW);
            int fy = AY + (int)fmodf((float)((h >> 10) % AH) + (float)f * M.woy, (float)AH);
            if (w.precip == 3) {
                gfx_fill_rect(fx, fy, 2, 2, gfx_rgb(235, 242, 255));
            } else {
                int len = (w.precip == 2 ? 6 : 4) + f;
                gfx_line(fx, fy, fx - (int)(gx * (float)len), fy - (int)(gy * (float)len), rc);
            }
        }
    }
}

static void draw_hat(int hat, const uint8_t *pal) {
    float top = 15.5f;
    if (M.sq < 0) top += -M.sq * 8.0f;
    switch (hat) {
        case 2: { // party
            uint16_t c1 = gfx_rgb(250, 90, 160);
            for (int i = -7; i <= 7; i += 2) lline((float)i, top - 4.0f, 0, top + 15.0f, c1);
            ccircle(0, top + 16.0f, 2, gfx_rgb(255, 230, 90));
            ccircle(-3, top + 4.0f, 1, gfx_rgb(255, 230, 90));
            ccircle(3, top + 8.0f, 1, gfx_rgb(120, 220, 255));
            break;
        }
        case 3: { // crown
            uint16_t g = gfx_rgb(250, 200, 40);
            for (int i = 0; i < 3; i++) lline(-8, top - 4.0f + (float)i, 8, top - 4.0f + (float)i, g);
            lline(-8, top - 2.0f, -8, top + 6.0f, g);
            lline(0, top - 2.0f, 0, top + 8.0f, g);
            lline(8, top - 2.0f, 8, top + 6.0f, g);
            ccircle(-8, top + 7.0f, 1, gfx_rgb(255, 90, 110));
            ccircle(0, top + 9.0f, 1, gfx_rgb(90, 200, 255));
            ccircle(8, top + 7.0f, 1, gfx_rgb(255, 90, 110));
            break;
        }
        case 4: { // santa
            uint16_t r = gfx_rgb(220, 40, 50), w = gfx_rgb(250, 250, 250);
            for (int i = -8; i <= 8; i += 2) lline((float)i, top - 4.0f, 3, top + 14.0f, r);
            for (int i = -8; i <= 8; i += 3) ccircle((float)i, top - 4.0f, 2, w);
            ccircle(5, top + 12.0f, 3, w);
            break;
        }
        case 5: { // sprout
            uint16_t g = gfx_rgb(70, 190, 90), g2 = gfx_rgb(120, 225, 120);
            lline(0, top - 2.0f, 0, top + 6.0f, g);
            lline(1, top - 2.0f, 1, top + 6.0f, g);
            float sway = sinf(M.anim * 2.0f) * 1.2f;
            ccircle(-4 + sway, top + 8.0f, 3, g2);
            ccircle(4 + sway, top + 9.0f, 3, g);
            break;
        }
        default: break;
    }
    (void)pal;
}

static void eye_open(float lx, float ly, float r, bool spiral, bool wide) {
    int sx, sy;
    P(lx, ly, &sx, &sy);
    if (spiral) {
        gfx_fill_circle(sx, sy, sr(r), gfx_rgb(250, 250, 255));
        gfx_draw_circle(sx, sy, sr(r), gfx_rgb(40, 30, 60));
        gfx_draw_circle(sx, sy, sr(r * 0.55f), gfx_rgb(40, 30, 60));
        float a = M.anim * 9.0f;
        gfx_pixel(sx + (int)(cosf(a) * sr(r) * 0.5f), sy + (int)(sinf(a) * sr(r) * 0.5f), gfx_rgb(40, 30, 60));
        gfx_pixel(sx, sy, gfx_rgb(40, 30, 60));
        return;
    }
    // big glossy dark eyes with an iris ring and two highlights
    gfx_fill_circle(sx, sy, sr(wide ? r + 1 : r), gfx_rgb(34, 26, 52));
    int px = sx + (int)lroundf(M.look_x * 1.6f), py = sy + (int)lroundf(M.look_y * 1.6f);
    gfx_fill_circle(px, py, sr(r * 0.72f), gfx_rgb(92, 64, 128));
    gfx_fill_circle(px, py, sr(r * 0.42f), gfx_rgb(20, 14, 34));
    gfx_fill_circle(px - 2, py - 2, sr(2), gfx_rgb(255, 255, 255));
    gfx_fill_circle(px + 2, py + 2, sr(1), gfx_rgb(255, 255, 255));
}

static void eye_closed(float lx, float ly, bool happy) {
    uint16_t k = gfx_rgb(34, 26, 52);
    if (happy) {
        lline(lx - 3.5f, ly - 1.0f, lx - 1.5f, ly + 1.5f, k);
        lline(lx - 1.5f, ly + 1.5f, lx + 1.5f, ly + 1.5f, k);
        lline(lx + 1.5f, ly + 1.5f, lx + 3.5f, ly - 1.0f, k);
    } else {
        lline(lx - 3.0f, ly, lx + 3.0f, ly, k);
        lline(lx - 3.0f, ly - 1.0f, lx + 3.0f, ly - 1.0f, k);
    }
}

// Symmetric curve around (cx, base): depth > 0 = smile, depth < 0 = frown
static void mouth_arc(float cx, float depth, float width, float base) {
    uint16_t dk = gfx_rgb(60, 36, 64);
    float px = cx - width, py = base;
    for (int i = 1; i <= 5; i++) {
        float t = -1.0f + 2.0f * (float)i / 5.0f;
        float nx = cx + t * width;
        float ny = base - depth * (1.0f - t * t);
        lline(px, py, nx, ny, dk);
        px = nx; py = ny;
    }
}

static void draw_matty(phase_t ph) {
    // render up vector incl. backflip, sway and lying down
    s_rux = M.ux; s_ruy = M.uy;
    s_scx = s_scy = 1.0f;
    s_lth = 0;
    s_lift = 0.0f;
    float zd = M.zd;
    bool press = zd >= 0.6f; // squeezed flat against the glass
    float stuck_f = 0.0f;
    if (zd > 0.02f) { // coming closer: bigger, turning upright on the screen, finally filling it
        float wob = (M.stuck && M.stuck_t < 0.6f) ? 0.08f * sinf(M.stuck_t * 26.0f) * (1.0f - M.stuck_t / 0.6f) : 0.0f;
        s_scx = s_scy = 1.0f + 4.3f * zd * (1.0f + wob);
        s_lth = (int)(zd * 3.5f);
        stuck_f = clampf((zd - 0.55f) / 0.4f, 0.0f, 1.0f);
        stuck_f = stuck_f * stuck_f * (3.0f - 2.0f * stuck_f);
        float ux = M.ux * (1.0f - zd), uy = M.uy * (1.0f - zd) - zd;
        float un = hypotf(ux, uy);
        if (un > 0.01f) { s_rux = ux / un; s_ruy = uy / un; } else { s_rux = 0; s_ruy = -1; }
    }
    {
        float ang = 0.0f;
        if (M.trick_t > 0) ang += (1.0f - M.trick_t / 0.9f) * 6.2832f;
        if (M.alc > 0 && !M.passed) ang += sinf(M.anim * (1.6f + 0.3f * (float)M.alc)) * 0.10f * (float)M.alc;
        ang += 1.45f * M.lie;
        ang *= 1.0f - clampf(zd * 1.5f, 0.0f, 1.0f);
        if (ang != 0.0f) {
            float c = cosf(ang), sn = sinf(ang);
            float rx0 = s_rux, ry0 = s_ruy;
            s_rux = rx0 * c - ry0 * sn;
            s_ruy = rx0 * sn + ry0 * c;
        }
        s_lift = 5.0f * M.lie;
    }
    int pi;
    if (s_col == 0) pi = s_time_ok ? (s_tm.tm_wday % 6) : 0;
    else pi = (s_col - 1) % 6;
    const uint8_t *pal = PAL[pi];
    uint16_t body = rgb(&pal[0]), dark = rgb(&pal[3]), light = rgb(&pal[6]);
    if (M.trip_t > 0) {
        body = hsv565(s_sim_t * 0.9f, 0.5f, 1.0f);
        light = hsv565(s_sim_t * 0.9f + 0.1f, 0.2f, 1.0f);
        dark = hsv565(s_sim_t * 0.9f + 0.5f, 0.7f, 0.55f);
    }
    uint16_t pink = gfx_rgb(255, 150, 170);
    if (stuck_f > 0.01f) { // he fills the whole screen, pressed against the glass
        int fw = (int)(SW * stuck_f), fh = (int)(SH * stuck_f);
        gfx_fill_round_rect((SW - fw) / 2, (SH - fh) / 2, fw, fh, 24, body);
    }

    bool asleep = M.asleep && !press;
    bool dz = (M.dizzy > 0.3f || M.alc >= 3) && !press;
    bool eating = M.eat_t > 0;
    bool ouch = M.ouch_t > 0;
    bool blink = M.blink > 0;
    bool surprised = M.fall_t > 0.15f || M.tn == TN_GRAB || M.tn == TN_PULL;
    bool yawn = (M.ev == EV_YAWN && M.ev_t > 0.3f && M.ev_t < M.ev_dur - 0.3f);
    bool sing = (M.ev == EV_SING || M.ev == EV_DISCO);
    bool sneeze = (M.ev == EV_SNEEZE);
    bool sad = press || M.cry_t > 0 || (M.ev == EV_RAIN) || s_save.joy < 28 || s_save.hunger < 22;
    bool happy = (M.happy_t > 0 || s_save.joy > 80 || M.ev == EV_HEARTS || M.ev == EV_WAVE || (M.alc > 0 && M.alc < 3)) && M.cry_t <= 0;

    // Mochi-bear: wide round body, round ears, little arms, feet and a tail
    float sq = M.sq;
    float r = 11.0f * (1.0f + 0.30f * (sq > 0 ? sq : 0) + 0.10f * (sq < 0 ? sq : 0));
    float h = sq < 0 ? -sq * 12.0f : 0.0f;
    float sx = 4.5f * (1.0f + 0.25f * (sq > 0 ? sq : 0));
    float wag = sinf(M.anim * (happy ? 14.0f : 3.0f)) * (happy ? 3.0f : 1.2f);

    // tail (behind the body)
    ccircle(-15.0f + wag * 0.4f, -3.0f + wag, 3, dark);
    ccircle(-15.0f + wag * 0.4f, -3.0f + wag, 2, body);
    for (int pass = press ? 1 : 0; pass < 2; pass++) {
        float rr = pass == 0 ? r + 1.6f : r;
        uint16_t col = pass == 0 ? dark : body;
        for (int i = -1; i <= 1; i++) {
            ccircle((float)i * sx, -h, (int)rr, col);
            ccircle((float)i * sx, h, (int)rr, col);
        }
        float ear = M.asleep ? -1.0f : sinf(M.anim * 2.0f) * 0.8f;
        ccircle(-8.5f + ear, h + r - 0.5f, (int)(4.6f + (pass == 0 ? 1.6f : 0.0f)), col);
        ccircle(8.5f + ear, h + r - 0.5f, (int)(4.6f + (pass == 0 ? 1.6f : 0.0f)), col);
    }
    ccircle(-8.5f, h + r - 0.5f, 2, pink);
    ccircle(8.5f, h + r - 0.5f, 2, pink);
    ccircle(0, -3.5f - h * 0.3f, (int)(r * 0.62f), light); // soft belly
    ccircle(-6.5f, h + r * 0.55f, 2, gfx_blend(light, gfx_rgb(255, 255, 255), 160)); // gloss
    {   // feet alternate while he walks (so it reads as walking, not floating)
        float sp = hypotf(M.vx, M.vy);
        float step = M.dv_sub > 0.5f ? sinf(M.anim * 7.0f) : (sp > 8.0f ? sinf(M.anim * 12.0f) : 0.0f);
        float fy = -(MR - 3.0f);
        ccircle(-7.0f, fy + (step > 0 ? step * 2.5f : 0.0f), 3, dark);
        ccircle(7.0f, fy + (step < 0 ? -step * 2.5f : 0.0f), 3, dark);
    }
    {   // arms: wave when he is happy, sing or wave
        float wave = (happy || sing || M.ev == EV_WAVE) ? sinf(M.anim * 9.0f) * 3.0f : 0.0f;
        float up_arm = (M.ev == EV_WAVE || sing) ? 6.0f : 0.0f;
        if (M.working) { wave = sinf(M.anim * 14.0f) * 3.0f; up_arm = 4.0f; }
        if (M.dv_sub > 0.5f) { wave = sinf(M.anim * 7.0f) * 4.0f; up_arm = 3.0f; }
        if (M.tn == TN_GRAB || M.tn == TN_PULL) { wave = sinf(M.anim * 30.0f) * 3.0f; up_arm = 6.0f; }
        if (press) { up_arm = 5.0f; wave = 0.0f; }
        ccircle(-15.0f - 1.0f, -2.0f + up_arm + wave, 4, dark);
        ccircle(-15.0f - 1.0f, -2.0f + up_arm + wave, 3, body);
        ccircle(15.0f + 1.0f, -2.0f + up_arm - wave, 4, dark);
        ccircle(15.0f + 1.0f, -2.0f + up_arm - wave, 3, body);
    }

    // hat
    int hat = s_hat;
    if (hat == 0) {
        bool bday = s_time_ok && age_days() > 0 && (age_days() % 365) == 0;
        hat = is_december() ? 4 : (bday ? 2 : 0);
    } else if (hat == 1) {
        hat = 0;
    }
    if (hat >= 2 && hat <= 5 && !press) draw_hat(hat, pal);

    // ---- face
    float ex = 6.6f, ey = 2.4f;
    const bool gog = M.dv_gog && !asleep && !press;
    if (gog) { // diving goggles: rim and pale lenses behind the eyes
        uint16_t rim = gfx_rgb(34, 48, 78);
        ccircle(-ex, ey, 7, rim);
        ccircle(ex, ey, 7, rim);
        lline(-ex + 5.0f, ey, ex - 5.0f, ey, rim);
        lline(-ex + 5.0f, ey + 1.0f, ex - 5.0f, ey + 1.0f, rim);
        ccircle(-ex, ey, 6, gfx_rgb(178, 228, 246));
        ccircle(ex, ey, 6, gfx_rgb(178, 228, 246));
    }
    if (press) { // squeezed "> <" eyes
        uint16_t k = gfx_rgb(34, 26, 52);
        for (int d = 0; d < 2; d++) {
            lline(-ex - 3.5f, ey + 3.0f - (float)d, -ex + 2.5f, ey - (float)d, k);
            lline(-ex + 2.5f, ey - (float)d, -ex - 3.5f, ey - 3.0f - (float)d, k);
            lline(ex + 3.5f, ey + 3.0f - (float)d, ex - 2.5f, ey - (float)d, k);
            lline(ex - 2.5f, ey - (float)d, ex + 3.5f, ey - 3.0f - (float)d, k);
        }
    } else if (asleep) {
        eye_closed(-ex, ey, true);
        eye_closed(ex, ey, true);
    } else if (ouch) {
        uint16_t k = gfx_rgb(34, 26, 52);
        lline(-ex - 2.5f, ey - 2.5f, -ex + 2.5f, ey + 2.5f, k);
        lline(-ex - 2.5f, ey + 2.5f, -ex + 2.5f, ey - 2.5f, k);
        lline(ex - 2.5f, ey - 2.5f, ex + 2.5f, ey + 2.5f, k);
        lline(ex - 2.5f, ey + 2.5f, ex + 2.5f, ey - 2.5f, k);
    } else if (M.cry_t > 0) {
        eye_closed(-ex, ey, false);
        eye_closed(ex, ey, false);
    } else if (dz || M.ev == EV_SPIN || M.trip_t > 0) {
        eye_open(-ex, ey, 4.8f, true, false);
        eye_open(ex, ey, 4.8f, true, false);
    } else if (blink || sneeze || yawn || eating) {
        eye_closed(-ex, ey, yawn || eating);
        eye_closed(ex, ey, yawn || eating);
    } else {
        bool wide = surprised || M.caf >= 2 || zd > 0.25f;
        eye_open(-ex, ey, 5.0f, false, wide);
        eye_open(ex, ey, 5.0f, false, wide);
    }
    if (!asleep && !ouch && !dz && sad && !happy) {
        lline(-ex - 3.5f, ey + 7.0f, -ex + 2.0f, ey + 5.5f, gfx_rgb(60, 36, 64));
        lline(ex + 3.5f, ey + 7.0f, ex - 2.0f, ey + 5.5f, gfx_rgb(60, 36, 64));
    }
    if (s_hat == 6 && !asleep) { // shades
        uint16_t k = gfx_rgb(20, 20, 28);
        ccircle(-ex, ey, 6, k);
        ccircle(ex, ey, 6, k);
        lline(-ex, ey, ex, ey, k);
        lline(-ex, ey + 1, ex, ey + 1, k);
        ccircle(-ex - 2.0f, ey + 2, 1, gfx_rgb(150, 190, 255));
    }
    if (gog) { // strap around the head and a glint on the lenses
        uint16_t rim = gfx_rgb(34, 48, 78);
        lline(-ex - 7.0f, ey, -14.5f, ey - 1.0f, rim);
        lline(ex + 7.0f, ey, 14.5f, ey - 1.0f, rim);
        ccircle(-ex - 3.0f, ey + 3.5f, 1, gfx_rgb(255, 255, 255));
        ccircle(ex - 3.0f, ey + 3.5f, 1, gfx_rgb(255, 255, 255));
    }
    // blush
    ccircle(-12.0f, -2.5f, 3, gfx_blend(body, pink, happy || eating || M.alc > 0 ? 230 : 120));
    ccircle(12.0f, -2.5f, 3, gfx_blend(body, pink, happy || eating || M.alc > 0 ? 230 : 120));
    // nose + mouth
    uint16_t dk = gfx_rgb(60, 36, 64);
    if (!asleep && !press) ccircle(0, -1.5f, 1, gfx_rgb(214, 96, 120));
    if (press) { // flattened wavy mouth + breath fog on the glass
        float px = -5.0f, py = -6.0f;
        for (int i = 1; i <= 8; i++) {
            float nx = -5.0f + 10.0f * (float)i / 8.0f;
            float ny = -6.0f + 0.9f * sinf((float)i * 1.7f + M.anim * 6.0f);
            lline(px, py, nx, ny, dk);
            px = nx; py = ny;
        }
        int fx, fy;
        P(0, -7.0f, &fx, &fy);
        int fr = 8 + (int)(3.0f * (0.5f + 0.5f * sinf(M.anim * 3.0f)));
        for (int t = 0; t < 3; t++) {
            gfx_draw_circle(fx, fy, sr((float)fr * 1.6f) + t, gfx_blend(body, gfx_rgb(255, 255, 255), 90));
            gfx_draw_circle(fx - sr(6.0f), fy + sr(3.0f), sr((float)fr * 0.8f) + t, gfx_blend(body, gfx_rgb(255, 255, 255), 60));
        }
    } else if (asleep) {
        mouth_arc(0, 1.0f, 2.0f, -5.5f);
    } else if (eating) {
        float o = 1.5f + 1.5f * (0.5f + 0.5f * sinf(M.anim * 24.0f));
        ccircle(0, -6.0f, (int)o, dk);
    } else if (yawn || sneeze) {
        ccircle(0, -6.0f, 4, dk);
        ccircle(0, -7.5f, 2, gfx_rgb(250, 130, 150));
    } else if (sing) {
        float o = 2.0f + 1.5f * (0.5f + 0.5f * sinf(M.anim * 7.0f));
        ccircle(0, -6.0f, (int)o, dk);
    } else if (surprised) {
        ccircle(0, -6.0f, 3, dk);
    } else if (dz) {
        float px = -4, py = -6;
        for (int i = 1; i <= 6; i++) {
            float nx = -4.0f + 8.0f * (float)i / 6.0f;
            float ny = -6.0f + 1.6f * sinf(nx * 1.6f + M.anim * 10.0f);
            lline(px, py, nx, ny, dk);
            px = nx; py = ny;
        }
    } else if (ouch) {
        mouth_arc(0, -3.0f, 3.5f, -8.0f);
    } else if (M.trip_t > 0) {
        ccircle(0, -6.0f, 3, dk);
        ccircle(0, -7.0f, 1, gfx_rgb(250, 130, 150));
    } else if (sad && !happy) {
        mouth_arc(0, -2.5f, 3.0f, -7.5f);
    } else if (happy) {
        mouth_arc(-2.4f, 2.4f, 2.4f, -4.5f); // cat mouth "w", bigger when happy
        mouth_arc(2.4f, 2.4f, 2.4f, -4.5f);
    } else {
        mouth_arc(-2.0f, 1.4f, 2.0f, -4.5f);
        mouth_arc(2.0f, 1.4f, 2.0f, -4.5f);
    }
    if (M.working && !press) { // hammer (house) or shovel (plants) in his hand
        float tw = sinf(M.anim * 14.0f) * 3.0f;
        uint16_t hd = gfx_rgb(120, 84, 50), mt = gfx_rgb(160, 164, 176);
        if (M.b_task == TASK_HOUSE) {
            lline(17.0f, 2.0f - tw, 17.0f, 11.0f - tw, hd);
            ccircle(15.5f, 12.0f - tw, 2, mt);
            ccircle(18.5f, 12.0f - tw, 2, mt);
        } else {
            lline(17.0f, 6.0f - tw, 17.0f, -4.0f - tw, hd);
            ccircle(17.0f, -5.0f - tw, 2, mt);
        }
    }
    if (M.cry_t > 0 && !press) { // tears streaming down
        uint16_t tc = gfx_rgb(120, 190, 255);
        for (int e = -1; e <= 1; e += 2) {
            for (int k = 0; k < 3; k++) {
                float ph = fmodf(M.anim * 1.8f + (float)k * 0.33f + (e > 0 ? 0.15f : 0.0f), 1.0f);
                int tx, ty;
                P((float)e * 8.0f, 1.0f - ph * 12.0f, &tx, &ty);
                gfx_fill_circle(tx, ty, 1, tc);
            }
        }
    }
    if (M.drink_t > 0 && !press) { // the mug travels up to his mouth and back down
        float p = 1.0f - M.drink_t / 1.3f;
        float lift = sinf(p * 3.14159f);
        int mx, my;
        P(17.0f - 10.0f * lift, -2.0f - 3.0f * lift, &mx, &my);
        bool coffee = M.drink_kind == 0;
        uint16_t cup = coffee ? gfx_rgb(240, 240, 244) : gfx_rgb(236, 176, 40);
        gfx_fill_rect(mx - 4, my - 5, 8, 10, cup);
        gfx_fill_rect(mx + 4, my - 3, 3, 6, cup);
        gfx_fill_rect(mx + 5, my - 2, 1, 4, gfx_rgb(40, 30, 30));
        if (coffee) {
            gfx_fill_rect(mx - 3, my - 4, 6, 2, gfx_rgb(110, 70, 38));
            int w = (int)(M.anim * 8.0f) & 1;
            gfx_vline(mx - 2 + w, my - 9, 3, gfx_rgb(190, 196, 210));
            gfx_vline(mx + 1 - w, my - 10, 3, gfx_rgb(190, 196, 210));
        } else {
            gfx_fill_rect(mx - 4, my - 7, 8, 3, gfx_rgb(250, 250, 250));
        }
    }
    s_lth = 0;
    s_lift = 0.0f;
    (void)ph;
}

static void draw_structures(void) {
    if (!M.b_armed && M.ruin_t <= 0) return;
    float fall = M.ruin_t > 0 ? M.ruin_t / 0.9f : 1.0f; // collapsing after the ruin
    int w = M.b_wall;
    bool night = phase_now() == PH_NIGHT;
    for (int i = 0; i < NSTR; i++) {
        const bstr_t *s = &s_str[i];
        if (s->kind == K_NONE) continue;
        float p = site_p(w, s->t);
        if (s->kind == K_TREE) {
            float g = clampf(s->age / 480.0f, 0.0f, 1.0f);
            float ht = (3.0f + 17.0f * g) * fall, rc = (2.0f + 9.0f * g) * fall, tw = 1.0f + 1.5f * g;
            brect(w, p - tw, p + tw, 0.0f, ht, gfx_rgb(110, 72, 40));
            bcirc(w, p, ht + rc * 0.5f, rc, gfx_rgb(58, 150, 72));
            bcirc(w, p - rc * 0.45f, ht + rc * 0.2f, rc * 0.7f, gfx_rgb(78, 176, 88));
            bcirc(w, p + rc * 0.45f, ht + rc * 0.25f, rc * 0.65f, gfx_rgb(46, 128, 62));
        } else if (s->kind == K_FLOWER) {
            float g = clampf(s->age / 180.0f, 0.0f, 1.0f);
            float sh = (3.0f + 8.0f * g) * fall;
            uint16_t hc = (i % 3 == 0) ? gfx_rgb(255, 130, 170) : ((i % 3 == 1) ? gfx_rgb(255, 214, 80) : gfx_rgb(190, 140, 255));
            brect(w, p - 0.5f, p + 0.5f, 0.0f, sh, gfx_rgb(70, 160, 80));
            bcirc(w, p, sh + 1.0f, (1.0f + 2.0f * g) * fall, hc);
        } else { // house
            float pr = s->age;
            float f = fall;
            brect(w, p - 17.0f, p + 17.0f, 0.0f, 2.0f * f, gfx_rgb(130, 134, 146)); // foundation
            float wh = 22.0f * clampf((pr - 0.15f) / 0.45f, 0.0f, 1.0f) * f;
            if (wh > 0.5f) brect(w, p - 14.0f, p + 14.0f, 2.0f * f, 2.0f * f + wh, gfx_rgb(214, 176, 126)); // walls
            float rows = 9.0f * clampf((pr - 0.6f) / 0.3f, 0.0f, 1.0f);
            for (int r = 0; r < (int)(rows + 0.5f); r++) { // roof: shrinking rows
                float hw = 18.0f - 2.0f * (float)r;
                float h0 = (24.0f + 2.0f * (float)r) * f;
                brect(w, p - hw, p + hw, h0, h0 + 2.0f * f, gfx_rgb(176, 70, 60));
            }
            if (pr >= 0.9f) {
                brect(w, p - 3.0f, p + 3.0f, 2.0f * f, 12.0f * f, gfx_rgb(110, 72, 40)); // door
                brect(w, p + 7.0f, p + 11.0f, 12.0f * f, 17.0f * f, night ? gfx_rgb(255, 214, 110) : gfx_rgb(190, 225, 255)); // window
                brect(w, p - 12.0f, p - 8.0f, 30.0f * f, 38.0f * f, gfx_rgb(120, 124, 136)); // chimney
            }
        }
    }
}

static void draw_item(const item_t *it) {
    int x = (int)it->x, y = (int)it->y;
    switch (it->type) {
        case IT_COOKIE:
            gfx_fill_circle(x, y, 6, gfx_rgb(214, 164, 92));
            gfx_draw_circle(x, y, 6, gfx_rgb(150, 104, 52));
            gfx_pixel(x - 2, y - 2, gfx_rgb(70, 40, 24));
            gfx_pixel(x + 2, y, gfx_rgb(70, 40, 24));
            gfx_pixel(x - 1, y + 3, gfx_rgb(70, 40, 24));
            gfx_pixel(x + 3, y - 3, gfx_rgb(70, 40, 24));
            break;
        case IT_BALL:
            gfx_fill_circle(x, y, 6, gfx_rgb(251, 113, 133));
            gfx_hline(x - 5, y, 11, gfx_rgb(255, 255, 255));
            gfx_hline(x - 4, y + 1, 9, gfx_rgb(255, 255, 255));
            gfx_pixel(x - 2, y - 3, gfx_rgb(255, 210, 220));
            break;
        case IT_STAR: {
            uint16_t c = gfx_rgb(255, 226, 80);
            float rot = s_sim_t * 2.0f;
            for (int i = 0; i < 5; i++) {
                float a = rot + (float)i * 1.2566f;
                gfx_line(x, y, x + (int)(cosf(a) * 7), y + (int)(sinf(a) * 7), c);
            }
            gfx_fill_circle(x, y, 3, c);
            break;
        }
        default:
            gfx_fill_rect(x - 2, y + 1, 5, 5, gfx_rgb(245, 235, 215));
            gfx_fill_circle(x, y - 1, 5, gfx_rgb(220, 50, 70));
            gfx_pixel(x - 2, y - 3, gfx_rgb(255, 255, 255));
            gfx_pixel(x + 2, y - 1, gfx_rgb(255, 255, 255));
            break;
    }
}

static void draw_particles(void) {
    for (int i = 0; i < NPART; i++) {
        const part_t *p = &s_part[i];
        if (p->life <= 0) continue;
        int x = (int)p->x, y = (int)p->y;
        if (x < AX || x > AX + AW || y < AY || y > AY + AH) continue;
        float t = p->life / p->max;
        switch (p->type) {
            case P_HEART:
                gfx_fill_rect(x - 2, y - 2, 2, 2, p->color);
                gfx_fill_rect(x + 1, y - 2, 2, 2, p->color);
                gfx_fill_rect(x - 2, y, 5, 2, p->color);
                gfx_fill_rect(x - 1, y + 2, 3, 1, p->color);
                gfx_pixel(x, y + 3, p->color);
                break;
            case P_NOTE:
                gfx_fill_circle(x, y + 3, 2, p->color);
                gfx_vline(x + 1, y - 5, 8, p->color);
                gfx_line(x + 1, y - 5, x + 4, y - 3, p->color);
                break;
            case P_BUBBLE:
                gfx_draw_circle(x, y, 2 + (int)((1.0f - t) * 2.0f), p->color);
                break;
            case P_Z:
                gfx_text(x, y, "z", p->color, t > 0.5f ? 2 : 1);
                break;
            case P_PUFF:
                gfx_draw_circle(x, y, 2 + (int)((1.0f - t) * 5.0f), p->color);
                break;
            case P_DROP:
                gfx_vline(x, y, 3, p->color);
                break;
            case P_CRUMB:
            case P_SNOW:
                gfx_fill_rect(x, y, 2, 2, p->color);
                break;
            case P_STAR:
                gfx_hline(x - 2, y, 5, p->color);
                gfx_vline(x, y - 2, 5, p->color);
                break;
            default: // spark
                gfx_pixel(x, y, p->color);
                gfx_pixel(x - 1, y, p->color);
                gfx_pixel(x + 1, y, p->color);
                gfx_pixel(x, y - 1, p->color);
                gfx_pixel(x, y + 1, p->color);
                break;
        }
    }
}

// ---------------------------------------------------------------- surprise events: scenery and sprites
// Sprites use the local frame of the room: x = sideways (u), y = up from the floor (h).
static struct { float x, y, rux, ruy, scx, scy, lift; int lth; } s_sv;

static void spr_begin(float u, float h) {
    s_sv.x = M.x; s_sv.y = M.y; s_sv.rux = s_rux; s_sv.ruy = s_ruy; s_sv.scx = s_scx; s_sv.scy = s_scy; s_sv.lift = s_lift; s_sv.lth = s_lth;
    int x, y;
    room_pt(u, h, &x, &y);
    M.x = (float)x;
    M.y = (float)y;
    s_rux = M.ux; s_ruy = M.uy; s_scx = s_scy = 1.0f; s_lift = 0.0f; s_lth = 0;
}

static void spr_end(void) {
    M.x = s_sv.x; M.y = s_sv.y; s_rux = s_sv.rux; s_ruy = s_sv.ruy; s_scx = s_sv.scx; s_scy = s_sv.scy; s_lift = s_sv.lift; s_lth = s_sv.lth;
}

static void lbox(float x0, float y0, float x1, float y1, uint16_t col) {
    s_lth = 1;
    for (float y = y0; y <= y1; y += 2.0f) lline(x0, y, x1, y, col);
    s_lth = 0;
}

static void spr_ufo(float u, float h, float t, float beam) { // beam = length of the tractor beam, 0 = off
    spr_begin(u, h);
    if (beam > 0) {
        for (int k = -6; k <= 6; k++) lline((float)k * 0.6f, -4.0f, (float)k * 2.4f, -beam, (k & 1) ? gfx_rgb(120, 200, 110) : gfx_rgb(190, 250, 150));
    }
    ccircle(0, 5, 6, gfx_rgb(130, 220, 255));
    for (int k = -3; k <= 3; k++) ccircle((float)k * 4.0f, 0, 5 - abs(k) / 2, gfx_rgb(150, 160, 180));
    for (int k = -1; k <= 1; k++) ccircle((float)k * 8.0f, -1, 1, (((int)(t * 6.0f) + k) & 1) ? gfx_rgb(255, 220, 60) : gfx_rgb(255, 60, 60));
    spr_end();
}

static void spr_cow(float u, float h, float t) {
    spr_begin(u, h);
    const uint16_t wh = gfx_rgb(240, 240, 240), bk = gfx_rgb(30, 30, 34), pk = gfx_rgb(255, 150, 170);
    float sw = sinf(t * 9.0f) * 1.5f;
    lbox(-8, -3, 8, 4, wh);
    for (int i = 0; i < 4; i++) lline(-6.0f + (float)i * 4.0f, -3, -6.0f + (float)i * 4.0f + (i & 1 ? sw : -sw), -9, wh);
    ccircle(11, 3, 3, wh);
    lbox(13, 1, 15, 3, pk);
    lline(10, 6, 9, 9, gfx_rgb(220, 210, 160));
    ccircle(12, 4, 1, bk);
    ccircle(-3, 1, 2, bk);
    ccircle(4, 0, 2, bk);
    lline(-8, 3, -12, 0 + sw, wh);
    ccircle(0, -4, 1, pk);
    spr_end();
}

static void spr_whale(float u, float h, float t, int dir) { // gigantic: about 190 px long
    spr_begin(u, h);
    const float f = (float)dir;
    const uint16_t bl = gfx_rgb(62, 108, 190), dk = gfx_rgb(44, 80, 152), lt = gfx_rgb(172, 202, 240);
    float fl = sinf(t * 1.6f) * 8.0f;
    ccircle(-70.0f * f, 4, 16, bl);
    ccircle(-84.0f * f, 10 + (int)(fl * 0.5f), 12, bl);
    ccircle(-94.0f * f, 22 + (int)fl, 11, bl);
    ccircle(-102.0f * f, 34 + (int)(fl * 1.3f), 9, bl);
    ccircle(-92.0f * f, 8 + (int)fl, 9, bl);
    ccircle(-48.0f * f, -2, 26, bl);
    ccircle(0, 0, 44, bl);
    ccircle(40.0f * f, 4, 34, bl);
    ccircle(10.0f * f, -14, 28, lt);
    ccircle(46.0f * f, -9, 20, lt);
    ccircle(-22.0f * f, -12, 22, lt);
    ccircle(18.0f * f, -34 - (int)(fl * 0.3f), 10, dk);
    ccircle(6.0f * f, -42 - (int)(fl * 0.4f), 8, dk);
    s_lth = 1;
    lline(74.0f * f, -2, 50.0f * f, -15, dk);
    s_lth = 0;
    ccircle(56.0f * f, 16, 5, gfx_rgb(255, 255, 255));
    ccircle(57.0f * f, 16, 2, gfx_rgb(20, 30, 60));
    spr_end();
}

static void spr_ghost(float u, float h, float t) {
    spr_begin(u, h);
    const uint16_t g = gfx_rgb(190, 200, 255);
    ccircle(0, 3, 8, g);
    lbox(-8, -6, 8, 3, g);
    for (int k = -1; k <= 1; k++) ccircle((float)k * 5.5f, -7.0f + 1.5f * sinf(t * 7.0f + (float)k * 2.0f), 3, g);
    ccircle(-3, 5, 2, gfx_rgb(10, 10, 30));
    ccircle(3, 5, 2, gfx_rgb(10, 10, 30));
    ccircle(0, 0, 2, gfx_rgb(10, 10, 30));
    spr_end();
}

static void spr_drone(float u, float h, float t, bool pkg) {
    spr_begin(u, h);
    const uint16_t dk = gfx_rgb(70, 76, 90);
    lbox(-7, -2, 7, 2, dk);
    for (int s = -1; s <= 1; s += 2) {
        lline((float)s * 7, 2, (float)s * 10, 5, dk);
        float w = (((int)(t * 20.0f)) & 1) ? 6.0f : 3.0f;
        lline((float)s * 10 - w, 6, (float)s * 10 + w, 6, gfx_rgb(190, 200, 215));
    }
    ccircle(0, 0, 1, gfx_rgb(255, 60, 60));
    if (pkg) {
        lline(-3, -2, -3, -5, dk);
        lline(3, -2, 3, -5, dk);
        lbox(-5, -11, 5, -5, gfx_rgb(190, 140, 80));
        lline(0, -11, 0, -5, gfx_rgb(230, 210, 170));
    }
    spr_end();
}

static void spr_robot(float t) {
    const bool tele = H.rs == RS_TELE, strike = H.rs == RS_STRIKE, stun = H.rs == RS_STUN, dead = H.rs == RS_DEAD;
    if (dead && H.a > 1.6f) { // final explosion
        float r = (H.a - 1.6f) * 48.0f;
        if (r < 40.0f) {
            spr_begin(H.ru, 20);
            ccircle(0, 0, (int)r, gfx_rgb(255, 120, 30));
            ccircle(0, 0, (int)(r * 0.6f), gfx_rgb(255, 230, 90));
            spr_end();
        }
        return;
    }
    float lunge = strike ? -26.0f * sinf(3.14159f * clampf(H.a / 0.3f, 0.0f, 1.0f)) : 0.0f;
    float shake = dead ? sinf(t * 70.0f) * 2.0f : 0.0f;
    spr_begin(H.ru + lunge + shake, 0);
    const uint16_t body = H.flash > 0 ? gfx_rgb(255, 255, 255) : gfx_rgb(150, 160, 178), dk = gfx_rgb(86, 94, 110);
    const uint16_t eye = (tele || strike) ? gfx_rgb(255, 40, 40) : (stun ? gfx_rgb(90, 90, 100) : gfx_rgb(80, 230, 255));
    float bob = (H.rs == RS_IN || H.rs == RS_IDLE) ? sinf(t * 7.0f) * 1.2f : 0.0f;
    lbox(-7, 0, -3, 8, dk);
    lbox(3, 0, 7, 8, dk);
    lbox(-9, 8, 9, 26.0f + bob, body);
    lbox(-5, 12, 5, 18, dk);
    ccircle(0, 15, 2, (((int)(t * 4.0f)) & 1) ? eye : dk);
    lbox(-7, 27.0f + bob, 7, 37.0f + bob, body);
    ccircle(-3, 32.0f + bob, 2, eye);
    ccircle(3, 32.0f + bob, 2, eye);
    lline(0, 37.0f + bob, 0, 43.0f + bob, dk);
    ccircle(0, 44.0f + bob, 2, (((int)(t * 5.0f)) & 1) ? gfx_rgb(255, 60, 60) : dk);
    lline(9, 22, 13, 16, dk);
    if (strike) {
        lline(-9, 22, -26, 21, body);
        ccircle(-27, 21, 4, eye);
    } else if (tele) {
        lline(-9, 22, -13, 36, body);
        ccircle(-13, 37, 3, eye);
    } else {
        lline(-9, 22, -14, 16, dk);
    }
    if (stun) {
        for (int i = 0; i < 3; i++) {
            float a = t * 6.0f + (float)i * 2.09f;
            ccircle(cosf(a) * 9.0f, 48.0f + sinf(a) * 2.5f, 1, gfx_rgb(255, 230, 90));
        }
    }
    spr_end();
}

static void spr_rocket(float u, float h, float flame) { // flame 0..1
    spr_begin(u, h);
    lbox(-4, 0, 4, 24, gfx_rgb(235, 235, 240));
    lbox(-4, 12, 4, 15, gfx_rgb(220, 50, 60));
    lline(-4, 24, 0, 33, gfx_rgb(220, 50, 60));
    lline(4, 24, 0, 33, gfx_rgb(220, 50, 60));
    lline(-3, 24, 0, 31, gfx_rgb(220, 50, 60));
    lline(3, 24, 0, 31, gfx_rgb(220, 50, 60));
    ccircle(0, 19, 2, gfx_rgb(120, 220, 255));
    lline(-4, 6, -9, 0, gfx_rgb(220, 50, 60));
    lline(4, 6, 9, 0, gfx_rgb(220, 50, 60));
    lline(-9, 0, -9, 7, gfx_rgb(220, 50, 60));
    lline(9, 0, 9, 7, gfx_rgb(220, 50, 60));
    if (flame > 0) {
        float fl = 6.0f + flame * 22.0f + frand(0, 5);
        lline(-3, 0, 0, -fl, gfx_rgb(255, 120, 30));
        lline(3, 0, 0, -fl, gfx_rgb(255, 120, 30));
        lline(-1, 0, 0, -fl * 0.7f, gfx_rgb(255, 230, 90));
        lline(1, 0, 0, -fl * 0.7f, gfx_rgb(255, 230, 90));
    }
    spr_end();
}

static void spr_boulder(float u) {
    spr_begin(u, 0);
    ccircle(0, 13, 13, gfx_rgb(110, 108, 116));
    ccircle(-4, 16, 5, gfx_rgb(134, 132, 142));
    ccircle(5, 8, 3, gfx_rgb(86, 84, 94));
    spr_end();
}

static void spr_chest(float u, bool open, float t) {
    spr_begin(u, 0);
    const uint16_t wd = gfx_rgb(140, 88, 40), gd = gfx_rgb(255, 210, 60);
    lbox(-9, 0, 9, 9, wd);
    lline(-9, 5, 9, 5, gd);
    if (open) {
        lbox(-9, 9, 9, 12, gd);
        lline(-9, 12, -11, 20, wd);
        lline(9, 12, 11, 20, wd);
        for (int i = 0; i < 3; i++) lline(-5.0f + (float)i * 5.0f, 12.0f + 3.0f * sinf(t * 8.0f + (float)i), -5.0f + (float)i * 5.0f, 12.0f + 8.0f * sinf(t * 8.0f + (float)i), gfx_rgb(255, 255, 160));
    } else {
        lbox(-9, 9, 9, 13, wd);
        lline(-9, 13, 9, 13, gd);
        ccircle(0, 9, 2, gd);
    }
    spr_end();
}

static void spr_bandit(float u, float t, bool gun, bool dead) {
    spr_begin(u, 0);
    const uint16_t gr = gfx_rgb(60, 170, 80), hat = gfx_rgb(130, 84, 40);
    lbox(-4, 0, 4, 24, gr);
    lbox(-9, 10, -4, 13, gr);
    lbox(-9, 13, -6, 19, gr);
    lbox(4, 8, 9, 11, gr);
    lbox(7, 11, 9, 16, gr);
    lbox(-8, 25, 8, 26, hat);
    lbox(-4, 27, 4, 31, hat);
    if (dead) {
        lline(-3, 19, -1, 21, gfx_rgb(20, 20, 20)); lline(-3, 21, -1, 19, gfx_rgb(20, 20, 20));
        lline(1, 19, 3, 21, gfx_rgb(20, 20, 20)); lline(1, 21, 3, 19, gfx_rgb(20, 20, 20));
    } else {
        ccircle(-2, 20, 1, gfx_rgb(20, 20, 20));
        ccircle(2, 20, 1, gfx_rgb(20, 20, 20));
        lline(-2, 15, 2, 15, gfx_rgb(20, 20, 20));
    }
    if (gun) { lline(-5, 14, -16, 15, gfx_rgb(40, 40, 46)); lbox(-18, 14, -15, 16, gfx_rgb(40, 40, 46)); }
    (void)t;
    spr_end();
}

static void spr_monster(float u, bool awake, float t) {
    spr_begin(u + (awake ? sinf(t * 50.0f) * 1.5f : 0.0f), 0);
    const uint16_t pu = gfx_rgb(120, 70, 170);
    ccircle(0, 18, 18, pu);
    ccircle(-12, 33, 4, pu);
    ccircle(12, 33, 4, pu);
    if (awake) {
        ccircle(-6, 22, 4, gfx_rgb(255, 255, 255));
        ccircle(6, 22, 4, gfx_rgb(255, 255, 255));
        ccircle(-6, 22, 2, gfx_rgb(220, 30, 30));
        ccircle(6, 22, 2, gfx_rgb(220, 30, 30));
        lbox(-8, 8, 8, 13, gfx_rgb(40, 10, 30));
        for (int k = -6; k <= 6; k += 4) lline((float)k, 13, (float)k + 1, 10, gfx_rgb(255, 255, 255));
    } else {
        lline(-9, 22, -3, 21, gfx_rgb(30, 14, 50));
        lline(3, 21, 9, 22, gfx_rgb(30, 14, 50));
        ccircle(0, 12, 2, gfx_rgb(30, 14, 50));
    }
    spr_end();
}

static void spr_pad(float u, bool lit, uint16_t col) {
    spr_begin(u, 0);
    lbox(-11, 0, 11, 8, lit ? col : gfx_blend(0, col, 70));
    lline(-11, 8, 11, 8, col);
    spr_end();
}

static void spr_planet(int cx, int cy, int r) {
    gfx_fill_circle(cx, cy, r, gfx_rgb(190, 90, 70));
    gfx_fill_circle(cx - r / 3, cy - r / 4, r / 4, gfx_rgb(160, 70, 56));
    gfx_fill_circle(cx + r / 3, cy + r / 3, r / 5, gfx_rgb(214, 120, 90));
    gfx_line(cx - r - 8, cy + r / 3 + 3, cx + r + 8, cy - r / 3 - 3, gfx_rgb(230, 200, 150));
    gfx_line(cx - r - 8, cy + r / 3 + 4, cx + r + 8, cy - r / 3 - 2, gfx_rgb(200, 170, 120));
}

// the scene paints its own backdrop (night sky / dark room)
static bool hp_scene_bg(uint16_t *bg) {
    if (H.id == HP_NONE) return false;
    if (H.id == HP_GHOST) {
        bool flick = H.ph == 0 && fmodf(H.t * 6.0f, 1.0f) < 0.3f;
        *bg = flick ? gfx_rgb(28, 28, 46) : gfx_rgb(5, 5, 14);
        if (H.ph == 1 && H.cnt == 1 && H.t < 9.7f) *bg = gfx_rgb(200, 200, 230);
        return H.ph <= 1;
    }
    if ((H.id == HP_SPACE || H.id == HP_METEOR) && H.ph >= 1) { *bg = gfx_rgb(5, 7, 24); return true; }
    return false;
}

static void draw_scene_bg(void) {
    if (H.id == HP_GHOST) { // glowing eyes out in the dark
        for (int i = 0; i < 4; i++) {
            if ((((int)(H.t * 1.3f) + i) % 4) == 0) continue;
            int x = 14 + (i * 37) % (SW - 28), y = LID + 30 + (i * 71) % (AH - 60);
            gfx_pixel(x, y, gfx_rgb(255, 220, 60));
            gfx_pixel(x + 5, y, gfx_rgb(255, 220, 60));
        }
        return;
    }
    // stars drifting slowly
    for (int i = 0; i < 44; i++) {
        uint32_t hh = (uint32_t)(i + 3) * 2654435761u;
        hh ^= hh >> 15;
        float sp = 2.0f + (float)(hh % 5);
        int x = (int)fmodf((float)(hh % SW) + H.t * sp * 0.4f, (float)SW);
        int y = AY + (int)fmodf((float)((hh >> 8) % AH) + H.t * sp, (float)AH);
        uint16_t c = ((hh >> 20) & 3) == 0 && (((int)(H.t * 3.0f) + i) & 1) ? gfx_rgb(90, 96, 130) : gfx_rgb(200, 205, 235);
        gfx_pixel(x, y, c);
        if ((hh & 7) == 0) { gfx_pixel(x + 1, y, c); gfx_pixel(x, y + 1, c); }
    }
    if (H.id == HP_SPACE) spr_planet(SW - 34, AY + 74, 24);
}

// the inside of his house: replaces the whole backdrop while he is in there
static void draw_interior(void) {
    const float tr = room_half(), top = room_top(), hf = hour_eff();
    const bool night = phase_now() == PH_NIGHT;
    const wx_t w = wx_eff();
    const float hm = clampf(top * 0.45f, 56.0f, 100.0f); // wall decorations hang around this height
    const uint16_t wall = night ? gfx_rgb(72, 56, 66) : gfx_rgb(224, 192, 142);
    const uint16_t wall2 = night ? gfx_rgb(62, 48, 58) : gfx_rgb(208, 174, 126);
    const uint16_t wood = night ? gfx_rgb(78, 52, 34) : gfx_rgb(130, 86, 50);
    const uint16_t wood2 = night ? gfx_rgb(62, 40, 26) : gfx_rgb(104, 68, 38);
    gfx_fill_rect(AX, AY, AW, AH, wall);
    for (float u = -tr; u <= tr; u += 14.0f) {
        spr_begin(u, 0);
        lline(0, 12, 0, top, wall2);
        spr_end();
    }
    // cracks from being shaken
    if (M.hs_cr >= 1) {
        const uint16_t ck = gfx_rgb(58, 40, 32);
        spr_begin(0.1f * tr, hm + 34.0f);
        lline(0, 0, -4, -8, ck); lline(-4, -8, 2, -15, ck); lline(2, -15, -3, -24, ck); lline(-3, -24, 1, -30, ck);
        spr_end();
        if (M.hs_cr >= 2) {
            spr_begin(0.62f * tr, hm - 30.0f);
            lline(0, 20, 5, 12, ck); lline(5, 12, -2, 5, ck); lline(-2, 5, 4, -4, ck); lline(4, -4, -1, -12, ck); lline(-2, 5, -9, 1, ck); lline(-9, 1, -11, -7, ck);
            spr_end();
        }
        if (M.hs_cr >= 3) {
            spr_begin(-0.5f * tr, top - 14.0f);
            lline(0, 0, 14, -6, ck); lline(14, -6, 22, 2, ck); lline(22, 2, 36, -8, ck); lline(36, -8, 46, -2, ck); lline(14, -6, 12, -22, ck); lline(12, -22, 18, -34, ck);
            lline(36, -8, 40, -24, ck); lline(40, -24, 34, -38, ck);
            spr_end();
            for (int i = 0; i < 4; i++) { // plaster dust
                spr_begin(-0.2f * tr + (float)i * 0.25f * tr, 14.0f + fmodf(s_sim_t * 30.0f + (float)i * 23.0f, 60.0f));
                ccircle(0, 0, 1, gfx_rgb(238, 232, 220));
                spr_end();
            }
        }
    }
    // floor and baseboard
    spr_begin(0, 0);
    lbox(-tr - 4, 0, tr + 4, 8, wood);
    for (float u = -tr; u <= tr; u += 18.0f) lline(u, 0, u, 8, wood2);
    lbox(-tr - 4, 8, tr + 4, 11, wood2);
    spr_end();
    // window with the weather outside
    const float uw = -0.42f * tr;
    uint16_t sky = night ? gfx_rgb(16, 20, 48) : (w.clouds >= 3 ? gfx_rgb(150, 160, 178) : gfx_rgb(130, 196, 244));
    if (M.flash > 0.22f) sky = gfx_rgb(232, 236, 255);
    spr_begin(uw, hm);
    lbox(-16, -16, 16, 16, gfx_rgb(240, 236, 224));
    lbox(-13, -13, 13, 13, sky);
    if (night) {
        ccircle(6, 7, 3, gfx_rgb(238, 238, 210));
        ccircle(8, 8, 3, sky);
    } else if (w.clouds < 3) {
        ccircle(6, 7, 3, gfx_rgb(255, 226, 100));
    }
    if (w.clouds) ccircle(-5, 5, 4, night ? gfx_rgb(50, 56, 80) : gfx_rgb(236, 240, 248));
    if (w.precip && w.precip != 3) {
        for (int i = 0; i < 4; i++) lline(-10.0f + (float)i * 6.0f, 11.0f - fmodf(s_sim_t * 40.0f + (float)i * 9.0f, 22.0f), -11.0f + (float)i * 6.0f, 8.0f - fmodf(s_sim_t * 40.0f + (float)i * 9.0f, 22.0f), gfx_rgb(140, 196, 255));
    }
    lline(0, -13, 0, 13, gfx_rgb(240, 236, 224));
    lline(-13, 0, 13, 0, gfx_rgb(240, 236, 224));
    lbox(-21, -18, -15, 18, gfx_rgb(184, 64, 78));
    lbox(15, -18, 21, 18, gfx_rgb(184, 64, 78));
    spr_end();
    // bed under the window
    spr_begin(uw, 0);
    lbox(-22, 8, 22, 14, wood);
    lbox(-25, 8, -21, 32, wood2);
    lbox(-20, 14, 21, 19, night ? gfx_rgb(50, 76, 130) : gfx_rgb(84, 126, 206));
    lbox(-19, 19, -8, 23, gfx_rgb(240, 240, 244));
    spr_end();
    // clock showing the real time
    spr_begin(0.3f * tr, hm + 14.0f);
    ccircle(0, 0, 9, wood2);
    ccircle(0, 0, 8, gfx_rgb(250, 248, 240));
    float am = fmodf(hf, 1.0f) * 6.2832f, ah = fmodf(hf, 12.0f) / 12.0f * 6.2832f;
    lline(0, 0, sinf(am) * 6.0f, cosf(am) * 6.0f, gfx_rgb(40, 36, 36));
    lline(0, 0, sinf(ah) * 4.0f, cosf(ah) * 4.0f, gfx_rgb(40, 36, 36));
    spr_end();
    // picture
    spr_begin(0.62f * tr, hm - 8.0f);
    lbox(-8, -9, 8, 9, wood2);
    lbox(-6, -7, 6, 7, gfx_rgb(120, 190, 150));
    ccircle(2, 3, 2, gfx_rgb(255, 226, 100));
    lline(-6, -3, 0, 2, gfx_rgb(60, 130, 80));
    lline(0, 2, 6, -4, gfx_rgb(60, 130, 80));
    spr_end();
    // plant
    spr_begin(0.38f * tr, 0);
    lbox(-5, 8, 5, 17, gfx_rgb(176, 96, 64));
    ccircle(-4, 22, 4, gfx_rgb(60, 150, 72));
    ccircle(3, 24, 5, gfx_rgb(78, 176, 88));
    ccircle(0, 29, 4, gfx_rgb(46, 128, 62));
    spr_end();
    // lamp (it glows at night)
    spr_begin(0.82f * tr, 0);
    if (night) {
        ccircle(0, 54, 22, gfx_blend(wall, gfx_rgb(255, 220, 120), 50));
        ccircle(0, 54, 14, gfx_blend(wall, gfx_rgb(255, 220, 120), 90));
    }
    lbox(-5, 8, 5, 10, wood2);
    lline(0, 10, 0, 50, wood2);
    lbox(-7, 50, 7, 58, gfx_rgb(250, 222, 140));
    spr_end();
}

static void draw_curtain(void) { // closes like a door while he goes in or comes out
    if (M.hs_f <= 0.01f) return;
    const int hh = (int)(M.hs_f * AH * 0.5f + 0.5f);
    gfx_fill_rect(0, AY, SW, hh, 0);
    gfx_fill_rect(0, AY + AH - hh, SW, hh, 0);
}

static void draw_banner(void) {
    if (!s_bn[0] && !s_bs[0]) return;
    const int y = M.uy > 0.5f ? SH - 30 : LID;
    const bool ann = H.id != HP_NONE && H.ph == 0;
    uint16_t bg = gfx_blend(gfx_rgb(10, 12, 22), s_bnc, ann ? ((((int)(H.t * 5.0f)) & 1) ? 150 : 70) : 60);
    gfx_fill_rect(0, y, SW, 30, bg);
    gfx_hline(0, y, SW, s_bnc);
    gfx_hline(0, y + 29, SW, s_bnc);
    const uint16_t wh = gfx_rgb(255, 255, 255);
    if (strlen(s_bn) <= 10) {
        gfx_text_centered(y + 2, s_bn, wh, 2);
        gfx_text_centered(y + 19, s_bs, gfx_rgb(214, 220, 236), 1);
    } else {
        gfx_text_centered(y + 5, s_bn, wh, 1);
        gfx_text_centered(y + 17, s_bs, gfx_rgb(214, 220, 236), 1);
    }
}

static void draw_hp_bars(void) {
    if (H.id == HP_NONE || H.ph != 1) return;
    const bool top = M.uy <= 0.5f;
    const int y = top ? LID + 34 : SH - 30 - 10;
    if (H.id == HP_MASH || H.id == HP_HOLD) {
        gfx_fill_round_rect(10, y, SW - 20, 6, 2, COL_CARD);
        if (H.id == HP_MASH) {
            int w = (int)((float)(SW - 20) * clampf(H.b, 0, 1));
            if (w > 0) gfx_fill_round_rect(10, y, w, 6, 2, gfx_rgb(255, 160, 40));
        } else {
            int zx = 10 + (int)((float)(SW - 20) * 4.5f / 7.0f), zw = (int)((float)(SW - 20) * 1.0f / 7.0f);
            gfx_fill_rect(zx, y, zw, 6, gfx_rgb(40, 150, 60));
            int w = (int)((float)(SW - 20) * clampf(H.hold / 7.0f, 0, 1));
            if (H.cnt == 1 && w > 0) gfx_fill_round_rect(10, y, w, 6, 2, gfx_rgb(255, 230, 90));
            gfx_vline(zx + zw / 2, y - 2, 10, gfx_rgb(255, 255, 255));
        }
    } else if (H.id == HP_ROBOT) {
        for (int i = 0; i < 3; i++) {
            int hx = 10 + i * 11;
            uint16_t c = i < H.hp ? gfx_rgb(255, 80, 120) : gfx_rgb(60, 36, 46);
            gfx_fill_rect(hx, y, 3, 3, c);
            gfx_fill_rect(hx + 4, y, 3, 3, c);
            gfx_fill_rect(hx, y + 2, 7, 3, c);
            gfx_fill_rect(hx + 2, y + 5, 3, 2, c);
        }
        for (int i = 0; i < 6; i++) gfx_fill_rect(SW - 10 - (6 - i) * 9, y, 7, 6, i < H.rhp ? gfx_rgb(255, 150, 40) : gfx_rgb(50, 44, 40));
    } else if (H.id == HP_SPACE) {
        for (int i = 0; i < 6; i++) {
            int sx = SW / 2 - 45 + i * 18 + 6;
            uint16_t c = i < H.stars ? gfx_rgb(255, 230, 90) : gfx_rgb(60, 60, 84);
            gfx_hline(sx - 4, y + 3, 9, c);
            gfx_vline(sx, y - 1, 9, c);
            gfx_fill_circle(sx, y + 3, 2, c);
        }
    }
}

// back = behind Matty, front = in front of him
static void draw_happening(bool front) {
    if (H.id == HP_NONE || H.ph == 0) return;
    const float t = H.t;
    const float tr = room_half();
    switch (H.id) {
        case HP_UFO:
            if (front) break;
            if (H.ph == 1) {
                bool beam = t > 4.9f && t < 17.5f;
                if (t < 18.0f && H.c < 128.0f) spr_cow(-30.0f, 9.0f + H.c, t);
                spr_ufo(H.a, H.b, t, beam ? H.b - 6.0f : 0.0f);
            }
            break;
        case HP_METEOR:
            if (!front) break;
            for (int i = 0; i < 6; i++) {
                if (s_met[i].life <= 0) continue;
                spr_begin(s_met[i].u, s_met[i].h);
                lline(0, 0, -s_met[i].vu * 0.05f, -s_met[i].vh * 0.05f, gfx_rgb(255, 255, 255));
                lline(-s_met[i].vu * 0.05f, -s_met[i].vh * 0.05f, -s_met[i].vu * 0.11f, -s_met[i].vh * 0.11f, gfx_rgb(255, 220, 110));
                lline(-s_met[i].vu * 0.11f, -s_met[i].vh * 0.11f, -s_met[i].vu * 0.17f, -s_met[i].vh * 0.17f, gfx_rgb(200, 100, 40));
                ccircle(0, 0, 2, gfx_rgb(255, 255, 230));
                spr_end();
            }
            break;
        case HP_GHOST:
            if (front && H.ph == 1) spr_ghost(H.a, H.b, t);
            break;
        case HP_WHALE:
            if (!front && H.ph == 1) spr_whale(H.a, H.b, t, H.cnt);
            break;
        case HP_PIZZA:
            if (front || H.ph != 1) break;
            {
                float u = 20.0f + (1.0f - H.a) * (tr + 30.0f) + (t > 10.0f ? (t - 10.0f) * (t - 10.0f) * 18.0f : 0.0f);
                spr_drone(u, 120.0f + 4.0f * sinf(t * 3.0f), t, t < 4.0f);
            }
            break;
        case HP_GLITCH:
            if (!front) break;
            if (H.ph == 1) {
                uint32_t sd = (uint32_t)(t * 14.0f) * 2654435761u + 12345u;
                for (int k = 0; k < 7; k++) {
                    sd = sd * 1664525u + 1013904223u;
                    int by = AY + (int)((sd >> 8) % (uint32_t)(AH - 12)), bh = 2 + (int)((sd >> 4) % 12);
                    static const uint16_t gc[5] = {0xF81F, 0x07FF, 0xFFFF, 0x0000, 0xF800};
                    gfx_fill_rect(0, by, SW, bh, gc[(sd >> 20) % 5]);
                }
            }
            break;
        case HP_MASH:
            if (front) break;
            spr_chest(-4.0f, H.ph == 2 && H.ok, t);
            if (H.ru < tr + 40.0f) spr_boulder(H.ru);
            break;
        case HP_HOLD:
            if (front) break;
            if (H.ph == 1) {
                float fl = H.cnt == 1 ? clampf(H.hold / 5.0f, 0.0f, 1.0f) : 0.0f;
                spr_rocket(20.0f + (H.cnt == 1 ? sinf(t * 70.0f) * fl * 1.5f : 0.0f), 0, fl);
            } else if (H.ok) {
                spr_rocket(20.0f, t * t * 70.0f, 1.0f);
            } else if (H.rs == 2) {
                if (t < 1.0f) {
                    spr_begin(20.0f, 14.0f);
                    ccircle(0, 0, (int)(t * 50.0f), gfx_rgb(255, 120, 30));
                    ccircle(0, 0, (int)(t * 30.0f), gfx_rgb(255, 230, 90));
                    spr_end();
                }
            } else {
                spr_rocket(20.0f, 0, 0.1f);
            }
            break;
        case HP_DRAW:
            if (front) break;
            {
                float tw = fmodf(t * 26.0f, 2.0f * tr + 40.0f) - tr - 20.0f;
                spr_begin(tw, 6.0f);
                ccircle(0, 0, 5, gfx_rgb(150, 110, 60));
                lline(-5, 0, 5, 0, gfx_rgb(100, 70, 40));
                lline(0, -5, 0, 5, gfx_rgb(100, 70, 40));
                spr_end();
            }
            spr_bandit(38.0f, t, H.cnt >= 1, H.ph == 2 && H.ok);
            break;
        case HP_STILL:
            if (!front) spr_monster(34.0f, H.cnt == 1, t);
            break;
        case HP_SIMON:
            if (front) break;
            spr_pad(-34.0f, H.c == 0.0f, gfx_rgb(255, 80, 170));
            spr_pad(34.0f, H.c == 1.0f, gfx_rgb(40, 220, 240));
            spr_ufo(0.0f, 100.0f + 4.0f * sinf(t * 2.0f), t, 0.0f);
            break;
        case HP_ROBOT:
            if (front) spr_robot(t);
            break;
        case HP_SPACE:
            if (!front) {
                if (H.ph == 1) {
                    float f = fmodf(t - 10.0f, 17.0f);
                    if (t > 10.0f && f < 7.0f) spr_ufo(-tr - 20.0f + f / 7.0f * (2.0f * tr + 40.0f), 170.0f + 10.0f * sinf(t * 2.0f), t, 0.0f);
                }
                break;
            }
            for (int i = 0; i < 6; i++) {
                if (!s_star[i].on) continue;
                int x = (int)s_star[i].x, y = (int)s_star[i].y;
                int r = 3 + (int)(1.5f * sinf(t * 4.0f + (float)i));
                gfx_fill_circle(x, y, 3, gfx_rgb(255, 230, 90));
                gfx_hline(x - r - 2, y, 2 * r + 5, gfx_rgb(255, 245, 160));
                gfx_vline(x, y - r - 2, 2 * r + 5, gfx_rgb(255, 245, 160));
            }
            if (H.ph == 1) { // helmet and jetpack
                int hx = (int)lroundf(M.x + M.ux * 2.0f), hy = (int)lroundf(M.y + M.uy * 2.0f);
                gfx_draw_circle(hx, hy, 20, gfx_rgb(160, 220, 255));
                gfx_draw_circle(hx, hy, 19, gfx_rgb(90, 150, 200));
                gfx_pixel(hx - 12, hy - 12, gfx_rgb(255, 255, 255));
                gfx_pixel(hx - 11, hy - 13, gfx_rgb(255, 255, 255));
                if (H.punch > 0) {
                    float sp = hypotf(M.vx, M.vy), dx = sp > 5.0f ? -M.vx / sp : -M.ux, dy = sp > 5.0f ? -M.vy / sp : -M.uy;
                    for (int k = -1; k <= 1; k++) {
                        float l = 14.0f + frand(0, 8);
                        gfx_line(hx + (int)(dx * 20.0f) - (int)(dy * (float)k * 3.0f), hy + (int)(dy * 20.0f) + (int)(dx * (float)k * 3.0f),
                                 hx + (int)(dx * (20.0f + l)), hy + (int)(dy * (20.0f + l)), k == 0 ? gfx_rgb(255, 230, 90) : gfx_rgb(255, 120, 30));
                    }
                }
            }
            break;
        default: break;
    }
}

// Which way is up for the text: it turns with the stick (portrait, landscape, upside down), with some hysteresis.
static int bubble_rot(void) {
    static int rot = 0;
    float ax = fabsf(M.ux), ay = fabsf(M.uy);
    bool vert = (rot == 0 || rot == 2);
    if (vert ? ax > ay * 1.3f : ay > ax * 1.3f) vert = !vert;
    rot = vert ? (M.uy < 0 ? 0 : 2) : (M.ux > 0 ? 1 : 3);
    return rot;
}

static void draw_speech(void) {
    if (s_say_t < 0) return;
    int shown = (int)(s_say_t * 24.0f);
    int n1 = (int)strlen(s_l1), n2 = (int)strlen(s_l2);
    int wchars = n1 > n2 ? n1 : n2;
    int bw = wchars * 6 + 10;
    int bh = n2 ? 25 : 15;
    // The bubble is laid out in a local frame (u = reading direction, v = down) that is mapped onto the screen.
    static const int8_t FR[4][4] = {{1, 0, 0, 1}, {0, 1, -1, 0}, {-1, 0, 0, -1}, {0, -1, 1, 0}}; // rx, ry, dx, dy
    const int rot = bubble_rot();
    const int rx = FR[rot][0], ry = FR[rot][1], dx = FR[rot][2], dy = FR[rot][3];
#define SPX(u, v) ((u) * rx + (v) * dx)
#define SPY(u, v) ((u) * ry + (v) * dy)
    int ua = AX * rx + AY * ry, ub = (AX + AW) * rx + (AY + AH) * ry;
    int va = AX * dx + AY * dy, vb = (AX + AW) * dx + (AY + AH) * dy;
    int umin = ua < ub ? ua : ub, umax = ua < ub ? ub : ua;
    int vmin = va < vb ? va : vb, vmax = va < vb ? vb : va;
    float mu = M.x * (float)rx + M.y * (float)ry, mv = M.x * (float)dx + M.y * (float)dy;
    int bu = (int)clampf(mu - bw / 2.0f, (float)(umin + 2), (float)(umax - bw - 2));
    bool above = mv > (float)(vmin + 70);
    int bv = above ? (int)mv - 24 - bh - 6 : (int)mv + 30;
    if (M.stuck) bv = vmin + 2;
    bv = (int)clampf((float)bv, (float)(vmin + 2), (float)(vmax - bh - 2));
    const uint16_t bg = gfx_rgb(247, 250, 255), edge = gfx_rgb(120, 140, 180);
    int sx0 = SPX(bu, bv), sy0 = SPY(bu, bv), sx1 = SPX(bu + bw, bv + bh), sy1 = SPY(bu + bw, bv + bh);
    int rxm = sx0 < sx1 ? sx0 : sx1, rym = sy0 < sy1 ? sy0 : sy1;
    int rwm = sx0 < sx1 ? sx1 - sx0 : sx0 - sx1, rhm = sy0 < sy1 ? sy1 - sy0 : sy0 - sy1;
    gfx_fill_round_rect(rxm, rym, rwm, rhm, 5, bg);
    gfx_draw_round_rect(rxm, rym, rwm, rhm, 5, edge);
    // tail
    int tu = (int)clampf(mu, (float)(bu + 8), (float)(bu + bw - 8));
    int e = above ? bv + bh - 1 : bv; // edge the tail hangs from
    int tip = above ? bv + bh + 4 : bv - 4;
    gfx_line(SPX(tu - 3, e), SPY(tu - 3, e), SPX(tu, tip), SPY(tu, tip), edge);
    gfx_line(SPX(tu + 3, e), SPY(tu + 3, e), SPX(tu, tip), SPY(tu, tip), edge);
    gfx_line(SPX(tu - 2, e), SPY(tu - 2, e), SPX(tu + 2, e), SPY(tu + 2, e), bg);
    char tmp[20];
    int c1 = shown < n1 ? shown : n1;
    snprintf(tmp, sizeof(tmp), "%.*s", c1, s_l1);
    gfx_text_rot(SPX(bu + 5, bv + 4), SPY(bu + 5, bv + 4), rx, ry, dx, dy, tmp, gfx_rgb(30, 40, 60));
    if (n2 && shown > n1) {
        int c2 = shown - n1 < n2 ? shown - n1 : n2;
        snprintf(tmp, sizeof(tmp), "%.*s", c2, s_l2);
        gfx_text_rot(SPX(bu + 5, bv + 14), SPY(bu + 5, bv + 14), rx, ry, dx, dy, tmp, gfx_rgb(30, 40, 60));
    }
#undef SPX
#undef SPY
}

// Opaque header "lid" with the two indicators; Matty can never walk behind it.
static void draw_hud(void) {
    gfx_fill_rect(0, 0, SW, LID, gfx_rgb(18, 22, 32));
    gfx_hline(0, LID - 1, SW, COL_BORDER);
    // hunger (cookie) bar on the left, joy (heart) bar on the right
    gfx_fill_circle(10, 9, 4, gfx_rgb(214, 164, 92));
    gfx_pixel(9, 8, gfx_rgb(70, 40, 24));
    gfx_fill_round_rect(18, 7, 30, 5, 2, COL_CARD);
    int hw = s_save.hunger * 30 / 100;
    if (hw > 0) gfx_fill_round_rect(18, 7, hw, 5, 2, s_save.hunger < 30 ? COL_RED : COL_ORANGE);
    int hx = SW - 44;
    gfx_fill_rect(hx - 3, 6, 3, 3, gfx_rgb(255, 100, 140));
    gfx_fill_rect(hx + 1, 6, 3, 3, gfx_rgb(255, 100, 140));
    gfx_fill_rect(hx - 3, 8, 7, 3, gfx_rgb(255, 100, 140));
    gfx_fill_rect(hx - 1, 11, 3, 2, gfx_rgb(255, 100, 140));
    gfx_fill_round_rect(SW - 38, 7, 30, 5, 2, COL_CARD);
    int jw = s_save.joy * 30 / 100;
    if (jw > 0) gfx_fill_round_rect(SW - 38, 7, jw, 5, 2, COL_ROSE);
    // active drinks in the middle: cup = coffee, mug = beer
    int ix = 53;
    if (M.caf > 0) {
        gfx_fill_rect(ix, 6, 6, 6, gfx_rgb(240, 240, 244));
        gfx_fill_rect(ix + 1, 7, 4, 2, gfx_rgb(110, 70, 38));
        gfx_fill_rect(ix + 6, 7, 2, 3, gfx_rgb(240, 240, 244));
        ix += 14;
    }
    if (M.alc > 0) {
        gfx_fill_rect(ix, 6, 6, 6, gfx_rgb(236, 176, 40));
        gfx_fill_rect(ix, 5, 6, 2, gfx_rgb(250, 250, 250));
        gfx_fill_rect(ix + 6, 7, 2, 3, gfx_rgb(236, 176, 40));
    }
}

static void draw_menu(void) {
    bool set = s_menu == MN_SETTINGS;
    bool feed = s_menu == MN_FEED;
    bool play = s_menu == MN_PLAY;
    int cnt = set ? SET_COUNT : (feed ? FEED_COUNT : (play ? PLAY_COUNT : ACT_COUNT));
    static const char *const act_names[ACT_COUNT] = {"Feed", "Action", "Nap", "Stats"};
    static const char *const feed_names[FEED_COUNT] = {"Random", "Cookie", "Star", "Shroom", "Coffee", "Beer"};
    static const char *const play_names[PLAY_COUNT] = {"Party", "Sing", "Ball", "Backflip", "Tickle", "Go Diving", "Robot Fight", "Space"};
    static const char *const set_names[SET_COUNT] = {"Sound", "Hat", "Color", "Treat", "Time", "Weather", "Events"};
    int rh = cnt >= 8 ? 20 : 22;
    int top = 20;
    int pw = AW - 18;
    int px = (AW - pw) / 2;
    int py = LID + 6;
    int ph = top + cnt * rh + 6;
    gfx_fill_round_rect(px, py, pw, ph, 8, COL_SURFACE);
    gfx_draw_round_rect(px, py, pw, ph, 8, COL_BORDER_HI);
    gfx_text_centered(py + 6, set ? "SETTINGS" : (feed ? "FEED" : (play ? "ACTION" : "ACTIONS")), COL_TEAL, 1);
    for (int i = 0; i < cnt; i++) {
        int y = py + top + i * rh;
        bool sel = i == s_menu_sel;
        gfx_fill_round_rect(px + 4, y, pw - 8, rh - 3, 5, sel ? COL_CARD_HI : COL_CARD);
        gfx_draw_round_rect(px + 4, y, pw - 8, rh - 3, 5, sel ? COL_ROSE : COL_BORDER);
        int ty = y + (rh - 3 - 7) / 2;
        gfx_text(px + 10, ty, set ? set_names[i] : (feed ? feed_names[i] : (play ? play_names[i] : act_names[i])), sel ? COL_TEXT : COL_MUTED, 1);
        const char *val = NULL;
        if (set) {
            if (i == 0) val = SND_NAMES[s_snd];
            else if (i == 1) val = HAT_NAMES[s_hat];
            else if (i == 2) val = COL_NAMES[s_col];
            else if (i == 3) val = ITEM_NAMES[s_itm];
            else if (i == 4) val = TIME_NAMES[s_tmc];
            else if (i == 5) val = WX_NAMES[s_wxc];
            else val = EVT_NAMES[s_evc];
        } else if (!feed && !play && i < 2) {
            val = ">"; // opens a sub menu
        }
        if (val) {
            int w = (int)strlen(val) * 6;
            gfx_text(px + pw - 10 - w, ty, val, sel ? COL_ROSE : COL_DIM, 1);
        }
    }
    int fy = SH - 22;
    gfx_fill_round_rect(6, fy, AW - 12, 18, 6, COL_SURFACE);
    gfx_draw_round_rect(6, fy, AW - 12, 18, 6, COL_BORDER);
    gfx_text(11, fy + 5, set ? "Next/Set" : "Next/Do", COL_SKY, 1);
    gfx_text(AW - 11 - 9 * 6, fy + 5, "Prev/Back", COL_ORANGE, 1);
}

static void draw_stats(void) {
    int y0 = (SH - 100) / 2;
    gfx_fill_round_rect(14, y0, AW - 28, 100, 8, COL_SURFACE);
    gfx_draw_round_rect(14, y0, AW - 28, 100, 8, COL_TEAL);
    gfx_text_centered(y0 + 8, "MATTY", COL_TEAL, 2);
    char b[24];
    snprintf(b, sizeof(b), "Age    %d d", age_days());
    gfx_text(24, y0 + 30, b, COL_TEXT, 1);
    snprintf(b, sizeof(b), "Level  %d", level());
    gfx_text(24, y0 + 44, b, COL_TEXT, 1);
    snprintf(b, sizeof(b), "Treats %u", (unsigned)s_save.treats);
    gfx_text(24, y0 + 58, b, COL_TEXT, 1);
    snprintf(b, sizeof(b), "Mood   %s", matos_matty_mood_label());
    gfx_text(24, y0 + 72, b, COL_TEXT, 1);
}

static void draw_visitors(void) {
    if (M.ev == EV_BUTTERFLY) {
        int x = (int)M.bf_x, y = (int)M.bf_y;
        float fl = sinf(M.bf_t * 22.0f);
        int wing = 3 + (int)(fabsf(fl) * 3.0f);
        uint16_t c = gfx_rgb(255, 150, 210);
        gfx_fill_circle(x - wing, y - 2, 3, c);
        gfx_fill_circle(x + wing, y - 2, 3, c);
        gfx_fill_circle(x - wing + 1, y + 2, 2, gfx_rgb(255, 200, 120));
        gfx_fill_circle(x + wing - 1, y + 2, 2, gfx_rgb(255, 200, 120));
        gfx_vline(x, y - 3, 7, gfx_rgb(60, 40, 70));
    }
    if (M.ev == EV_RAIN) {
        float cx = M.x + M.ux * 34, cy = M.y + M.uy * 34;
        uint16_t g = gfx_rgb(150, 160, 185);
        gfx_fill_circle((int)cx - 8, (int)cy, 6, g);
        gfx_fill_circle((int)cx, (int)cy - 3, 8, g);
        gfx_fill_circle((int)cx + 9, (int)cy, 6, g);
    }
}

static void draw_bolt(void) {
    uint32_t h = M.bolt_seed;
    int x = 25 + (int)(h % 85u), y = AY;
    for (int i = 0; i < 6; i++) {
        h = h * 1664525u + 1013904223u;
        int nx = x + (int)((h >> 16) % 31u) - 15;
        int ny = y + 22 + (int)((h >> 8) % 8u);
        if (nx < 4) nx = 4;
        if (nx > SW - 4) nx = SW - 4;
        gfx_line(x, y, nx, ny, gfx_rgb(255, 250, 200));
        gfx_line(x + 1, y, nx + 1, ny, gfx_rgb(255, 250, 200));
        x = nx;
        y = ny;
    }
}

void matos_matty_render(void) {
    gfx_set_rotation(0);
    bool lit = lit_now();
    uint16_t sbg = 0;
    const bool own_bg = hp_scene_bg(&sbg); // night sky / dark room scenes paint their own backdrop
    gfx_clear(own_bg ? sbg : (lit ? gfx_rgb(84, 90, 128) : 0)); // the whole screen is the stage on a black background
    phase_t ph = phase_now();
    const bool inh = M.hs == HS_IN || M.hs == HS_LEAVE; // inside his house
    if (inh) draw_interior();
    else if (own_bg) draw_scene_bg();
    else draw_decor();
    if (lit && !own_bg && !inh) draw_bolt();
    if (!inh) draw_visitors();
    if (!inh && !(H.id == HP_SPACE && H.ph >= 1)) draw_structures();
    for (int i = 0; i < NITEM; i++) {
        if (s_item[i].on) draw_item(&s_item[i]);
    }
    draw_water();
    draw_fish();
    float rx0 = M.x, ry0 = M.y; // while he drifts toward the glass his position slides to the middle of the screen
    M.x += (SW * 0.5f - M.x) * M.zd;
    M.y += (SH * 0.5f - M.y) * M.zd;
    if (M.caf >= 2) {
        M.x += frand(-1.0f, 1.0f) * (float)(M.caf - 1);
        M.y += frand(-1.0f, 1.0f) * (float)(M.caf - 1);
    }
    draw_happening(false);
    if (!M.gone) draw_matty(ph);
    draw_happening(true);
    draw_tentacle();
    draw_particles();
    draw_curtain();
    draw_hud();
    draw_banner();
    draw_hp_bars();
    if (!M.gone) draw_speech();
    M.x = rx0;
    M.y = ry0;
    if (s_menu != MN_NONE) draw_menu();
    else if (M.stat_t > 0) draw_stats();
    gfx_flush();
}

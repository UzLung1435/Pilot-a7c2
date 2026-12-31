#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE

#include "sigma_ui.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#ifndef RTLD_DEFAULT
#define RTLD_DEFAULT ((void *)0)
#endif

#define SIGMA_EVENT_RING_CAP    64u
#define SIGMA_HOLD_THRESHOLD_MS 350u

enum {
    HOLD_IDLE  = 0,
    HOLD_ARMED = 1,
    HOLD_FIRED = 2
};

typedef int (*ReceiveMessageFn)(unsigned int queue, void **message, long timeout);
typedef unsigned int (*MessageSizeFn)(void *message);
typedef int (*FreeMessageFn)(unsigned int queue, void *message);
typedef unsigned int (*GetMsgSrcFn)(void *message);

typedef void (*PostMouseMoveFn)(void *self, uint8_t finger, int16_t x, int16_t y, const void *msec);
typedef void (*PostMousePressFn)(void *self, uint8_t finger, uint8_t btn, const void *msec);
typedef void (*PostMouseReleaseFn)(void *self, uint8_t finger, uint8_t btn, const void *msec);

static ReceiveMessageFn   g_next_receive;
static MessageSizeFn      g_message_size;
static FreeMessageFn      g_free_msg;
static GetMsgSrcFn        g_get_msg_src;

static PostMouseMoveFn    g_next_mouse_move;
static PostMousePressFn   g_next_mouse_press;
static PostMouseReleaseFn g_next_mouse_release;

static int                g_installed;
static int                g_mode = SIGMA_MODE_OFF;
static int                g_trigger_mode = SIGMA_TRIG_FN_HOLD;
static int                g_watch_dial = 0;
static int                g_menu_open = 0;
static uint32_t           g_swallow_release_key = 0;
/* The app input queue owns each accepted tap through its physical release. */
static uint32_t           g_tap_owned_key = 0;
/* Only one regular trigger is configured at a time. Track rejected presses per
 * physical key anyway: a trigger change need not wait for the previous UP. */
static uint32_t           g_native_owned_mask;
static unsigned native_key_bit(uint32_t k)
{
    switch (k) {
    case SIGMA_KEY_FN:     return 1u;
    case SIGMA_KEY_MENU:   return 2u;
    case SIGMA_KEY_C1:     return 4u;
    case SIGMA_KEY_DELETE: return 8u;
    case SIGMA_KEY_C2:     return 32u;
    case SIGMA_KEY_AF_ON:  return 16u;
    default:               return 0u;
    }
}

/* The screen-state fields are updated asynchronously after Sony receives a
 * navigation key. Reject the short publication window, not the entire time
 * since the last native Fn/MENU. The native foreground is authoritative. */
#ifdef PILOT_MODEL_A6700
static uint64_t g_stock_transition_until;
static uint64_t now_ms(void);
#endif
int sigma_input_regular_allowed(void)
{
#ifdef PILOT_MODEL_A6700
    return now_ms() >= __atomic_load_n(&g_stock_transition_until, __ATOMIC_ACQUIRE) &&
           sigma_pb_in_shooting() && sigma_regular_foreground();
#else
    return 1;
#endif
}
static void note_stock_key(uint32_t code, uint32_t phase)
{
#ifdef PILOT_MODEL_A6700
    if (phase == 1 && (code == SIGMA_KEY_MENU || code == SIGMA_KEY_FN ||
                       code == SIGMA_KEY_PLAYBACK))
        __atomic_store_n(&g_stock_transition_until, now_ms() + 100u, __ATOMIC_RELEASE);
#else
    (void)code; (void)phase;
#endif
}

static int                g_hold_state = HOLD_IDLE;
static void              *g_held_msg = NULL;
static void              *g_replay_msg = NULL;
static uint64_t           g_hold_start_ms = 0;
static int                g_hold_playback;
static uint32_t           g_hold_key = 0;

static pthread_mutex_t g_ring_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_input_ready = PTHREAD_COND_INITIALIZER;
static SigmaInputEvent    g_ring[SIGMA_EVENT_RING_CAP];
static uint32_t           g_ring_head;
static uint32_t           g_ring_tail;
static uint64_t           g_ring_dropped;

static volatile int       g_finger_lock;
static int16_t            g_finger_x[SIGMA_MAX_FINGERS];
static int16_t            g_finger_y[SIGMA_MAX_FINGERS];
static uint8_t            g_finger_has[SIGMA_MAX_FINGERS];
static uint8_t            g_finger_grabbed[SIGMA_MAX_FINGERS];
static int16_t            g_finger_push_x[SIGMA_MAX_FINGERS];
static int16_t            g_finger_push_y[SIGMA_MAX_FINGERS];
static uint64_t           g_finger_push_ms[SIGMA_MAX_FINGERS];

static int abs_i(int v)
{
    return (v < 0) ? -v : v;
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

static uintptr_t find_appfw_base(void)
{
    FILE *fp = fopen("/proc/self/maps", "r");
    if (!fp)
        return 0;
    char line[512];
    uintptr_t base = 0;
    while (fgets(line, sizeof(line), fp)) {
        unsigned long long lo = 0, hi = 0, off = 0;
        char perms[8] = {0};
        if (sscanf(line, "%llx-%llx %7s %llx", &lo, &hi, perms, &off) == 4) {
            if (off == 0 && perms[2] == 'x' && strstr(line, SIGMA_APPFW_MODULE)) {
                base = (uintptr_t)lo;
                break;
            }
        }
    }
    fclose(fp);
    return base;
}

static void ring_push(const SigmaInputEvent *ev)
{
    pthread_mutex_lock(&g_ring_lock);
    int empty = g_ring_tail == g_ring_head;
    uint32_t next = (g_ring_head + 1u) % SIGMA_EVENT_RING_CAP;
    if (next == g_ring_tail) {
        g_ring_tail = (g_ring_tail + 1u) % SIGMA_EVENT_RING_CAP;
        __atomic_fetch_add(&g_ring_dropped, 1, __ATOMIC_RELAXED);
    }
    g_ring[g_ring_head] = *ev;
    g_ring_head = next;
    if (empty) pthread_cond_signal(&g_input_ready);
    pthread_mutex_unlock(&g_ring_lock);
}

void sigma_input_wait(unsigned ms)
{
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_nsec += (long)ms * 1000000L;
    until.tv_sec += until.tv_nsec / 1000000000L;
    until.tv_nsec %= 1000000000L;
    pthread_mutex_lock(&g_ring_lock);
    if (g_ring_head == g_ring_tail)
        pthread_cond_timedwait(&g_input_ready, &g_ring_lock, &until);
    pthread_mutex_unlock(&g_ring_lock);
}

int sigma_input_pop(SigmaInputEvent *out)
{
    if (!out)
        return 0;
    int have = 0;
    pthread_mutex_lock(&g_ring_lock);
    if (g_ring_tail != g_ring_head) {
        *out = g_ring[g_ring_tail];
        g_ring_tail = (g_ring_tail + 1u) % SIGMA_EVENT_RING_CAP;
        have = 1;
    }
    pthread_mutex_unlock(&g_ring_lock);
    return have;
}

uint64_t sigma_input_dropped_count(void)
{
    return __atomic_load_n(&g_ring_dropped, __ATOMIC_ACQUIRE);
}

static int is_sigma_consumed_key(uint32_t code, uint32_t trig_key)
{
    if (code == trig_key && trig_key != 0u)
        return 1;
    switch (code) {
    case SIGMA_KEY_UP:
    case SIGMA_KEY_DOWN:
    case SIGMA_KEY_LEFT:
    case SIGMA_KEY_RIGHT:
    case SIGMA_KEY_CENTER:
    case SIGMA_KEY_MENU:
    case SIGMA_DIAL_FRONT:
    case SIGMA_DIAL_REAR:
    case SIGMA_DIAL_WHEEL:
        return 1;
    default:
        return 0;
    }
}

static void sigma_mouse_move_hook(void *self, uint8_t finger, int16_t x, int16_t y,
                                  const void *msec)
{
    int swallow = 0;
    int push_move = 0;
    int menu_active = (__atomic_load_n(&g_mode, __ATOMIC_ACQUIRE) == SIGMA_MODE_MENU) &&
                      __atomic_load_n(&g_menu_open, __ATOMIC_ACQUIRE);
    uint64_t t_now = menu_active ? now_ms() : 0u;

    if (finger < SIGMA_MAX_FINGERS) {
        while (__atomic_test_and_set(&g_finger_lock, __ATOMIC_ACQUIRE)) {
        }
        g_finger_x[finger] = x;
        g_finger_y[finger] = y;
        g_finger_has[finger] = 1u;
        if (menu_active || g_finger_grabbed[finger])
            swallow = 1;
        if (menu_active && g_finger_grabbed[finger]) {
            int dist = abs_i((int)x - (int)g_finger_push_x[finger]) +
                       abs_i((int)y - (int)g_finger_push_y[finger]);
            uint64_t dt = (t_now >= g_finger_push_ms[finger])
                              ? (t_now - g_finger_push_ms[finger]) : 0u;
            if (dist >= 6 || (dist >= 2 && dt >= 25u)) {
                g_finger_push_x[finger] = x;
                g_finger_push_y[finger] = y;
                g_finger_push_ms[finger] = t_now;
                push_move = 1;
            }
        }
        __atomic_clear(&g_finger_lock, __ATOMIC_RELEASE);
    } else if (menu_active) {
        swallow = 1;
    }

    if (push_move) {
        SigmaInputEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.ts_ms = t_now;
        ev.source = SIGMA_SRC_TOUCH;
        ev.words[0] = SIGMA_TOUCH_MOVE;
        ev.words[1] = (uint32_t)(int32_t)x;
        ev.words[2] = (uint32_t)(int32_t)y;
        ev.words[3] = (uint32_t)finger;
        ev.swallowed = 1u;
        ring_push(&ev);
    }

    if (swallow)
        return;
    if (g_next_mouse_move)
        g_next_mouse_move(self, finger, x, y, msec);
}

static void sigma_mouse_press_hook(void *self, uint8_t finger, uint8_t btn,
                                   const void *msec)
{
    int menu_active = (__atomic_load_n(&g_mode, __ATOMIC_ACQUIRE) == SIGMA_MODE_MENU) &&
                      __atomic_load_n(&g_menu_open, __ATOMIC_ACQUIRE);
    if (menu_active && finger < SIGMA_MAX_FINGERS) {
        int has = 0;
        int16_t tx = 0, ty = 0;
        uint64_t t_now = now_ms();
        while (__atomic_test_and_set(&g_finger_lock, __ATOMIC_ACQUIRE)) {
        }
        has = g_finger_has[finger];
        tx = g_finger_x[finger];
        ty = g_finger_y[finger];
        g_finger_grabbed[finger] = 1u;
        g_finger_push_x[finger] = tx;
        g_finger_push_y[finger] = ty;
        g_finger_push_ms[finger] = t_now;
        __atomic_clear(&g_finger_lock, __ATOMIC_RELEASE);

        if (has) {
            SigmaInputEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.ts_ms = t_now;
            ev.source = SIGMA_SRC_TOUCH;
            ev.words[0] = SIGMA_TOUCH_DOWN;
            ev.words[1] = (uint32_t)(int32_t)tx;
            ev.words[2] = (uint32_t)(int32_t)ty;
            ev.words[3] = (uint32_t)finger;
            ev.swallowed = 1u;
            ring_push(&ev);
        }
        return;
    }

    if (g_next_mouse_press)
        g_next_mouse_press(self, finger, btn, msec);
}

static void sigma_mouse_release_hook(void *self, uint8_t finger, uint8_t btn,
                                     const void *msec)
{
    int menu_active = (__atomic_load_n(&g_mode, __ATOMIC_ACQUIRE) == SIGMA_MODE_MENU) &&
                      __atomic_load_n(&g_menu_open, __ATOMIC_ACQUIRE);
    int swallow = menu_active;
    int push_up = 0;
    int16_t tx = 0, ty = 0;

    if (finger < SIGMA_MAX_FINGERS) {
        while (__atomic_test_and_set(&g_finger_lock, __ATOMIC_ACQUIRE)) {
        }
        if (g_finger_grabbed[finger]) {
            g_finger_grabbed[finger] = 0u;
            tx = g_finger_x[finger];
            ty = g_finger_y[finger];
            swallow = 1;
            if (menu_active && g_finger_has[finger])
                push_up = 1;
        }
        __atomic_clear(&g_finger_lock, __ATOMIC_RELEASE);
    }

    if (push_up) {
        SigmaInputEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.ts_ms = now_ms();
        ev.source = SIGMA_SRC_TOUCH;
        ev.words[0] = SIGMA_TOUCH_UP;
        ev.words[1] = (uint32_t)(int32_t)tx;
        ev.words[2] = (uint32_t)(int32_t)ty;
        ev.words[3] = (uint32_t)finger;
        ev.swallowed = 1u;
        ring_push(&ev);
    }

    if (swallow)
        return;
    if (g_next_mouse_release)
        g_next_mouse_release(self, finger, btn, msec);
}

static void trigger_key_info(int trig, uint32_t *key_out, int *is_hold_out)
{
    uint32_t k = SIGMA_KEY_FN;
    int hold = 1;
    switch (trig) {
    case SIGMA_TRIG_FN_HOLD:   k = SIGMA_KEY_FN;     hold = 1; break;
    case SIGMA_TRIG_MENU_HOLD: k = SIGMA_KEY_MENU;   hold = 1; break;
    case SIGMA_TRIG_C1_TAP:    k = SIGMA_KEY_C1;     hold = 0; break;
    case SIGMA_TRIG_C3_HOLD:   k = SIGMA_KEY_C3_TRIGGER; hold = 1; break;
    case SIGMA_TRIG_FN_TAP:    k = SIGMA_KEY_FN;     hold = 0; break;
    case SIGMA_TRIG_AFON_HOLD: k = SIGMA_KEY_AF_ON;  hold = 1; break;
    default:                   k = SIGMA_KEY_FN;     hold = 1; break;
    }
    if (key_out) *key_out = k;
    if (is_hold_out) *is_hold_out = hold;
}

int sigma_pb_exit_key(uint32_t code)
{
    switch (code) {
    case SIGMA_KEY_FN:
    case SIGMA_KEY_C1:
    case SIGMA_KEY_C2:
    case SIGMA_KEY_PLAYBACK_C2:
    case SIGMA_KEY_AEL:
    case SIGMA_KEY_AF_ON:
        return 1;
    default:
        return 0;
    }
}

static int sigma_receive_hook(unsigned int queue, void **message, long timeout)
{
    /* Owned by the app input queue, including the release after the panel closes. */
    static uint32_t exit_key;
    for (;;) {
        if (queue == SIGMA_APP_INPUT_QUEUE && message) {
            if (g_replay_msg) {
                *message = g_replay_msg;
                g_replay_msg = NULL;
                return 0;
            }
            if (g_held_msg &&
                __atomic_load_n(&g_hold_state, __ATOMIC_ACQUIRE) != HOLD_ARMED) {
                if (g_free_msg)
                    (void)g_free_msg(queue, g_held_msg);
                g_held_msg = NULL;
            }
        }

        ReceiveMessageFn next_recv = __atomic_load_n(&g_next_receive, __ATOMIC_ACQUIRE);
        if (!next_recv)
            return -1;
        int result = next_recv(queue, message, timeout);
        if (result != 0 || !message || !*message)
            return result;

        int mode = __atomic_load_n(&g_mode, __ATOMIC_ACQUIRE);
        if (mode == SIGMA_MODE_OFF) {
            if (queue == SIGMA_APP_INPUT_QUEUE && g_held_msg && g_free_msg) {
                (void)g_free_msg(queue, g_held_msg);
                g_held_msg = NULL;
            }
            __atomic_store_n(&g_hold_state, HOLD_IDLE, __ATOMIC_RELEASE);
            return result;
        }

        unsigned int sz = g_message_size ? g_message_size(*message) : 0u;
        unsigned int src = g_get_msg_src ? g_get_msg_src(*message) : 0u;

        if (queue == SIGMA_APP_INPUT_QUEUE) {
            uint32_t words[SIGMA_INPUT_WORDS];
            if (sz == sizeof(words) && src != SIGMA_APP_INTERNAL_SRC) {
                memcpy(words, *message, sizeof(words));

                /* Filter high-rate tilt/gyro sensor stream silently. */
                if (words[0] == SIGMA_SYS_TILT_STREAM)
                    return result;

                int swallow = 0;
                int push = 0;

                if (mode == SIGMA_MODE_SNIFF) {
                    push = 1;
                } else if (mode == SIGMA_MODE_MENU) {
                    unsigned native_bit = native_key_bit(words[0]);
                    if (native_bit && (__atomic_load_n(&g_native_owned_mask, __ATOMIC_ACQUIRE) & native_bit)) {
                        if (words[2] == 0u)
                            (void)__atomic_fetch_and(&g_native_owned_mask, ~native_bit, __ATOMIC_ACQ_REL);
                        return result; /* Sony saw DOWN; pass every repeat and UP even after a route change. */
                    }
                    uint32_t owned_tap = __atomic_load_n(&g_tap_owned_key, __ATOMIC_ACQUIRE);
                    if (owned_tap && words[0] == owned_tap && g_free_msg) {
                        if (words[2] == 0u) __atomic_store_n(&g_tap_owned_key, 0u, __ATOMIC_RELEASE);
                        (void)g_free_msg(queue, *message);
                        *message = NULL;
                        continue; /* auto-repeat and release never toggle the menu */
                    }
                    int menu_open = __atomic_load_n(&g_menu_open, __ATOMIC_ACQUIRE);
                    if (exit_key && words[0] == exit_key && g_free_msg) {
                        if (!words[2]) exit_key = 0;
                        (void)g_free_msg(queue, *message);
                        *message = NULL;
                        continue;
                    }
                    if (!menu_open) {
                        uint32_t sw_rel = __atomic_load_n(&g_swallow_release_key, __ATOMIC_ACQUIRE);
                        uint32_t trig_key = 0u;
                        int is_hold = 0;
                        trigger_key_info(__atomic_load_n(&g_trigger_mode, __ATOMIC_ACQUIRE),
                                         &trig_key, &is_hold);

                        int pb = 0;
                        if (words[0] == SIGMA_KEY_PLAYBACK_C2) {
                            int pending = __atomic_load_n(&g_hold_state, __ATOMIC_ACQUIRE);
                            pb = pending != HOLD_IDLE ? __atomic_load_n(&g_hold_playback, __ATOMIC_ACQUIRE)
                                                      : words[2] == 1u && sigma_pb_available();
                            if (pb) { trig_key = SIGMA_KEY_PLAYBACK_C2; is_hold = 1; }
                        }
                        /* Keep pending release/replay intact across a mode change.
                         * A blocked press belongs to Sony from the start. */
                        if (!pb && words[0] == trig_key && words[2] == 1u &&
                            __atomic_load_n(&g_hold_state, __ATOMIC_ACQUIRE) == HOLD_IDLE &&
                            !sigma_input_regular_allowed()) {
                            (void)__atomic_fetch_or(&g_native_owned_mask, native_bit, __ATOMIC_ACQ_REL);
                            note_stock_key(words[0], words[2]);
                            return result;
                        }
                        if (is_hold && words[0] == trig_key && trig_key) {
                            if (words[2] == 1u) {
                                int hs = __atomic_load_n(&g_hold_state, __ATOMIC_ACQUIRE);
                                if (hs == HOLD_IDLE) {
                                    if (g_held_msg && g_free_msg) {
                                        (void)g_free_msg(queue, g_held_msg);
                                        g_held_msg = NULL;
                                    }
                                    __atomic_store_n(&g_hold_playback, pb, __ATOMIC_RELEASE);
                                    g_held_msg = *message;
                                    __atomic_store_n(&g_hold_key, trig_key, __ATOMIC_RELEASE);
                                    __atomic_store_n(&g_hold_start_ms, now_ms(), __ATOMIC_RELEASE);
                                    __atomic_store_n(&g_hold_state, HOLD_ARMED, __ATOMIC_RELEASE);
                                    *message = NULL;
                                    continue;
                                }
                                /* Key repeat while armed or fired: swallow */
                                if (g_free_msg)
                                    (void)g_free_msg(queue, *message);
                                *message = NULL;
                                continue;
                            } else if (words[2] == 0u) {
                                if (__atomic_load_n(&g_hold_state, __ATOMIC_ACQUIRE) == HOLD_IDLE &&
                                    sw_rel != trig_key)
                                    return result; /* No Sigma-owned DOWN for this release. */
                                int exp = HOLD_ARMED;
                                if (__atomic_compare_exchange_n(
                                        &g_hold_state, &exp, HOLD_IDLE, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                                    /* Short press: replay genuine press now, release next */
                                    if (g_held_msg) {
                                        note_stock_key(trig_key, 1);
                                        g_replay_msg = *message;
                                        *message = g_held_msg;
                                        g_held_msg = NULL;
                                        return 0;
                                    }
                                    return result;
                                }
                                /* Hold already fired or canceled: swallow release and reset */
                                if (g_held_msg && g_free_msg) {
                                    (void)g_free_msg(queue, g_held_msg);
                                    g_held_msg = NULL;
                                }
                                __atomic_store_n(&g_hold_state, HOLD_IDLE, __ATOMIC_RELEASE);
                                if (sw_rel == trig_key)
                                    __atomic_store_n(&g_swallow_release_key, 0u, __ATOMIC_RELEASE);
                                if (g_free_msg)
                                    (void)g_free_msg(queue, *message);
                                *message = NULL;
                                continue;
                            } else if (__atomic_load_n(&g_hold_state, __ATOMIC_ACQUIRE) != HOLD_IDLE) {
                                if (g_free_msg)
                                    (void)g_free_msg(queue, *message);
                                *message = NULL;
                                continue;
                            }
                        } else if (!is_hold && trig_key && words[0] == trig_key && words[2] == 1u) {
                            __atomic_store_n(&g_menu_open, 1, __ATOMIC_RELEASE);
                            swallow = (g_free_msg != NULL);
                            if (swallow) __atomic_store_n(&g_tap_owned_key, trig_key, __ATOMIC_RELEASE);
                            push = 1;
                        } else if (sw_rel && words[0] == sw_rel) {
                            __atomic_store_n(&g_swallow_release_key, 0u, __ATOMIC_RELEASE);
                            if (words[2] == 0u && g_free_msg) {
                                (void)g_free_msg(queue, *message);
                                *message = NULL;
                                continue;
                            }
                        }
                    } else {
                        uint32_t held_k = __atomic_load_n(&g_hold_key, __ATOMIC_ACQUIRE);
                        int hs = __atomic_load_n(&g_hold_state, __ATOMIC_ACQUIRE);
                        if (hs == HOLD_FIRED && words[0] == held_k) {
                            /* Swallow repeat/release of the hold key that just opened
                             * the menu so holding it down never immediately closes SigmaUI. */
                            if (words[2] == 0u) {
                                int exp = HOLD_FIRED;
                                (void)__atomic_compare_exchange_n(
                                    &g_hold_state, &exp, HOLD_IDLE, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
                            }
                            if (g_free_msg) {
                                (void)g_free_msg(queue, *message);
                                *message = NULL;
                                continue;
                            }
                            return result;
                        }
                        if (sigma_pb_opened() && sigma_pb_exit_key(words[0]) && g_free_msg) {
                            swallow = 1;
                            push = words[2] == 1u;
                            if (push) exit_key = words[0];
                        } else if ((words[0] == SIGMA_KEY_SHUTTER_HALF || (words[0] == SIGMA_KEY_SHUTTER_FULL && sigma_pb_opened()) ||
                             (words[0] == SIGMA_KEY_PLAYBACK && sigma_pb_opened())) && words[2] == 1u) {
                            /* Half-press shutter immediately exits SigmaUI back to LiveView
                             * and passes S1 straight through so AF locks with zero delay. */
                            __atomic_store_n(&g_menu_open, 0, __ATOMIC_RELEASE);
                            __atomic_store_n(&g_swallow_release_key, 0u, __ATOMIC_RELEASE);
                            swallow = 0;
                            push = 1;
                        } else {
                            uint32_t trig_key = 0u;
                            int is_hold = 0;
                            trigger_key_info(__atomic_load_n(&g_trigger_mode, __ATOMIC_ACQUIRE),
                                             &trig_key, &is_hold);
                            if (is_sigma_consumed_key(words[0], trig_key)) {
                                swallow = (g_free_msg != NULL);
                                if (swallow && !is_hold && words[0] == trig_key && words[2] == 1u)
                                    __atomic_store_n(&g_tap_owned_key, trig_key, __ATOMIC_RELEASE);
                                push = 1;
                                if (words[2] == 0u &&
                                    words[0] == __atomic_load_n(&g_swallow_release_key, __ATOMIC_ACQUIRE)) {
                                    __atomic_store_n(&g_swallow_release_key, 0u, __ATOMIC_RELEASE);
                                }
                            }
                        }
                    }
                }

                if (!swallow && mode == SIGMA_MODE_MENU) note_stock_key(words[0], words[2]);
                if (push) {
                    SigmaInputEvent ev;
                    memset(&ev, 0, sizeof(ev));
                    ev.ts_ms = now_ms();
                    ev.queue = queue;
                    ev.msg_src = src;
                    ev.msg_size = sz;
                    ev.source = SIGMA_SRC_APP_INPUT;
                    memcpy(ev.words, words, sizeof(ev.words));
                    ev.swallowed = swallow ? 1u : 0u;
                    ring_push(&ev);
                }

                if (swallow) {
                    (void)g_free_msg(queue, *message);
                    *message = NULL;
                    continue;
                }
            }
            return result;
        }

        if (queue == SIGMA_INFRA_WRAPPER_QUEUE &&
            mode == SIGMA_MODE_SNIFF &&
            __atomic_load_n(&g_watch_dial, __ATOMIC_ACQUIRE)) {
            SigmaInputEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.ts_ms = now_ms();
            ev.queue = queue;
            ev.msg_src = src;
            ev.msg_size = sz;
            ev.source = SIGMA_SRC_INFRA_WRAPPER;
            size_t copy_len = sz < sizeof(ev.words) ? (size_t)sz : sizeof(ev.words);
            if (copy_len > 0u)
                memcpy(ev.words, *message, copy_len);
            ring_push(&ev);
        }
        return result;
    }
}

static uintptr_t chain_got_slot(const PilotApi *api, uintptr_t got_addr, void *hook,
                                void **next_slot_out)
{
    uintptr_t cur = 0u;
    if (api->memory_read(got_addr, &cur, sizeof(cur)) != PILOT_STATUS_OK || !cur)
        return 0u;
    if (cur == (uintptr_t)hook)
        return cur;
    /* Publish trampoline target BEFORE overwriting GOT so concurrent threads
     * never observe a NULL g_next_* pointer. */
    if (next_slot_out)
        __atomic_store_n(next_slot_out, (void *)cur, __ATOMIC_RELEASE);
    uintptr_t repl = (uintptr_t)hook;
    if (api->memory_patch(got_addr, &cur, &repl, sizeof(repl)) != PILOT_STATUS_OK)
        return 0u;
    return cur;
}

static uintptr_t chain_got_slot_sym(const PilotApi *api, uintptr_t appfw_base,
                                    uintptr_t got_addr, void *hook,
                                    const char *sym_name,
                                    void **next_slot_out)
{
    uintptr_t cur = 0u;
    if (api->memory_read(got_addr, &cur, sizeof(cur)) != PILOT_STATUS_OK || !cur)
        return 0u;
    if (cur == (uintptr_t)hook)
        return cur;

    /* Preserve an existing chain hook from another module (e.g. pilot_canvas).
     * Only fall back to dlsym() when the GOT slot still points into appFw.so's
     * own stub/PLT range (uncalled lazy binding pointing at PLT0). */
    void *resolved = NULL;
    if (sym_name && cur >= appfw_base && cur < appfw_base + 0x2000000u)
        resolved = dlsym(RTLD_DEFAULT, sym_name);

    uintptr_t next_fn = resolved ? (uintptr_t)resolved : cur;
    if (next_slot_out)
        __atomic_store_n(next_slot_out, (void *)next_fn, __ATOMIC_RELEASE);

    uintptr_t repl = (uintptr_t)hook;
    if (api->memory_patch(got_addr, &cur, &repl, sizeof(repl)) != PILOT_STATUS_OK)
        return 0u;
    return next_fn;
}

int sigma_input_install(const PilotApi *api, uintptr_t *next_fn_out)
{
    if (__atomic_load_n(&g_installed, __ATOMIC_ACQUIRE))
        return 1;
    if (!api || !api->memory_read || !api->memory_patch)
        return 0;

    uintptr_t base = find_appfw_base();
    if (!base)
        return 0;

    static const uint32_t expected_call[] = SIGMA_RECEIVE_SIGNATURE;
    uint32_t call[sizeof(expected_call) / sizeof(expected_call[0])];
    if (api->memory_read(base + SIGMA_APP_INPUT_RECEIVE_CALL, call, sizeof(call)) != PILOT_STATUS_OK ||
        memcmp(call, expected_call, sizeof(call)) != 0) {
        return 0;
    }

    g_message_size = (MessageSizeFn)dlsym(RTLD_DEFAULT, SIGMA_SYM_MSG_SIZE);
    g_free_msg     = (FreeMessageFn)dlsym(RTLD_DEFAULT, SIGMA_SYM_FREE_MSG);
    g_get_msg_src  = (GetMsgSrcFn)dlsym(RTLD_DEFAULT, SIGMA_SYM_GET_MSG_SRC);
    if (!g_message_size || !g_free_msg)
        return 0;

    /* Chain safely over whatever is currently in GOT (e.g. pilot_canvas observe_input
     * or raw osal_rcv_msg_tmo). */
    sigma_pb_init(api, base);
    uintptr_t cur = chain_got_slot(api, base + SIGMA_APP_INPUT_RECEIVE_GOT,
                                   (void *)sigma_receive_hook,
                                   (void **)&g_next_receive);
    if (!cur)
        return 0;

    /* Chain touchscreen GOT hooks over pilot_canvas / WidgetSystem (best-effort). */
    (void)chain_got_slot_sym(api, base, base + SIGMA_GOT_POST_MOUSE_MOVE,
                             (void *)sigma_mouse_move_hook,
                             "_ZN2ux6wgtsys12WidgetSystem13postMouseMoveEhssNS_4core8MsecTimeE",
                             (void **)&g_next_mouse_move);

    (void)chain_got_slot_sym(api, base, base + SIGMA_GOT_POST_MOUSE_PRESS,
                             (void *)sigma_mouse_press_hook,
                             "_ZN2ux6wgtsys12WidgetSystem14postMousePressEhhNS_4core8MsecTimeE",
                             (void **)&g_next_mouse_press);

    (void)chain_got_slot_sym(api, base, base + SIGMA_GOT_POST_MOUSE_RELEASE,
                             (void *)sigma_mouse_release_hook,
                             "_ZN2ux6wgtsys12WidgetSystem16postMouseReleaseEhhNS_4core8MsecTimeE",
                             (void **)&g_next_mouse_release);

    if (next_fn_out)
        *next_fn_out = cur;
    __atomic_store_n(&g_installed, 1, __ATOMIC_RELEASE);
    return 1;
}

void sigma_input_set_mode(int mode)
{
    if (mode < SIGMA_MODE_OFF || mode > SIGMA_MODE_SNIFF)
        mode = SIGMA_MODE_OFF;
    if (mode != SIGMA_MODE_MENU) {
        __atomic_store_n(&g_native_owned_mask, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_tap_owned_key, 0u, __ATOMIC_RELEASE);
        int exp = HOLD_ARMED;
        (void)__atomic_compare_exchange_n(&g_hold_state, &exp, HOLD_FIRED, 0,
                                          __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    __atomic_store_n(&g_mode, mode, __ATOMIC_RELEASE);
}

int sigma_input_get_mode(void)
{
    return __atomic_load_n(&g_mode, __ATOMIC_ACQUIRE);
}

void sigma_input_set_trigger(int trigger_mode)
{
    if (trigger_mode < 0 || trigger_mode >= SIGMA_TRIG_COUNT)
        trigger_mode = SIGMA_TRIG_FN_HOLD;
    int exp = HOLD_ARMED;
    (void)__atomic_compare_exchange_n(&g_hold_state, &exp, HOLD_FIRED, 0,
                                      __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    __atomic_store_n(&g_trigger_mode, trigger_mode, __ATOMIC_RELEASE);
}

int sigma_input_get_trigger(void)
{
    return __atomic_load_n(&g_trigger_mode, __ATOMIC_ACQUIRE);
}

int sigma_input_poll_hold_trigger(void)
{
    if (__atomic_load_n(&g_mode, __ATOMIC_ACQUIRE) != SIGMA_MODE_MENU ||
        __atomic_load_n(&g_menu_open, __ATOMIC_ACQUIRE))
        return 0;

    if (__atomic_load_n(&g_hold_state, __ATOMIC_ACQUIRE) == HOLD_ARMED) {
        uint64_t start = __atomic_load_n(&g_hold_start_ms, __ATOMIC_ACQUIRE);
        if (start > 0 && (now_ms() - start) >= SIGMA_HOLD_THRESHOLD_MS) {
            int playback = __atomic_load_n(&g_hold_playback, __ATOMIC_ACQUIRE);
            if (playback ? !sigma_pb_available() : !sigma_input_regular_allowed()) return 0;
            int exp = HOLD_ARMED;
            if (__atomic_compare_exchange_n(&g_hold_state, &exp, HOLD_FIRED, 0,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                uint32_t hk = __atomic_load_n(&g_hold_key, __ATOMIC_ACQUIRE);
                __atomic_store_n(&g_menu_open, 1, __ATOMIC_RELEASE);
                __atomic_store_n(&g_swallow_release_key, hk, __ATOMIC_RELEASE);
                return __atomic_load_n(&g_hold_playback, __ATOMIC_ACQUIRE) ? 2 : 1;
            }
        }
    }
    return 0;
}

void sigma_input_set_watch_dial(int enabled)
{
    __atomic_store_n(&g_watch_dial, enabled ? 1 : 0, __ATOMIC_RELEASE);
}

void sigma_input_set_menu_open(int open, uint32_t swallow_release_key)
{
    if (!open && swallow_release_key) {
        uint32_t trig_key = 0u;
        int is_hold = 0;
        trigger_key_info(sigma_input_get_trigger(), &trig_key, &is_hold);
        /* For taps the input hook already owns the release. A delayed close
         * must not arm a stale release latch after the key is up. */
        if (is_hold || swallow_release_key != trig_key)
            __atomic_store_n(&g_swallow_release_key, swallow_release_key, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&g_menu_open, open ? 1 : 0, __ATOMIC_RELEASE);
}

int sigma_input_is_menu_open(void)
{
    return __atomic_load_n(&g_menu_open, __ATOMIC_ACQUIRE);
}

const char *sigma_key_name(uint32_t code, uint8_t source)
{
    if (source == SIGMA_SRC_TOUCH)
        return "TOUCH";
    if (source == SIGMA_SRC_INFRA_WRAPPER) {
        switch (code) {
        case 0u: return "WRAP_0";
        case 1u: return "WRAP_1";
        case 2u: return "WRAP_2";
        case 3u: return "WRAP_3";
        case 4u: return "WRAP_4";
        case 5u: return "WRAP_5";
        case 6u: return "WRAP_6";
        default: return "WRAP";
        }
    }
    if (code == SIGMA_KEY_PLAYBACK_C2 && sigma_pb_in_playback())
        return "PB_C2";
    switch (code) {
    case SIGMA_KEY_POWER_OFF:    return "PWR_OFF";
    case SIGMA_KEY_UP:           return "UP";
    case SIGMA_KEY_LEFT:         return "LEFT";
    case SIGMA_KEY_DOWN:         return "DOWN";
    case SIGMA_KEY_SYS_004B:     return "SYS_4B";
    case SIGMA_KEY_SYS_004D:     return "SYS_4D";
    case SIGMA_KEY_PLAYBACK:     return "PLAY";
    case SIGMA_KEY_SHUTTER_FULL: return "S2_FULL";
    case SIGMA_KEY_MENU:         return "MENU";
    case SIGMA_KEY_CENTER:       return "OK";
    case SIGMA_KEY_RIGHT:        return "RIGHT";
    case SIGMA_KEY_AEL:          return "AEL";
    case SIGMA_KEY_SHUTTER_HALF: return "S1_HALF";
    case SIGMA_KEY_C1:           return "C1";
    case SIGMA_KEY_C2:           return "C2";
    case SIGMA_KEY_FN:           return "FN";
    case SIGMA_KEY_DELETE:       return "DEL_C3";
    case SIGMA_KEY_AF_ON:        return "AF_ON";
    case SIGMA_DIAL_STILL_MOVIE: return "STILL_MOV_SQ";
    case SIGMA_DIAL_MODE:        return "MODE_DIAL";
    case SIGMA_DIAL_WHEEL:       return "CTRL_WHEEL";
    case SIGMA_DIAL_REAR:        return "REAR_DIAL";
    case SIGMA_DIAL_FRONT:       return "FRONT_DIAL";
    case SIGMA_SYS_SHUTDOWN:     return "SHUTDOWN";
    case SIGMA_SYS_ORIENTATION:  return "ORIENT";
    case SIGMA_SYS_TILT_STREAM:  return "TILT";
    default:
        return (code >= SIGMA_SYSTEM_BEGIN) ? "SYS" : "KEY";
    }
}

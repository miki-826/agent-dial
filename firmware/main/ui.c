/*
 * State machine and screen (SPEC.md 4 and 7). Everything here runs on the
 * LVGL task: app_tick() drains the protocol queue, polls the keys and
 * updates the widgets, so nothing needs a lock.
 */
#include "ui.h"

#include <stdio.h>
#include <string.h>

#include "board.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "scene.h"
#include "protocol.h"

LV_FONT_DECLARE(muse_font_cjk_16)

#define HEARTBEAT_US (5 * 1000000LL)
#define WORK_QUIET_US (10 * 1000000LL)       /* WORKING -> THINKING with no events */
#define THINK_MAX_US (10 * 60 * 1000000LL)   /* THINKING -> IDLE at the latest */
#define DONE_US (5 * 1000000LL)
#define DIM_AFTER_US (5 * 60 * 1000000LL)
#define SHIFT_EVERY_US (60 * 1000000LL)
#define POMODORO_US (25 * 60 * 1000000LL)
#define DANGER_HOLD_MS 1500
/* Input arriving this soon after an approval appears belongs to the previous
 * screen (a finger still on the key, release bounce) and is ignored. */
#define APPROVAL_GUARD_MS 500
#define BRIGHT 0xA0
#define DIM 0x28

typedef enum { ST_IDLE, ST_THINKING, ST_WORKING, ST_APPROVAL, ST_DONE, ST_ALERT, ST_DETACHED } state_t;

static QueueHandle_t s_msgs;
static state_t s_state = ST_DETACHED, s_before_approval = ST_IDLE;
static int64_t s_state_us, s_last_event_us, s_last_tick_us = -HEARTBEAT_US, s_last_input_us;
static int64_t s_clock_ts, s_clock_at_us;   /* unix seconds (local) at s_clock_at_us */
static bool s_have_clock, s_muted, s_ever_connected;
static char s_project[48];
/* approval */
static char s_req_id[32];
static bool s_req_danger;
static int64_t s_req_until_us;
static int64_t s_req_shown_us;   /* when the current approval appeared */
static int64_t s_hold_from_ms = -1;     /* danger: when the allow press began */
/* pomodoro */
static int64_t s_pomo_until_us;
/* burn-in */
static uint8_t s_bright = BRIGHT;
static int64_t s_last_shift_us;
static int s_shift_x, s_shift_y;
/* scene */
static int s_progress = -1;   /* 0-100 from the TODO list, -1 unknown */
#define C_CLAUDE 0xD97757

static lv_obj_t *s_root, *s_ring, *s_clock, *s_canvas, *s_title, *s_detail, *s_footer, *s_btn_deny, *s_btn_allow;
static lv_obj_t *s_allow_label;
static uint16_t *s_av_buf;
static lv_font_t s_font20, s_font14;

static int64_t now_us(void)
{
    return esp_timer_get_time();
}

static const uint16_t VIB_APPROVAL[] = { 60, 90, 60 };
static const uint16_t VIB_DANGER[] = { 250, 100, 250, 100, 250, 100, 250 };
static const uint16_t VIB_DONE[] = { 90 };
static const uint16_t VIB_ALERT[] = { 60 };
static const uint16_t VIB_POMO[] = { 200, 150, 200, 150, 200 };

/* ---- widgets ---- */

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, int y)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(l, LV_ALIGN_CENTER, 0, y);
    lv_label_set_text(l, "");
    return l;
}

static void set_ring(int pct, uint32_t color, bool visible)
{
    if (!visible) {
        lv_obj_add_flag(s_ring, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(s_ring, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_arc_color(s_ring, lv_color_hex(color), LV_PART_INDICATOR);
    lv_arc_set_angles(s_ring, 0, (uint32_t)(pct < 0 ? 0 : pct > 100 ? 100 : pct) * 360 / 100);
}

static void wake_screen(void)
{
    s_last_input_us = now_us();
    if (s_bright != BRIGHT) {
        s_bright = BRIGHT;
        board_set_brightness(s_bright);
    }
}

/* ---- state changes ---- */

static void show_buttons(bool on)
{
    if (on) {
        lv_obj_remove_flag(s_btn_deny, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_btn_allow, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_btn_deny, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_btn_allow, LV_OBJ_FLAG_HIDDEN);
    }
}

static void enter(state_t st)
{
    if (st != ST_APPROVAL && s_state == ST_APPROVAL) {
        show_buttons(false);
        lv_obj_set_style_border_width(s_root, 0, 0);
        s_req_id[0] = '\0';
        s_hold_from_ms = -1;
    }
    s_state = st;
    s_state_us = now_us();
    if (st == ST_IDLE || st == ST_DETACHED) s_progress = -1;
    if (st == ST_DETACHED) {
        lv_label_set_text(s_title, "Offline");
        lv_label_set_text(s_detail, s_ever_connected ? "PC bridge not running" : "Waiting for PC bridge");
    } else if (st == ST_IDLE) {
        lv_label_set_text(s_title, "Ready");
        lv_label_set_text(s_detail, "");
    }
}

static void approval_finish(const char *decision)
{
    if (s_req_id[0]) {
        proto_send_approval(s_req_id, decision);
    }
    enter(ST_WORKING);
    lv_label_set_text(s_title, strcmp(decision, "allow") == 0 ? "Allowed" : "Denied");
}

static void on_msg(const proto_msg_t *m)
{
    int64_t t = now_us();
    if (m->type == MSG_TICK) {
        s_last_tick_us = t;
        if (m->ts > 0) {
            s_clock_ts = m->ts + m->tz;
            s_clock_at_us = t;
            s_have_clock = true;
        }
        s_muted = m->muted;
        strlcpy(s_project, m->project, sizeof(s_project));
        if (s_state == ST_DETACHED) {
            s_ever_connected = true;
            proto_send_ready();
            enter(ST_IDLE);
        }
        return;
    }
    s_last_tick_us = t;   /* any line from the bridge counts as a heartbeat */
    if (s_state == ST_DETACHED) {
        s_ever_connected = true;
        enter(ST_IDLE);
    }
    s_last_event_us = t;
    if (m->type == MSG_STATE) {
        if (s_state == ST_APPROVAL) {
            return;   /* the approval card stays until it's answered or cancelled */
        }
        if (strcmp(m->state, "THINKING") == 0 || strcmp(m->state, "WORKING") == 0) {
            s_progress = m->progress;
        }
        if (strcmp(m->state, "THINKING") == 0) {
            enter(ST_THINKING);
            lv_label_set_text(s_detail, "");
        } else if (strcmp(m->state, "WORKING") == 0) {
            if (s_state != ST_WORKING) enter(ST_WORKING);
            lv_label_set_text(s_title, m->tool[0] ? m->tool : "Working");
            lv_label_set_text(s_detail, m->detail);
        } else if (strcmp(m->state, "DONE") == 0) {
            enter(ST_DONE);
            lv_label_set_text(s_title, "Done!");
            lv_label_set_text(s_detail, m->detail[0] ? m->detail : "Task finished");
            board_vibrate(VIB_DONE, 1);
        } else if (strcmp(m->state, "ALERT") == 0) {
            enter(ST_ALERT);
            lv_label_set_text(s_title, "Claude");
            lv_label_set_text(s_detail, m->detail);
            board_vibrate(VIB_ALERT, 1);
            wake_screen();
        } else if (strcmp(m->state, "IDLE") == 0) {
            enter(ST_IDLE);
        }
    } else if (m->type == MSG_APPROVAL_REQ) {
        if (s_state != ST_APPROVAL) s_before_approval = s_state;
        strlcpy(s_req_id, m->id, sizeof(s_req_id));
        s_req_danger = m->danger;
        s_req_until_us = t + (int64_t)m->timeout * 1000000;
        s_req_shown_us = t;
        s_hold_from_ms = -1;
        enter(ST_APPROVAL);
        char title[80];
        snprintf(title, sizeof(title), "%s%s", m->danger ? LV_SYMBOL_WARNING " " : "", m->tool);
        lv_label_set_text(s_title, title);
        lv_label_set_text(s_detail, m->detail);
        lv_label_set_text(s_allow_label, m->danger ? "Hold" : "Allow");
        show_buttons(true);
        lv_obj_set_style_border_color(s_root, lv_color_hex(m->danger ? 0xff3b3b : 0xffb020), 0);
        lv_obj_set_style_border_width(s_root, 6, 0);
        board_vibrate(m->danger ? VIB_DANGER : VIB_APPROVAL, m->danger ? 7 : 3);
        wake_screen();
    } else if (m->type == MSG_APPROVAL_CANCEL) {
        if (s_state == ST_APPROVAL && strcmp(m->id, s_req_id) == 0) {
            s_req_id[0] = '\0';
            enter(ST_WORKING);
            lv_label_set_text(s_title, "Back to PC");
            lv_label_set_text(s_detail, strcmp(m->detail, "timeout") == 0 ? "Timed out - answer in the terminal" : m->detail);
        }
    }
}

/* ---- input ---- */

static bool approval_guarded(void)
{
    return s_state == ST_APPROVAL && now_us() - s_req_shown_us < APPROVAL_GUARD_MS * 1000LL;
}

static void on_deny(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_SHORT_CLICKED && s_state == ST_APPROVAL && !approval_guarded()) {
        approval_finish("deny");
    }
}

static void on_allow(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (s_state != ST_APPROVAL || approval_guarded()) return;
    if (!s_req_danger) {
        if (code == LV_EVENT_SHORT_CLICKED || code == LV_EVENT_LONG_PRESSED) approval_finish("allow");
        return;
    }
    if (code == LV_EVENT_PRESSED) {
        s_hold_from_ms = lv_tick_get();
    } else if (code == LV_EVENT_PRESSING && s_hold_from_ms >= 0 && lv_tick_elaps((uint32_t)s_hold_from_ms) >= DANGER_HOLD_MS) {
        s_hold_from_ms = -1;
        approval_finish("allow");
    } else if (code == LV_EVENT_RELEASED) {
        s_hold_from_ms = -1;
    }
}

static void dismiss(void)
{
    if (s_state == ST_DONE || s_state == ST_ALERT) enter(ST_IDLE);
}

static void on_screen_click(lv_event_t *e)
{
    (void)e;
    wake_screen();
    dismiss();
}

typedef struct {
    bool down;
    int64_t since;
    bool fired;       /* the danger hold already answered */
    uint8_t up_polls; /* consecutive "released" reads, for debouncing */
} keystate_t;

static void key_left_press(void)
{
    wake_screen();
    if (approval_guarded()) return;
    if (s_state == ST_APPROVAL) {
        approval_finish("deny");
    } else if (s_state == ST_DONE || s_state == ST_ALERT) {
        dismiss();
    } else if (s_state != ST_DETACHED) {
        proto_send_action("toggle_mute");
        s_muted = !s_muted;   /* shown at once; the next tick confirms */
    }
}

static void key_right_press(void)
{
    wake_screen();
    if (approval_guarded()) return;
    if (s_state == ST_APPROVAL) {
        if (!s_req_danger) approval_finish("allow");
    } else if (s_state == ST_DONE || s_state == ST_ALERT) {
        dismiss();
    } else {
        s_pomo_until_us = s_pomo_until_us ? 0 : now_us() + POMODORO_US;
        board_vibrate(VIB_ALERT, 1);
    }
}

static void poll_keys(void)
{
    static keystate_t left, right;
    int64_t t = now_us();
    bool l = board_key_left(), r = board_key_right();
    /* A key counts as released only after two consecutive "up" polls
     * (80 ms), so contact bounce on release is not seen as a new press. */
    if (l) {
        left.up_polls = 0;
        if (!left.down) {
            left = (keystate_t){ true, t, false, 0 };
            key_left_press();
        }
    } else if (left.down && ++left.up_polls >= 2) {
        left.down = false;
    }
    if (r) {
        right.up_polls = 0;
        if (!right.down) {
            right = (keystate_t){ true, t, false, 0 };
            key_right_press();
        }
    } else if (right.down && ++right.up_polls >= 2) {
        right.down = false;
    }
    /* Danger approval: allow only after holding the right key 1.5 s, and only
     * if the press started after the request appeared (plus the guard). */
    if (right.down && !right.fired && s_state == ST_APPROVAL && s_req_danger &&
        right.since >= s_req_shown_us + APPROVAL_GUARD_MS * 1000LL &&
        t - right.since >= DANGER_HOLD_MS * 1000LL) {
        right.fired = true;
        approval_finish("allow");
    }
}

/* ---- per frame ---- */

static void update_scene(void)
{
    int64_t t = now_us();
    scene_mode_t sm;
    switch (s_state) {
    case ST_WORKING: sm = SCENE_RUN; break;
    case ST_THINKING: sm = SCENE_THINK; break;
    case ST_APPROVAL: sm = SCENE_ASK; break;
    case ST_ALERT: sm = SCENE_ALERT; break;
    case ST_DONE: sm = SCENE_HOME_HAPPY; break;
    case ST_DETACHED: sm = SCENE_HOME_DARK; break;
    default: sm = SCENE_HOME_REST; break;
    }
    int hour = 12;
    if (s_have_clock) {
        int64_t local = s_clock_ts + (t - s_clock_at_us) / 1000000;
        hour = (int)((((local % 86400) + 86400) % 86400) / 3600);
    }
    scene_render(s_av_buf, sm, (float)(t / 1000) / 1000.0f, (float)((t - s_state_us) / 1000) / 1000.0f,
                 s_req_danger, hour);
    lv_obj_invalidate(s_canvas);
}

static void update_clock(void)
{
    char buf[16];
    if (!s_have_clock) {
        lv_label_set_text(s_clock, "--:--");
        return;
    }
    int64_t local = s_clock_ts + (now_us() - s_clock_at_us) / 1000000;
    int64_t day = ((local % 86400) + 86400) % 86400;
    snprintf(buf, sizeof(buf), "%02d:%02d", (int)(day / 3600), (int)(day / 60 % 60));
    lv_label_set_text(s_clock, buf);
}

static void update_footer(void)
{
    char buf[96];
    const char *mute = s_muted ? LV_SYMBOL_MUTE " PC only  " : "";
    if (s_pomo_until_us) {
        int64_t left = (s_pomo_until_us - now_us()) / 1000000;
        if (left < 0) left = 0;
        snprintf(buf, sizeof(buf), "%s" LV_SYMBOL_BELL " %02d:%02d  %s", mute, (int)(left / 60), (int)(left % 60), s_project);
    } else {
        snprintf(buf, sizeof(buf), "%s%s", mute, s_project);
    }
    lv_label_set_text(s_footer, buf);
}

static void app_tick(lv_timer_t *timer)
{
    (void)timer;
    proto_msg_t m;
    while (xQueueReceive(s_msgs, &m, 0) == pdTRUE) {
        on_msg(&m);
    }
    poll_keys();
    int64_t t = now_us();

    /* Heartbeat lost: the bridge stopped or the cable is out. */
    if (s_state != ST_DETACHED && t - s_last_tick_us > HEARTBEAT_US) {
        enter(ST_DETACHED);
    }
    switch (s_state) {
    case ST_WORKING:
        if (t - s_last_event_us > WORK_QUIET_US) {
            enter(ST_THINKING);
            lv_label_set_text(s_detail, "");
        }
        break;
    case ST_THINKING:
        if (t - s_state_us > THINK_MAX_US) enter(ST_IDLE);
        break;
    case ST_DONE:
        if (t - s_state_us > DONE_US) enter(ST_IDLE);
        break;
    case ST_APPROVAL:
        if (t > s_req_until_us) {
            /* The bridge answers "ask" itself and sends approval_cancel; don't wait for it. */
            enter(ST_WORKING);
            lv_label_set_text(s_title, "Back to PC");
            lv_label_set_text(s_detail, "Timed out - answer in the terminal");
        }
        break;
    default:
        break;
    }

    /* Ring: approval countdown, thinking spinner, else the pomodoro. */
    if (s_state == ST_APPROVAL) {
        int64_t total = s_req_until_us - s_state_us;
        int pct = total > 0 ? (int)((s_req_until_us - t) * 100 / total) : 0;
        set_ring(pct, s_req_danger ? 0xff3b3b : 0xffb020, true);
        bool blink = (t / 400000) % 2;
        lv_obj_set_style_border_opa(s_root, blink ? LV_OPA_COVER : LV_OPA_30, 0);
        if (s_req_danger && s_hold_from_ms >= 0) {
            char b[16];
            snprintf(b, sizeof(b), "%d%%", (int)(lv_tick_elaps((uint32_t)s_hold_from_ms) * 100 / DANGER_HOLD_MS));
            lv_label_set_text(s_allow_label, b);
        }
    } else if (s_state == ST_THINKING || s_state == ST_WORKING) {
        if (s_progress >= 0) {
            /* How far through Claude's TODO list we are. */
            set_ring(s_progress, C_CLAUDE, true);
        } else {
            /* No list to go by: an orange sweep instead. */
            int start = (int)((t / 4000) % 360);
            lv_obj_remove_flag(s_ring, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_arc_color(s_ring, lv_color_hex(C_CLAUDE), LV_PART_INDICATOR);
            lv_arc_set_angles(s_ring, start, start + 70);
        }
        if (s_state == ST_THINKING) {
            char b[32];
            snprintf(b, sizeof(b), "Thinking %ds", (int)((t - s_state_us) / 1000000));
            lv_label_set_text(s_title, b);
        }
    } else if (s_pomo_until_us) {
        int64_t left = s_pomo_until_us - t;
        if (left <= 0) {
            s_pomo_until_us = 0;
            board_vibrate(VIB_POMO, 5);
            enter(ST_ALERT);
            lv_label_set_text(s_title, "Pomodoro");
            lv_label_set_text(s_detail, "25 minutes done - take a break");
            wake_screen();
        } else {
            set_ring((int)(left * 100 / POMODORO_US), 0xff7a59, true);
        }
    } else {
        set_ring(0, 0, false);
    }

    /* Burn-in care: dim after 5 quiet minutes, and drift the layout. */
    bool quiet = (s_state == ST_IDLE || s_state == ST_DETACHED) && t - s_last_input_us > DIM_AFTER_US &&
                 t - s_state_us > DIM_AFTER_US;
    if (quiet && s_bright > DIM && (t / 1000000) % 10 == 0) {
        s_bright = s_bright - 8 > DIM ? s_bright - 8 : DIM;
        board_set_brightness(s_bright);
    } else if (!quiet && s_bright != BRIGHT && s_state != ST_IDLE && s_state != ST_DETACHED) {
        s_bright = BRIGHT;
        board_set_brightness(s_bright);
    }
    if (t - s_last_shift_us > SHIFT_EVERY_US) {
        s_last_shift_us = t;
        s_shift_x = (int)(esp_timer_get_time() % 7) - 3;
        s_shift_y = (int)((esp_timer_get_time() / 7) % 7) - 3;
        lv_obj_set_pos(s_root, s_shift_x, s_shift_y);
    }

    update_scene();
    update_clock();
    update_footer();
}

static lv_obj_t *button(const char *text, int x, uint32_t color, lv_event_cb_t cb, lv_obj_t **label_out)
{
    lv_obj_t *b = lv_button_create(s_root);
    lv_obj_set_size(b, 130, 58);
    lv_obj_align(b, LV_ALIGN_CENTER, x, 150);
    lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_radius(b, 29, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_28, 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_ALL, NULL);
    lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
    if (label_out) *label_out = l;
    return b;
}

void ui_start(QueueHandle_t msgs)
{
    s_msgs = msgs;
    s_font20 = lv_font_montserrat_20;
    s_font20.fallback = &muse_font_cjk_16;
    s_font14 = lv_font_montserrat_14;
    s_font14.fallback = &muse_font_cjk_16;

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr, on_screen_click, LV_EVENT_CLICKED, NULL);

    /* Everything sits in one full-screen, round container that drifts a few pixels. */
    s_root = lv_obj_create(scr);
    lv_obj_set_size(s_root, BOARD_RES, BOARD_RES);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(s_root, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(s_root, 0, 0);
    lv_obj_set_style_pad_all(s_root, 0, 0);
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_CLICKABLE);

    s_ring = lv_arc_create(s_root);
    lv_obj_set_size(s_ring, BOARD_RES - 20, BOARD_RES - 20);
    lv_obj_center(s_ring);
    lv_arc_set_rotation(s_ring, 270);
    lv_arc_set_bg_angles(s_ring, 0, 360);
    lv_obj_remove_style(s_ring, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(s_ring, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(s_ring, 8, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_ring, 8, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_ring, lv_color_hex(0x1a1a24), LV_PART_MAIN);
    lv_obj_add_flag(s_ring, LV_OBJ_FLAG_HIDDEN);

    s_clock = label(s_root, &lv_font_montserrat_48, 0xffffff, -160);

    s_av_buf = heap_caps_malloc(SCENE_W * SCENE_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    assert(s_av_buf);
    memset(s_av_buf, 0, SCENE_W * SCENE_H * 2);
    s_canvas = lv_canvas_create(s_root);
    lv_canvas_set_buffer(s_canvas, s_av_buf, SCENE_W, SCENE_H, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_style_radius(s_canvas, 28, 0);
    lv_obj_set_style_clip_corner(s_canvas, true, 0);
    lv_obj_align(s_canvas, LV_ALIGN_CENTER, 0, -48);
    lv_obj_remove_flag(s_canvas, LV_OBJ_FLAG_CLICKABLE);

    s_title = label(s_root, &lv_font_montserrat_28, 0xffffff, 52);
    lv_obj_set_width(s_title, 340);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_DOT);

    s_detail = label(s_root, &s_font20, 0xc8c8d8, 96);
    lv_obj_set_width(s_detail, 330);
    lv_obj_set_height(s_detail, 52);
    lv_label_set_long_mode(s_detail, LV_LABEL_LONG_DOT);

    s_footer = label(s_root, &s_font14, 0x8a8aa0, 190);
    lv_obj_set_width(s_footer, 260);
    lv_label_set_long_mode(s_footer, LV_LABEL_LONG_DOT);

    s_btn_deny = button("Deny", -80, 0x5a5a6a, on_deny, NULL);
    s_btn_allow = button("Allow", 80, 0x2e9d5b, on_allow, &s_allow_label);

    s_last_input_us = now_us();
    enter(ST_DETACHED);
    proto_send_ready();
    lv_timer_create(app_tick, 40, NULL);
}

#pragma once
/* NDJSON over the chip's USB Serial/JTAG (SPEC.md 6.2). */
#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

typedef enum { MSG_TICK, MSG_STATE, MSG_APPROVAL_REQ, MSG_APPROVAL_CANCEL } msg_type_t;

typedef struct {
    msg_type_t type;
    int64_t ts;          /* tick: unix seconds */
    int32_t tz;          /* tick: offset from UTC in seconds */
    bool muted;          /* tick */
    bool has_cfg;        /* tick carried menu settings: */
    bool cfg_vib;
    int cfg_snd;         /* 0 off, 1-3 volume */
    int cfg_bright;      /* 1-4 */
    int cfg_timeout;     /* seconds */
    int cfg_dim;         /* minutes before dimming, 0 = never */
    bool danger;         /* approval_req */
    int timeout;         /* approval_req: seconds */
    int progress;        /* state: 0-100 through the TODO list, -1 unknown */
    char project[48];    /* tick */
    char state[16];      /* state */
    char tool[48];       /* state, approval_req */
    char id[32];         /* approval_req, approval_cancel */
    char detail[420];    /* state, approval_req; approval_cancel: reason */
} proto_msg_t;

/* Starts the receive task; parsed messages arrive on the returned queue. */
QueueHandle_t proto_start(void);
/* Sends one JSON object as a line; never blocks (dropped if the host isn't reading). */
void proto_send_raw(const char *json);
void proto_send_ready(void);
void proto_send_approval(const char *id, const char *decision);
void proto_send_action(const char *cmd);
/* Menu change, stored on the PC and echoed back in the next tick. */
void proto_send_set(const char *key, int value);
void proto_log(const char *fmt, ...);

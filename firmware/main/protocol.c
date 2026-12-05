#include "protocol.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "freertos/task.h"

#define FW_VERSION "0.1.0"
#define PROTO_LINE_MAX 1024

static const char *TAG = "proto";
static QueueHandle_t s_q;

void proto_send_raw(const char *json)
{
    size_t n = strlen(json);
    if (n == 0 || n >= PROTO_LINE_MAX) return;
    /* Never wait: if the PC side isn't reading, the TX ring fills and lines
     * are dropped instead of stalling the UI (the spec's TX timeout 0). */
    if (usb_serial_jtag_write_bytes(json, n, 0) == (int)n) {
        usb_serial_jtag_write_bytes("\n", 1, 0);
    }
}

static void send_obj(cJSON *o)
{
    char *s = cJSON_PrintUnformatted(o);
    if (s) {
        proto_send_raw(s);
        cJSON_free(s);
    }
    cJSON_Delete(o);
}

void proto_send_ready(void)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "ready");
    cJSON_AddStringToObject(o, "fw", FW_VERSION);
    cJSON_AddStringToObject(o, "device", "m5-stopwatch");
    send_obj(o);
}

void proto_send_approval(const char *id, const char *decision)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "approval_res");
    cJSON_AddStringToObject(o, "id", id);
    cJSON_AddStringToObject(o, "decision", decision);
    send_obj(o);
}

void proto_send_action(const char *cmd)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "action");
    cJSON_AddStringToObject(o, "cmd", cmd);
    send_obj(o);
}

void proto_send_set(const char *key, int value)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "action");
    cJSON_AddStringToObject(o, "cmd", "set");
    cJSON_AddStringToObject(o, "key", key);
    cJSON_AddNumberToObject(o, "value", value);
    send_obj(o);
}

void proto_log(const char *fmt, ...)
{
    char msg[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "log");
    cJSON_AddStringToObject(o, "msg", msg);
    send_obj(o);
}

static void copy_str(char *dst, size_t cap, const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    dst[0] = '\0';
    if (!cJSON_IsString(v) || !v->valuestring) return;
    size_t n = strlen(v->valuestring);
    if (n >= cap) {
        /* Cut on a UTF-8 character boundary. */
        n = cap - 1;
        while (n && ((unsigned char)v->valuestring[n] & 0xC0) == 0x80) n--;
    }
    memcpy(dst, v->valuestring, n);
    dst[n] = '\0';
}

static void handle_line(char *line)
{
    cJSON *o = cJSON_Parse(line);
    if (!o) return;
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(o, "type");
    static proto_msg_t m;   /* only this task fills it; the queue copies it */
    memset(&m, 0, sizeof(m));
    bool ok = true;
    if (!cJSON_IsString(type)) {
        ok = false;
    } else if (strcmp(type->valuestring, "tick") == 0) {
        m.type = MSG_TICK;
        const cJSON *ts = cJSON_GetObjectItemCaseSensitive(o, "ts");
        const cJSON *tz = cJSON_GetObjectItemCaseSensitive(o, "tz");
        m.ts = cJSON_IsNumber(ts) ? (int64_t)ts->valuedouble : 0;
        m.tz = cJSON_IsNumber(tz) ? (int32_t)tz->valuedouble : 0;
        m.muted = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "muted"));
        copy_str(m.project, sizeof(m.project), o, "project");
        const cJSON *cfg = cJSON_GetObjectItemCaseSensitive(o, "cfg");
        if (cJSON_IsObject(cfg)) {
            const cJSON *b = cJSON_GetObjectItemCaseSensitive(cfg, "bright");
            const cJSON *to = cJSON_GetObjectItemCaseSensitive(cfg, "timeout");
            m.has_cfg = true;
            m.cfg_bright = cJSON_IsNumber(b) && b->valuedouble >= 1 && b->valuedouble <= 4 ? (int)b->valuedouble : 3;
            m.cfg_vib = !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(cfg, "vib"));
            const cJSON *sn = cJSON_GetObjectItemCaseSensitive(cfg, "snd");
            m.cfg_snd = cJSON_IsNumber(sn) && sn->valuedouble >= 0 && sn->valuedouble <= 3 ? (int)sn->valuedouble
                        : cJSON_IsFalse(sn) ? 0 : 3;
            m.cfg_timeout = cJSON_IsNumber(to) ? (int)to->valuedouble : 30;
            const cJSON *dm = cJSON_GetObjectItemCaseSensitive(cfg, "dim");
            m.cfg_dim = cJSON_IsNumber(dm) && dm->valuedouble >= 0 && dm->valuedouble <= 120 ? (int)dm->valuedouble : 5;
        }
    } else if (strcmp(type->valuestring, "state") == 0) {
        m.type = MSG_STATE;
        copy_str(m.state, sizeof(m.state), o, "state");
        copy_str(m.tool, sizeof(m.tool), o, "tool");
        copy_str(m.detail, sizeof(m.detail), o, "detail");
        const cJSON *pr = cJSON_GetObjectItemCaseSensitive(o, "progress");
        m.progress = cJSON_IsNumber(pr) && pr->valuedouble >= 0 && pr->valuedouble <= 100 ? (int)pr->valuedouble : -1;
    } else if (strcmp(type->valuestring, "approval_req") == 0) {
        m.type = MSG_APPROVAL_REQ;
        copy_str(m.id, sizeof(m.id), o, "id");
        copy_str(m.tool, sizeof(m.tool), o, "tool");
        copy_str(m.detail, sizeof(m.detail), o, "detail");
        m.danger = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "danger"));
        const cJSON *t = cJSON_GetObjectItemCaseSensitive(o, "timeout");
        m.timeout = cJSON_IsNumber(t) && t->valuedouble >= 5 && t->valuedouble <= 120 ? (int)t->valuedouble : 30;
        ok = m.id[0] != '\0';
    } else if (strcmp(type->valuestring, "approval_cancel") == 0) {
        m.type = MSG_APPROVAL_CANCEL;
        copy_str(m.id, sizeof(m.id), o, "id");
        copy_str(m.detail, sizeof(m.detail), o, "reason");
    } else {
        ok = false;
    }
    cJSON_Delete(o);
    if (ok && xQueueSend(s_q, &m, pdMS_TO_TICKS(50)) != pdTRUE) {
        ESP_LOGW(TAG, "queue full, dropped");
    }
}

static void rx_task(void *arg)
{
    (void)arg;
    static char line[PROTO_LINE_MAX + 1];
    size_t len = 0;
    bool overflow = false;
    uint8_t buf[128];
    for (;;) {
        int n = usb_serial_jtag_read_bytes(buf, sizeof(buf), pdMS_TO_TICKS(100));
        for (int i = 0; i < n; i++) {
            char c = (char)buf[i];
            if (c == '\n' || c == '\r') {
                if (!overflow && len && line[0] == '{') {
                    line[len] = '\0';
                    handle_line(line);
                }
                len = 0;
                overflow = false;
            } else if (len < PROTO_LINE_MAX) {
                line[len++] = c;
            } else {
                overflow = true;   /* over the 1024-byte limit: drop the whole line */
            }
        }
    }
}

QueueHandle_t proto_start(void)
{
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    cfg.rx_buffer_size = 4096;
    cfg.tx_buffer_size = 4096;
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&cfg));
    s_q = xQueueCreate(8, sizeof(proto_msg_t));
    assert(s_q);
    xTaskCreatePinnedToCore(rx_task, "proto_rx", 6144, NULL, 5, NULL, 0);
    return s_q;
}

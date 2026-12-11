// OPPO / OnePlus earbuds control channel (see oppo_ctrl.h).
//
// Frame: AA <len LEB128> 00 00 <code u16le> <seq> <payload len u16le> <payload>
//        len counts everything after itself (7 + payload).
// A response has the request's code with bit 15 set. The buds also push
// "subscription" frames (code 0x0204) for battery / ANC / game mode changes.

#define BTSTACK_FILE__ "oppo_ctrl.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "btstack_config.h"
#include "btstack_defines.h"
#include "btstack_event.h"
#include "btstack_run_loop.h"
#include "btstack_util.h"
#include "classic/rfcomm.h"
#include "classic/sdp_client.h"
#include "classic/sdp_client_rfcomm.h"

#include "oppo_ctrl.h"

#define STATUS_FILE        "lhdc_status.txt"
#define CASE_FILE          "lhdc_case.txt"      // last case level: the buds only know it while in the case
#define CONNECT_DELAY_MS   2000     // let A2DP / AVRCP finish their own SDP queries first
#define RETRY_MS           1000
#define RESPONSE_TIMEOUT   1500

// commands (request codes; response = code | 0x8000)
#define CMD_BATTERY_REQ        0x0106
#define CMD_FIRMWARE_REQ       0x0105
#define CMD_SUBSCRIPTION_SET   0x0205
#define CMD_SUBSCRIPTION_PUSH  0x0204
#define CMD_MISC_SET           0x0403
#define CMD_MISC_REQ           0x010d
#define CMD_ANC_SET            0x0404
#define CMD_ANC_REQ            0x010c
#define CMD_STATUS_REQ         0x0109
#define RESP                   0x8000

#define MISC_HIRES  0x18
#define MISC_GAME   0x06
#define MISC_MULTI  0x11

#define SUB_BATTERY 0x01
#define SUB_STATUS  0x02
#define SUB_ANC     0x03
#define SUB_GAME    0x05

static const uint8_t vendor_uuid128[16] = {
    0x00, 0x00, 0x07, 0x9a, 0xd1, 0x02, 0x11, 0xe1, 0x9b, 0x23, 0x00, 0x02, 0x5b, 0x00, 0xa5, 0xa5 };

typedef struct { uint16_t code; uint8_t len; uint8_t data[24]; } msg_t;
#define QUEUE_LEN 24

static bd_addr_t addr;
static bool      have_addr;
static int       sdp_attempt;
static bool      sdp_spp_fallback;
static uint8_t   server_channel;
static uint16_t  cid;
static bool      open_ok;
static btstack_timer_source_t timer;
static btstack_timer_source_t resp_timer;

static msg_t     queue[QUEUE_LEN];
static int       q_head, q_count;
static bool      waiting;            // a request is out, waiting for its response
static uint16_t  waiting_code;
static uint8_t   seq;

static uint8_t   rx[4096];
static int       rx_len;

// what we know
static int  batt[3] = { -1, -1, -1 };     // left, right, case
static bool charging[3];
static int  anc_code = -1;
static int  hires = -1, game = -1, multipoint = -1;
static char firmware[96];

// ------------------------------------------------------------------ status
static bool case_reported;           // the case level was reported on this connection

// The case level is current only while a bud sits in it (charging).
bool oppo_case_is_old(void) {
    return !(case_reported && (charging[0] || charging[1]));
}

static void case_save(void) {
    FILE *f = fopen(CASE_FILE, "w");
    if (!f) return;
    fprintf(f, "%s %d\n", bd_addr_to_str(addr), batt[2]);
    fclose(f);
}

static void case_load(void) {
    char who[32];
    int level;
    batt[2] = -1;
    FILE *f = fopen(CASE_FILE, "r");
    if (!f) return;
    if (fscanf(f, "%31s %d", who, &level) == 2 && !strcmp(who, bd_addr_to_str(addr)) && level > 0 && level <= 100)
        batt[2] = level;
    fclose(f);
}

static const char *anc_name(int c) {
    switch (c) {
        case 0x01: return "off";
        case 0x02: return "noise cancelling";
        case 0x04: return "transparency";
        case 0x10: return "noise cancelling (strong)";
        case 0x20: return "noise cancelling (medium)";
        case 0x40: return "noise cancelling (light)";
        case 0x80: return "noise cancelling (smart)";
        default:   return NULL;
    }
}

void oppo_status_line(char *out, int out_len) {
    char b[3][24];
    for (int i = 0; i < 3; i++) {
        if (batt[i] < 0) snprintf(b[i], sizeof(b[i]), "?");
        else snprintf(b[i], sizeof(b[i]), "%d%%%s", batt[i], charging[i] ? " charging" : "");
    }
    char anc[48];
    const char *n = anc_name(anc_code);
    if (anc_code < 0) snprintf(anc, sizeof(anc), "?");
    else if (n) snprintf(anc, sizeof(anc), "%s", n);
    else snprintf(anc, sizeof(anc), "code 0x%02x", anc_code);
    if (batt[2] >= 0 && oppo_case_is_old()) snprintf(b[2], sizeof(b[2]), "%d%% (last seen)", batt[2]);
    snprintf(out, out_len, "Battery: left %s, right %s, case %s | Noise control: %s | Hi-res: %s | Game mode: %s%s",
             b[0], b[1], b[2], anc,
             hires < 0 ? "?" : hires ? "on" : "off",
             game < 0 ? "?" : game ? "on" : "off",
             open_ok ? "" : " | (control channel not connected)");
}

static void write_status_file(void) {
    char line[256];
    oppo_status_line(line, sizeof(line));
    FILE *f = fopen(STATUS_FILE, "w");
    if (!f) return;
    fprintf(f, "%s\n", line);
    if (firmware[0]) fprintf(f, "Firmware: %s\n", firmware);
    fclose(f);
}

// ------------------------------------------------------------------ sending
static void try_send(void);

static void queue_msg(uint16_t code, const uint8_t *data, uint8_t len) {
    if (q_count == QUEUE_LEN || len > sizeof(queue[0].data)) return;
    msg_t *m = &queue[(q_head + q_count) % QUEUE_LEN];
    m->code = code;
    m->len = len;
    if (len) memcpy(m->data, data, len);
    q_count++;
    try_send();
}

static void resp_timeout(btstack_timer_source_t *ts) {
    (void)ts;
    waiting = false;            // no answer: move on
    try_send();
}

static void try_send(void) {
    if (!open_ok || waiting || q_count == 0) return;
    rfcomm_request_can_send_now_event(cid);
}

static void send_head(void) {
    if (!open_ok || waiting || q_count == 0) return;
    msg_t *m = &queue[q_head];
    uint8_t f[40];
    uint32_t total = 7u + m->len;           // < 128: one LEB128 byte
    int i = 0;
    f[i++] = 0xAA;
    f[i++] = (uint8_t)total;
    f[i++] = 0; f[i++] = 0;
    f[i++] = (uint8_t)(m->code & 0xff); f[i++] = (uint8_t)(m->code >> 8);
    f[i++] = seq++;
    f[i++] = m->len; f[i++] = 0;
    memcpy(&f[i], m->data, m->len);
    i += m->len;
    if (rfcomm_send(cid, f, (uint16_t)i) != ERROR_CODE_SUCCESS) {
        rfcomm_request_can_send_now_event(cid);
        return;
    }
    waiting = true;
    waiting_code = m->code;
    q_head = (q_head + 1) % QUEUE_LEN;
    q_count--;
    btstack_run_loop_remove_timer(&resp_timer);
    btstack_run_loop_set_timer_handler(&resp_timer, resp_timeout);
    btstack_run_loop_set_timer(&resp_timer, RESPONSE_TIMEOUT);
    btstack_run_loop_add_timer(&resp_timer);
}

static void req_anc(void) { const uint8_t p[] = { 0x01, 0x01 }; queue_msg(CMD_ANC_REQ, p, sizeof(p)); }
static void req_misc(void) { const uint8_t p[] = { 3, MISC_HIRES, MISC_GAME, MISC_MULTI }; queue_msg(CMD_MISC_REQ, p, sizeof(p)); }

static void start_session(void) {
    q_head = q_count = 0;
    waiting = false;
    seq = 0;
    rx_len = 0;
    queue_msg(CMD_BATTERY_REQ, NULL, 0);
    req_misc();
    req_anc();
    const uint8_t sub[] = { 0x09, SUB_BATTERY, SUB_STATUS, SUB_ANC, SUB_GAME };
    queue_msg(CMD_SUBSCRIPTION_SET, sub, sizeof(sub));
    queue_msg(CMD_FIRMWARE_REQ, NULL, 0);
}

// ------------------------------------------------------------------ receiving
static void print_battery(void) {
    char line[256];
    oppo_status_line(line, sizeof(line));
    char *bar = strchr(line, '|');
    if (bar) bar[-1] = 0;
    printf("Buds %s\n", line);
}

// layout: [x, count, (index 1..3, level | 0x80 charging) ...]
static void parse_battery(const uint8_t *p, int n) {
    bool changed = false;
    for (int i = 2; i + 1 < n; i += 2) {
        if (p[i] == 0xff) continue;
        int idx = p[i] - 1;
        if (idx < 0 || idx > 2) break;
        int lvl = p[i + 1] & 0x7f;
        bool ch = (p[i + 1] & 0x80) != 0;
        if (idx == 2 && lvl == 0) continue;     // case not reported
        if (batt[idx] != lvl || charging[idx] != ch) changed = true;
        batt[idx] = lvl;
        charging[idx] = ch;
        if (idx == 2) { case_reported = true; case_save(); }
    }
    if (changed) { print_battery(); write_status_file(); }
}

// layout after the leading byte: [type, value] or [type, 1, value]
static void parse_anc(const uint8_t *p, int n) {
    int rest = n - 1;
    const uint8_t *q = p + 1;
    if (rest < 2) return;
    int type = q[0];
    int value = rest >= 3 ? q[2] : q[1];
    if (rest >= 4) value |= q[3] << 8;          // the mode is a 16-bit mask
    if (type != 0x01) return;                   // only the mode
    // the buds report some modes with a different bit than the one used to set them
    if (value == 0x08) value = 0x01;            // off
    if (value == 0x100) value = 0x04;           // transparency
    if (value == anc_code) return;
    anc_code = value;
    const char *nm = anc_name(value);
    if (nm) printf("Buds noise control: %s\n", nm);
    else printf("Buds noise control: code 0x%02x\n", value);
    write_status_file();
}

static void parse_misc(const uint8_t *p, int n) {     // [0, count, (type, value)...]
    if (n < 2) return;
    int count = p[1];
    for (int i = 0; i < count && 2 + 2 * i + 1 < n; i++) {
        int t = p[2 + 2 * i], v = p[3 + 2 * i] == 1;
        if (t == MISC_HIRES && hires != v) { hires = v; printf("Buds hi-res codec: %s\n", v ? "on" : "off"); }
        if (t == MISC_GAME && game != v)   { game = v;  printf("Buds game mode: %s\n", v ? "on" : "off"); }
        if (t == MISC_MULTI && multipoint != v) { multipoint = v; printf("Buds dual connection: %s\n", v ? "on" : "off"); }
    }
    write_status_file();
}

static void handle_frame(const uint8_t *f, int n) {
    if (n < 7) return;
    uint16_t code = (uint16_t)(f[2] | (f[3] << 8));
    int plen = f[5] | (f[6] << 8);
    if (plen > n - 7) plen = n - 7;
    const uint8_t *p = f + 7;
    if (getenv("LHDC_DEBUG")) {
        printf("[buds] code 0x%04x:", code);
        for (int i = 0; i < plen; i++) printf(" %02x", p[i]);
        printf("\n");
    }

    if (waiting && code == (waiting_code | RESP)) {
        waiting = false;
        btstack_run_loop_remove_timer(&resp_timer);
    }
    switch (code) {
        case CMD_BATTERY_REQ | RESP:
            if (plen >= 2 && p[0] == 0) parse_battery(p, plen);
            break;
        case CMD_ANC_REQ | RESP:
            if (plen >= 1 && p[0] == 0) parse_anc(p, plen);
            break;
        case CMD_MISC_REQ | RESP:
            if (plen >= 1 && p[0] == 0) parse_misc(p, plen);
            break;
        case CMD_FIRMWARE_REQ | RESP:
            if (plen > 2 && p[0] == 0) {
                int l = plen - 2;
                if (l > (int)sizeof(firmware) - 1) l = sizeof(firmware) - 1;
                memcpy(firmware, p + 2, l);
                firmware[l] = 0;
                printf("Buds firmware: %s\n", firmware);
                write_status_file();
            }
            break;
        case CMD_SUBSCRIPTION_PUSH:
            if (plen < 1) break;
            if (p[0] == SUB_BATTERY) parse_battery(p, plen);
            else if (p[0] == SUB_ANC) parse_anc(p, plen);
            else if (p[0] == SUB_GAME && plen >= 2) {
                int v = p[1] == 1;
                if (game != v) { game = v; printf("Buds game mode: %s\n", v ? "on" : "off"); write_status_file(); }
            }
            break;
        case CMD_ANC_SET | RESP:
            if (plen >= 1 && p[0] != 0) printf("Buds refused the noise control change (status 0x%02x). They only accept it while worn.\n", p[0]);
            req_anc();                           // read back what the buds actually did
            break;
        case CMD_MISC_SET | RESP:
            req_misc();
            break;
        default:
            break;
    }
    try_send();
}

static void on_data(const uint8_t *d, int n) {
    if (rx_len + n > (int)sizeof(rx)) rx_len = 0;
    memcpy(rx + rx_len, d, n);
    rx_len += n;
    int pos = 0;
    while (pos < rx_len) {
        if (rx[pos] != 0xAA) { pos++; continue; }
        // LEB128 length
        uint32_t len = 0;
        int shift = 0, i = pos + 1;
        bool done = false;
        while (i < rx_len && shift < 28) {
            len |= (uint32_t)(rx[i] & 0x7f) << shift;
            shift += 7;
            if (!(rx[i++] & 0x80)) { done = true; break; }
        }
        if (!done) break;                        // need more bytes
        if (i + (int)len > rx_len) break;
        handle_frame(rx + i, (int)len);
        pos = i + (int)len;
    }
    memmove(rx, rx + pos, rx_len - pos);
    rx_len -= pos;
}

// ------------------------------------------------------------------ connection
static void schedule(void (*fn)(btstack_timer_source_t *), uint32_t ms) {
    btstack_run_loop_remove_timer(&timer);
    btstack_run_loop_set_timer_handler(&timer, fn);
    btstack_run_loop_set_timer(&timer, ms);
    btstack_run_loop_add_timer(&timer);
}

static void retry_channel(void);
static void start_query(btstack_timer_source_t *ts);
static int open_attempt;
static enum { SDP_IDLE, SDP_ACTIVE, SDP_STALE } query_state;

static void rfcomm_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    if (packet_type == RFCOMM_DATA_PACKET) {
        if (open_ok && channel == cid) on_data(packet, size);
        return;
    }
    if (packet_type != HCI_EVENT_PACKET) return;
    switch (hci_event_packet_get_type(packet)) {
        case RFCOMM_EVENT_CHANNEL_OPENED: {
            uint16_t opened_cid = rfcomm_event_channel_opened_get_rfcomm_cid(packet);
            uint8_t status = rfcomm_event_channel_opened_get_status(packet);
            if (!have_addr || opened_cid != cid) {
                // A connection attempt may complete after its A2DP session ends.
                if (status == ERROR_CODE_SUCCESS) rfcomm_disconnect(opened_cid);
                break;
            }
            if (status != ERROR_CODE_SUCCESS) {
                cid = 0;
                printf("Buds control channel failed (0x%02x).\n", status);
                retry_channel();
                break;
            }
            open_ok = true;
            printf("Buds control channel open (battery, noise control).\n");
            start_session();
            break;
        }
        case RFCOMM_EVENT_CAN_SEND_NOW:
            if (open_ok && rfcomm_event_can_send_now_get_rfcomm_cid(packet) == cid) send_head();
            break;
        case RFCOMM_EVENT_CHANNEL_CLOSED:
            if (rfcomm_event_channel_closed_get_rfcomm_cid(packet) != cid) break;
            open_ok = false;
            cid = 0;
            btstack_run_loop_remove_timer(&resp_timer);
            if (have_addr) {
                open_attempt = 0;
                schedule(start_query, 3000);   // recover control channel while A2DP stays up
            }
            break;
        default:
            break;
    }
}

static void retry_channel(void) {
    if (!have_addr) return;
    open_attempt++;
    if (open_attempt <= 5) {
        schedule(start_query, 2500);
    } else {
        if (open_attempt == 6)
            printf("Buds control channel: still retrying in background (every 15 s).\n");
        schedule(start_query, 15000);   // keep trying gently so battery/ANC recover automatically
    }
}

static void sdp_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel; (void)size;
    if (packet_type != HCI_EVENT_PACKET) return;
    switch (hci_event_packet_get_type(packet)) {
        case SDP_EVENT_QUERY_RFCOMM_SERVICE:
            if (query_state == SDP_ACTIVE && !server_channel)
                server_channel = sdp_event_query_rfcomm_service_get_rfcomm_channel(packet);
            break;
        case SDP_EVENT_QUERY_COMPLETE: {
            bool current = query_state == SDP_ACTIVE;
            query_state = SDP_IDLE;
            if (!current) break;
            if (server_channel) {
                if (rfcomm_create_channel(rfcomm_handler, addr, server_channel, &cid) != ERROR_CODE_SUCCESS) {
                    cid = 0;
                    retry_channel();
                }
            } else if (!sdp_spp_fallback) {
                sdp_spp_fallback = true;              // some models use the standard serial port
                schedule(start_query, 200);
            } else {
                printf("These buds have no OPPO/OnePlus control service; battery and noise control unavailable.\n");
            }
            break;
        }
        default:
            break;
    }
}

static void start_query(btstack_timer_source_t *ts) {
    (void)ts;
    if (!have_addr || cid) return;
    if (query_state != SDP_IDLE) {
        // Wait for the previous peer's final callback before reusing the SDP state.
        schedule(start_query, RETRY_MS);
        return;
    }
    server_channel = 0;
    query_state = SDP_ACTIVE;
    uint8_t st = sdp_spp_fallback
        ? sdp_client_query_rfcomm_channel_and_name_for_service_class_uuid(sdp_handler, addr, 0x1101)
        : sdp_client_query_rfcomm_channel_and_name_for_uuid128(sdp_handler, addr, vendor_uuid128);
    if (st != ERROR_CODE_SUCCESS) {
        query_state = SDP_IDLE;
        if (++sdp_attempt < 15) schedule(start_query, RETRY_MS);   // SDP busy
        return;
    }
    sdp_attempt = 0;
}

void oppo_init(void) {
}

void oppo_connect(const bd_addr_t a) {
    if (have_addr) {
        if (!bd_addr_cmp(addr, a)) return;
        oppo_disconnected();
    }
    bd_addr_copy(addr, a);
    have_addr = true;
    case_reported = false;
    case_load();
    sdp_attempt = 0;
    sdp_spp_fallback = false;
    open_attempt = 0;
    schedule(start_query, CONNECT_DELAY_MS);
}

void oppo_disconnected(void) {
    uint16_t old_cid = cid;
    have_addr = false;
    if (query_state == SDP_ACTIVE) query_state = SDP_STALE;
    open_ok = false;
    cid = 0;
    if (old_cid) rfcomm_disconnect(old_cid);
    btstack_run_loop_remove_timer(&timer);
    btstack_run_loop_remove_timer(&resp_timer);
    for (int i = 0; i < 2; i++) { batt[i] = -1; charging[i] = false; }
    case_reported = false;
    write_status_file();
}

// ------------------------------------------------------------------ commands
static int parse_onoff(const char *s) {
    if (!s) return -1;
    if (!_stricmp(s, "on") || !strcmp(s, "1")) return 1;
    if (!_stricmp(s, "off") || !strcmp(s, "0")) return 0;
    return -1;
}

void oppo_command(const char *cmd, char *reply, int reply_len) {
    char buf[128], *w1, *w2;
    char dummy[8];
    if (!reply) { reply = dummy; reply_len = sizeof(dummy); }
    snprintf(buf, sizeof(buf), "%s", cmd);
    w1 = strtok(buf, " \t\r\n");
    w2 = strtok(NULL, " \t\r\n");
    if (!w1 || !_stricmp(w1, "status")) {
        oppo_status_line(reply, reply_len);
        return;
    }
    if (!open_ok) {
        snprintf(reply, reply_len, "The buds' control channel is not connected.");
        return;
    }
    if (!_stricmp(w1, "battery")) {
        queue_msg(CMD_BATTERY_REQ, NULL, 0);
        oppo_status_line(reply, reply_len);
        return;
    }
    if (!_stricmp(w1, "anc")) {
        int v = -1;
        if (!w2) v = -1;
        else if (!_stricmp(w2, "off")) v = 0x01;
        else if (!_stricmp(w2, "transparency") || !_stricmp(w2, "t")) v = 0x04;
        else if (!_stricmp(w2, "on") || !_stricmp(w2, "max")) v = 0x10;
        else if (!_stricmp(w2, "low")) v = 0x40;
        else if (!_stricmp(w2, "medium")) v = 0x20;
        else if (!_stricmp(w2, "smart")) v = 0x80;
        else v = (int)strtol(w2, NULL, 0);
        if (v <= 0 || v > 0xff) {
            snprintf(reply, reply_len, "Use: anc off | transparency | on | low | medium | smart | 0xNN");
            return;
        }
        const uint8_t p[] = { 0x01, 0x01, (uint8_t)v };
        queue_msg(CMD_ANC_SET, p, sizeof(p));
        snprintf(reply, reply_len, "Noise control -> 0x%02x sent.", v);
        return;
    }
    if (!_stricmp(w1, "hires") || !_stricmp(w1, "game")) {
        int v = parse_onoff(w2);
        if (v < 0) { snprintf(reply, reply_len, "Use: %s on | off", w1); return; }
        const uint8_t p[] = { (uint8_t)(!_stricmp(w1, "hires") ? MISC_HIRES : MISC_GAME), (uint8_t)v };
        queue_msg(CMD_MISC_SET, p, sizeof(p));
        snprintf(reply, reply_len, "%s -> %s sent.%s", w1, v ? "on" : "off",
                 !_stricmp(w1, "hires") ? " Reconnect the buds (Stop/Start) so the new codec range is read." : "");
        return;
    }
    snprintf(reply, reply_len, "Commands: status | battery | anc off|transparency|on|low|medium|smart|0xNN | hires on|off | game on|off");
}

void oppo_get_info(int b[3], bool ch[3], int *anc, int *hr, int *gm, bool *op) {
    for (int i = 0; i < 3; i++) { b[i] = batt[i]; ch[i] = charging[i]; }
    *anc = anc_code;
    *hr = hires;
    *gm = game;
    *op = open_ok;
}

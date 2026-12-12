// LHDC v5 Bluetooth streamer for Windows.
//
// Captures what Windows plays (WASAPI loopback), encodes it with the AOSP
// LHDC v5 encoder and streams it over A2DP using BTstack, which drives a
// USB Bluetooth dongle directly through WinUSB.

#define BTSTACK_FILE__ "lhdc_streamer.c"

#include <windows.h>
#include <shellapi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "btstack_config.h"
#include "bluetooth.h"
#include "bluetooth_sdp.h"
#include "btstack_defines.h"
#include "btstack_event.h"
#include "btstack_run_loop.h"
#include "btstack_util.h"
#include "gap.h"
#include "hci.h"
#include "l2cap.h"
#include "classic/a2dp.h"
#include "classic/a2dp_source.h"
#include "classic/avrcp.h"
#include "classic/avrcp_controller.h"
#include "classic/avrcp_target.h"
#include "classic/avdtp.h"
#include "classic/avdtp_source.h"
#include "classic/avdtp_util.h"
#include "classic/sdp_server.h"
#include "classic/sdp_util.h"

#include "lhdc_a2dp.h"
#include "lhdcv5_enc.h"
#include "wasapi_capture.h"
#include <io.h>
#include "oppo_ctrl.h"
#include "tray.h"
#include "update.h"
#include "prefs.h"
#include "usb_radio.h"
#include "btstack_stdin.h"
#include "classic/rfcomm.h"

#define APP_VERSION        "0.9.4"
#define DEVICE_FILE        "lhdc_device.txt"
#define TICK_MS            5
#define CLIMB_INITIAL_MS   10000
#define CLIMB_MAX_MS       60000
#define CLIMB_STABLE_MS    30000
#define MAX_PACKET_QUEUE   48      // encoded packets waiting for the radio
#define RING_HIGH_MS       120     // capture backlog above this is trimmed
#define RING_KEEP_MS       40
#define RECONNECT_MS       800     // quick reconnect after a drop or manual reconnect
#define RECONNECT_IDLE_MS  4000    // after a failed reconnect: listen for the buds this long
#define PAGE_TIMEOUT_SLOTS 0x1400  // 3.20 s per outgoing connection attempt
#define INCOMING_SETUP_MS  600     // buds connected to us: open the audio stream after this
#define VOLUME_POLL_MS     50
#define VOLUME_ECHO_MS     400     // after the buds changed the volume, ignore Windows' echo this long
#define VOLUME_STEP        (1.0f / 16.0f)   // volume-up/down button step

// ------------------------------------------------------------------ options
static char opt_name[64] = "";           // --name: auto-pick the first search result whose name contains this
static char opt_addr[32] = "";            // explicit address
static char opt_dongle[16] = "";          // --dongle vvvv:pppp
static bool opt_list_dongles;
static bool opt_probe_intel;
static DWORD opt_wait_pid;                // restart: wait for the previous instance to end
static usb_radio_t radios[MAX_RADIOS];
static int nradios, radio_used = -1;
static char opt_device[128] = "";         // capture device substring
static int  opt_quality = -1;             // -1 = adaptive, else fixed LHDC_QUALITY_* index
static bool opt_pair_new = false;
static bool opt_visible = false;          // radio test: make the dongle visible to phones
static bool opt_tray = false;            // --tray: no console, icon in the notification area
static bool opt_no_splash = false;       // --no-splash: skip the startup logo overlay
static char opt_send[128] = "";           // --send: command for the running streamer
static bool opt_meter = false;           // capture only: print level and volume, no Bluetooth
static int  opt_volume_mode = 0;          // 0 auto (buds if they can, else software), 1 software only, 2 off
static bool cli_bitrate, cli_volume;      // set on the command line: overrides the saved preference for this run
static uint32_t opt_max_kbps = 0;         // experimental: ask for this max bitrate despite the buds' caps

typedef enum {
    RESTART_KEEP, RESTART_SKIP, RESTART_DONGLE, RESTART_BITRATE, RESTART_VOLUME
} restart_arg_t;

static int launch_argc;
static const char **launch_argv;
static restart_arg_t *restart_args;

// ------------------------------------------------------------------ state
typedef enum {
    APP_IDLE, APP_SCANNING, APP_CONNECTING, APP_CONNECTED, APP_STREAMING
} app_state_t;

static app_state_t state = APP_IDLE;
static bd_addr_t   target_addr;
static bool        have_target;
static bool        target_from_windows;   // address taken from Windows' paired-device list
static int         windows_attempts;
static int         scan_round;
static bool        inquiry_mode_pending;

static uint16_t a2dp_cid;
static uint8_t  local_seid;
static bool     remote_has_lhdc_v5;
static char     remote_codecs[256];

static uint8_t  local_caps[LHDC_V5_INFO_LEN];
static uint8_t  local_config[LHDC_V5_INFO_LEN];
static uint8_t  chosen_config[LHDC_V5_INFO_LEN];   // must stay valid: BTstack keeps a pointer

static uint8_t  sdp_a2dp_source_service_buffer[150];
static uint8_t  sdp_avrcp_target_service_buffer[200];
static uint8_t  sdp_avrcp_controller_service_buffer[200];
static uint16_t avrcp_cid;
static avrcp_playback_status_t play_status = AVRCP_PLAYBACK_STATUS_PLAYING;
static btstack_timer_source_t incoming_timer;
static int      failed_reconnects;
static volatile LONG hci_ready;
static bool     shutting_down;
static bool     awaiting_hci, opt_startup_retry, opt_restore_panel;
static POINT    panel_position;
static volatile LONG startup_timed_out, restart_pending, exit_requested;
static DWORD hci_started_at;
static volatile LONG last_hci_progress;
#define MT7925_CHECK_MS 3000u
#define MT7925_IDLE_MS  2000u
static bool     adapter_start_failed;
static btstack_packet_callback_registration_t hci_event_cb;

static uint32_t capture_rate;
static char     capture_name[256];

// volume: Windows' slider for the captured device is the master
static btstack_timer_source_t volume_timer;
static bool     buds_abs_volume;          // the buds report/accept AVRCP absolute volume
static bool     buds_abs_announced;
static int      buds_volume = -1;         // 0..127 last sent to / reported by the buds
static uint32_t ignore_windows_until;
static float    soft_gain = 1.0f;         // applied to the PCM before encoding
static float    soft_gain_applied = 1.0f; // where the last block ended (ramped to avoid clicks)

// encoder
static lhdcv5_enc_t *enc;
static lhdc_v5_params_t params;
static bool     params_valid;
static uint32_t block_frames;     // samples per channel per 5 ms frame
static uint32_t encoder_mtu;
static uint32_t current_quality;
static uint8_t  lhdc_seq;
static uint32_t rtp_timestamp;

// pacing
static btstack_timer_source_t tick_timer;
static btstack_timer_source_t reconnect_timer;
static btstack_timer_source_t status_timer;
static LARGE_INTEGER qpc_freq, qpc_start;
static uint64_t frames_encoded;
static float   *pcm_float;
static uint8_t *pcm_packed;

// packet queue
typedef struct { uint16_t len; uint32_t ts; uint8_t data[LHDC_MTU_MAX + 2]; } media_packet_t;
static media_packet_t *queue;
static uint32_t q_head, q_tail, q_count;

// stats
static uint32_t stat_packets, stat_dropped_packets, stat_underruns, stat_trimmed;
static uint32_t last_stat_ms, last_congestion_ms, last_quality_change_ms;

static const uint32_t quality_kbps_48k[] = { 64, 160, 192, 256, 320, 400, 500, 900, 1000 };

// ------------------------------------------------------------------ helpers
static uint32_t quality_kbps(uint32_t q) {
    if (q < sizeof(quality_kbps_48k) / sizeof(quality_kbps_48k[0])) {
        if (params.sample_rate == 44100) {
            static const uint32_t k441[] = { 64, 160, 192, 240, 320, 400, 480, 900, 1000 };
            return k441[q];
        }
        return quality_kbps_48k[q];
    }
    return 0;
}

static char target_name[48];   // name of the chosen headphones, if known

// Known headphones live in lhdc_prefs.ini (prefs.c): preferred first, then most recently used.
static void save_device(const bd_addr_t addr) { known_touch(addr, target_name); }

static bool load_device(bd_addr_t addr) {
    known_dev_t *k = known_get(0);
    if (!k) return false;
    bd_addr_copy(addr, k->addr);
    snprintf(target_name, sizeof(target_name), "%s", k->name);
    return true;
}

static void name_from_known(const bd_addr_t addr) {
    known_dev_t *k = known_find(addr);
    if (k && k->name[0]) snprintf(target_name, sizeof(target_name), "%s", k->name);
}

// Saved preferences -> the running options (command-line options win for this run).
void lhdc_usb_set_device_path(const char *path);   // patched BTstack WinUSB transport
void lhdc_set_realtek_chip(uint16_t chip);          // main.c
void lhdc_request_shutdown(void);                  // main.c
void lhdc_arm_shutdown_watchdog(void);             // main.c

// Pick the Bluetooth adapter, load what it needs, and tell the transport which one to open.
static void status_handler(btstack_timer_source_t *ts);
static bool setup_radio(void) {
    nradios = usb_radio_list(radios, MAX_RADIOS);
    radio_used = usb_radio_pick(radios, nradios, opt_dongle[0] ? opt_dongle : prefs()->dongle);
    usb_radio_print(radios, nradios, radio_used);
    status_handler(NULL);
    if (radio_used < 0) {
        printf("No Bluetooth adapter is on the WinUSB driver (see README: Setup). Trying the generic way.\n");
        return true;
    }
    uint16_t realtek_chip = 0;
    if (!usb_radio_prepare(&radios[radio_used], &realtek_chip)) return false;
    if (realtek_chip) lhdc_set_realtek_chip(realtek_chip);
    lhdc_usb_set_device_path(radios[radio_used].path);
    return true;
}

// Quote one argument for the Windows C runtime's command-line parser.
static char *append_quoted_arg(char *out, const char *arg) {
    *out++ = '"';
    while (*arg) {
        size_t slashes = 0;
        while (*arg == '\\') {
            slashes++;
            arg++;
        }
        if (*arg == '"' || !*arg) slashes *= 2;
        if (*arg == '"') slashes++;
        memset(out, '\\', slashes);
        out += slashes;
        if (*arg) *out++ = *arg++;
    }
    *out++ = '"';
    return out;
}

// Start a replacement that waits for this process to release the radio and mutex.
static bool restart_process(bool switch_adapter, bool startup_retry) {
    char exe[MAX_PATH];
    DWORD exe_len = GetModuleFileNameA(NULL, exe, sizeof(exe));
    if (!exe_len || exe_len >= sizeof(exe)) return false;

    size_t capacity = 2 * exe_len + 160;
    for (int i = 1; i < launch_argc; i++) capacity += 2 * strlen(launch_argv[i]) + 3;
    char *cmd = malloc(capacity);
    if (!cmd) return false;

    char *out = append_quoted_arg(cmd, exe);
    for (int i = 1; i < launch_argc; i++) {
        restart_arg_t kind = restart_args[i];
        if (kind == RESTART_SKIP || (kind == RESTART_DONGLE && switch_adapter) ||
            (kind == RESTART_BITRATE && !cli_bitrate) || (kind == RESTART_VOLUME && !cli_volume))
            continue;
        *out++ = ' ';
        out = append_quoted_arg(out, launch_argv[i]);
    }
    POINT pos;
    if (tray_panel_position(&pos))
        out += snprintf(out, capacity - (size_t)(out - cmd), " --restore-panel %ld %ld", pos.x, pos.y);
    snprintf(out, capacity - (size_t)(out - cmd), "%s%s --wait-pid %lu",
             opt_tray ? "" : " --tray", startup_retry ? " --startup-retry" : "", GetCurrentProcessId());

    STARTUPINFOA si = {0};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    BOOL started = CreateProcessA(exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(cmd);
    if (!started) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

static bool request_restart(bool switch_adapter, bool startup_retry) {
    if (InterlockedCompareExchange(&restart_pending, 1, 0)) return false;
    if (restart_process(switch_adapter, startup_retry)) return true;
    InterlockedExchange(&restart_pending, 0);
    return false;
}

static bool restart_self(bool switch_adapter) {
    return request_restart(switch_adapter, false);
}

static int quality_for_kbps(int k) {
    if (k == 400) return LHDC_QUALITY_LOW;
    if (k == 500) return LHDC_QUALITY_MID;
    if (k == 900) return LHDC_QUALITY_HIGH;
    if (k == 1000) return LHDC_QUALITY_HIGH1;
    return -1;
}

static void apply_prefs(void) {
    if (!cli_bitrate) opt_quality = quality_for_kbps(prefs()->bitrate);
    if (!cli_volume) opt_volume_mode = prefs()->volume_mode;
}

static void queue_reset(void) { q_head = q_tail = q_count = 0; }

static void stop_streaming(void) {
    btstack_run_loop_remove_timer(&tick_timer);
    queue_reset();
    if (enc) {
        lhdcv5_enc_free(enc);
        enc = NULL;
    }
}

static void schedule_reconnect(void);
void lhdc_quit(void);

static void start_connect(void) {
    if (shutting_down || !have_target) return;
    printf("Connecting to %s ...\n", bd_addr_to_str(target_addr));
    gap_connectable_control(0);   // clone CSR chips: keep the radio free for the outgoing page
    remote_has_lhdc_v5 = false;
    params_valid = false;
    remote_codecs[0] = 0;
    state = APP_CONNECTING;
    uint8_t status = a2dp_source_establish_stream(target_addr, &a2dp_cid);
    if (status != ERROR_CODE_SUCCESS) {
        printf("  could not start connection (status 0x%02x)\n", status);
        schedule_reconnect();
    }
}

static void start_scan(void);

static const char windows_bluetooth_devices[] =
    "SYSTEM\\CurrentControlSet\\Services\\BTHPORT\\Parameters\\Devices";

static bool read_windows_bluetooth_name(HKEY devices, const char *entry, char *out, size_t out_len) {
    HKEY device;
    if (RegOpenKeyExA(devices, entry, 0, KEY_QUERY_VALUE, &device) != ERROR_SUCCESS) return false;
    BYTE data[512] = {0};
    DWORD len = sizeof(data), type;
    LONG result = RegQueryValueExW(device, L"Name", NULL, &type, data, &len);
    RegCloseKey(device);
    if (result != ERROR_SUCCESS || !len) return false;

    char name[sizeof(data) + 1];
    if (type == REG_SZ) {
        wchar_t wide[sizeof(data) / sizeof(wchar_t) + 1] = {0};
        memcpy(wide, data, len);
        if (!WideCharToMultiByte(CP_UTF8, 0, wide, -1, name, sizeof(name), NULL, NULL)) return false;
    } else if (type == REG_BINARY) {
        memcpy(name, data, len);
        name[len] = '\0';
    } else {
        return false;
    }
    snprintf(out, out_len, "%s", name);
    return out[0] != '\0';
}

static bool windows_bluetooth_name(const bd_addr_t addr, char *out, size_t out_len) {
    HKEY devices;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, windows_bluetooth_devices, 0, KEY_READ, &devices) != ERROR_SUCCESS)
        return false;
    char entry[13];
    snprintf(entry, sizeof(entry), "%02x%02x%02x%02x%02x%02x",
             addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]);
    bool found = read_windows_bluetooth_name(devices, entry, out, out_len);
    RegCloseKey(devices);
    return found;
}

// Look up a paired device by name when a direct connection may work without a search.
static bool find_in_windows_paired(const char *needle, bd_addr_t out, char *name_out, size_t name_len) {
    HKEY devs;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, windows_bluetooth_devices, 0, KEY_READ, &devs) != ERROR_SUCCESS)
        return false;
    bool found = false;
    for (DWORD i = 0; !found; i++) {
        char sub[64];
        DWORD sub_len = sizeof(sub);
        if (RegEnumKeyExA(devs, i, sub, &sub_len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        if (strlen(sub) != 12) continue;
        char name[513];
        if (!read_windows_bluetooth_name(devs, sub, name, sizeof(name))) continue;
        size_t hn = strlen(name), nn = strlen(needle);
        bool match = false;
        for (size_t k = 0; k + nn <= hn && !match; k++) match = _strnicmp(name + k, needle, nn) == 0;
        if (!match) continue;
        bool ok = true;
        for (int b = 0; b < 6 && ok; b++) {
            unsigned v;
            if (sscanf(sub + 2 * b, "%2x", &v) != 1) ok = false;
            else out[b] = (uint8_t)v;
        }
        if (!ok) continue;
        snprintf(name_out, name_len, "%s", name);
        found = true;
    }
    RegCloseKey(devs);
    return found;
}

static void reconnect_handler(btstack_timer_source_t *ts) {
    (void)ts;
    if (state == APP_IDLE && target_from_windows && ++windows_attempts >= 3) {
        printf("Direct connection did not work; falling back to searching.\n");
        target_from_windows = false;
        have_target = false;
        start_scan();
        return;
    }
    if (state == APP_IDLE) start_connect();
}

static void schedule_reconnect(void) {
    if (shutting_down) return;
    state = APP_IDLE;
    // While waiting, listen so the buds can connect to us themselves (they do this when
    // taken out of the case). Alternate short connection attempts with longer listening.
    gap_connectable_control(1);
    uint32_t wait = failed_reconnects == 0 ? RECONNECT_MS : RECONNECT_IDLE_MS;
    btstack_run_loop_remove_timer(&reconnect_timer);
    btstack_run_loop_set_timer_handler(&reconnect_timer, reconnect_handler);
    btstack_run_loop_set_timer(&reconnect_timer, wait);
    btstack_run_loop_add_timer(&reconnect_timer);
}

static void start_scan(void) {
    printf("Searching for headphones whose name contains \"%s\".\n", opt_name);
    printf("Put the buds in pairing mode now (buds in the case, lid open, hold the case button).\n");
    state = APP_SCANNING;
    scan_round = 0;
    gap_connectable_control(0);   // clone CSR chips: keep the radio free for the search
    gap_inquiry_start(10);
}

// Some clone CSR dongles return nothing in the extended (EIR) search mode, so later
// rounds cycle through the older modes: 2 = with names, 1 = with signal strength, 0 = basic.
static void next_scan_round(void) {
    scan_round++;
    uint8_t mode = (uint8_t)(2 - (scan_round % 3));
    printf("Not found yet, searching again (search mode %u)... (or use --addr XX:XX:XX:XX:XX:XX)\n", mode);
    if (hci_can_send_command_packet_now()) {
        inquiry_mode_pending = true;
        hci_send_cmd(&hci_write_inquiry_mode, mode);
    } else {
        gap_inquiry_start(10);
    }
}

// ------------------------------------------------------------------ pairing menu
// "scan" lists everything nearby (no auto-pick); "connect ADDR" picks one; "forget" drops
// the remembered headphones. Results go to the control window and to `--send devices`.
typedef struct {
    bd_addr_t addr;
    char      name[48];
    uint32_t  cod;
    uint8_t   psrm;          // page scan repetition mode, for the name request
    uint16_t  clock_offset;
    bool      name_asked;
} found_dev_t;

static found_dev_t found[TRAY_MAX_FOUND];
static int         nfound;
typedef struct {
    bd_addr_t addr;
    char name[48];
} incoming_peer_t;

static incoming_peer_t incoming_peers[TRAY_MAX_INCOMING];
static int         nincoming_peers;
static bool        menu_scan;        // a search from the menu is running
static bool        menu_scanned;     // ... and has finished at least once
static int         menu_round;
static bool        name_pending;     // a remote name request is outstanding

static bool cod_is_audio(uint32_t cod) { return ((cod >> 8) & 0x1f) == 0x04; }

static found_dev_t *found_add(const bd_addr_t addr) {
    for (int i = 0; i < nfound; i++) if (!bd_addr_cmp(found[i].addr, addr)) return &found[i];
    if (nfound >= TRAY_MAX_FOUND) return NULL;
    found_dev_t *d = &found[nfound++];
    memset(d, 0, sizeof(*d));
    bd_addr_copy(d->addr, addr);
    return d;
}

static incoming_peer_t *incoming_peer(const bd_addr_t addr) {
    for (int i = 0; i < nincoming_peers; i++)
        if (!bd_addr_cmp(incoming_peers[i].addr, addr)) return &incoming_peers[i];
    return NULL;
}

// Incoming ACL requests are independent of discovery. Keep their names across scans.
static bool remember_incoming_peer(const bd_addr_t addr) {
    if (incoming_peer(addr)) return false;
    if (nincoming_peers == TRAY_MAX_INCOMING) nincoming_peers--;
    memmove(incoming_peers + 1, incoming_peers, nincoming_peers * sizeof(incoming_peers[0]));
    incoming_peer_t *peer = &incoming_peers[0];
    memset(peer, 0, sizeof(*peer));
    bd_addr_copy(peer->addr, addr);
    nincoming_peers++;
    for (int i = 0; i < nfound; i++) {
        if (!bd_addr_cmp(found[i].addr, addr) && found[i].name[0]) {
            snprintf(peer->name, sizeof(peer->name), "%s", found[i].name);
            return true;
        }
    }
    known_dev_t *known = known_find(addr);
    if (!known || !known->name[0])
        windows_bluetooth_name(addr, peer->name, sizeof(peer->name));
    return true;
}

static void select_peer_name(const bd_addr_t addr) {
    target_name[0] = 0;
    for (int i = 0; i < nfound; i++) {
        if (!bd_addr_cmp(found[i].addr, addr) && found[i].name[0]) {
            snprintf(target_name, sizeof(target_name), "%s", found[i].name);
            return;
        }
    }
    name_from_known(addr);
    if (target_name[0]) return;
    incoming_peer_t *peer = incoming_peer(addr);
    if (peer && peer->name[0]) {
        snprintf(target_name, sizeof(target_name), "%s", peer->name);
    } else if (!peer) {
        windows_bluetooth_name(addr, target_name, sizeof(target_name));
    }
}

static void menu_scan_finish(void) {
    menu_scan = false;
    menu_scanned = true;
    if (state == APP_SCANNING) {
        if (have_target) schedule_reconnect();
        else { state = APP_IDLE; gap_connectable_control(1); }
    }
    status_handler(NULL);
    int audio = 0;
    for (int i = 0; i < nfound; i++) if (cod_is_audio(found[i].cod)) audio++;
    printf("Search finished: %d device(s), %d of them audio.\n", nfound, audio);
    for (int i = 0; i < nfound; i++)
        printf("  %d) %s  %s%s\n", i + 1, bd_addr_to_str(found[i].addr), found[i].name[0] ? found[i].name : "(no name)",
               cod_is_audio(found[i].cod) ? "" : "  [not audio]");
}

// After the inquiry: ask the devices that did not send their name for it, one at a time.
static void menu_scan_next_name(void) {
    for (int i = 0; i < nfound; i++) {
        if (found[i].name[0] || found[i].name_asked) continue;
        found[i].name_asked = true;
        if (gap_remote_name_request(found[i].addr, found[i].psrm, found[i].clock_offset | 0x8000) == 0) {
            name_pending = true;
            return;
        }
    }
    menu_scan_finish();
}

static void menu_scan_start(char *reply, int reply_len) {
    if (menu_scan) { snprintf(reply, reply_len, "Already searching."); return; }
    bool searching_while_idle = state == APP_IDLE || state == APP_SCANNING;
    if (searching_while_idle)
        gap_connectable_control(0);   // clone CSR chips: keep the radio free for the search
    int status = gap_inquiry_start(10);
    if (status != ERROR_CODE_SUCCESS) {
        if (state == APP_IDLE) gap_connectable_control(1);
        snprintf(reply, reply_len, "Could not start Bluetooth search (status 0x%02x). Try again.", status);
        return;
    }
    nfound = 0;
    menu_scan = true;
    menu_round = 0;
    name_pending = false;
    if (searching_while_idle) {
        btstack_run_loop_remove_timer(&reconnect_timer);
        state = APP_SCANNING;
    }
    status_handler(NULL);
    tray_show_headphones();
    printf("Searching for Bluetooth devices for about 13 s (put the headphones in pairing mode).\n");
    snprintf(reply, reply_len, "Searching for about 13 s. Results appear in the LHDC Streamer window.");
}

static void menu_inquiry_complete(void) {
    // Clone CSR chips sometimes find nothing in one search mode; try the others before giving up.
    if (nfound == 0 && ++menu_round < 3) {
        uint8_t mode = (uint8_t)(2 - (menu_round % 3));
        printf("Nothing yet, searching again (search mode %u)...\n", mode);
        if (hci_can_send_command_packet_now()) {
            inquiry_mode_pending = true;
            hci_send_cmd(&hci_write_inquiry_mode, mode);
        } else if (gap_inquiry_start(10) != ERROR_CODE_SUCCESS) {
            menu_scan_finish();
        }
        return;
    }
    menu_scan_next_name();
}

static void menu_connect(const char *arg, char *reply, int reply_len) {
    bd_addr_t addr;
    if (!sscanf_bd_addr(arg, addr)) { snprintf(reply, reply_len, "Use: connect AA:BB:CC:DD:EE:FF"); return; }
    if (menu_scan) { gap_inquiry_stop(); menu_scan = false; menu_scanned = true; }
    bool same = have_target && !bd_addr_cmp(addr, target_addr);
    if (same && state >= APP_CONNECTED) { snprintf(reply, reply_len, "Already connected to %s.", bd_addr_to_str(addr)); return; }
    select_peer_name(addr);
    bd_addr_copy(target_addr, addr);
    have_target = true;
    target_from_windows = false;
    failed_reconnects = 0;
    printf("Switching to %s%s%s.%s\n", bd_addr_to_str(addr), target_name[0] ? " " : "", target_name,
           known_find(addr) ? "" : " If pairing is needed, put the headphones in pairing mode.");
    if (a2dp_cid && state >= APP_CONNECTED) {
        a2dp_source_disconnect(a2dp_cid);          // the reconnect after the release goes to the new target
    } else if (state != APP_CONNECTING) {
        btstack_run_loop_remove_timer(&reconnect_timer);
        start_connect();
    }                                              // APP_CONNECTING: the old attempt is rejected when it lands
    snprintf(reply, reply_len, "Connecting to %s%s%s.", target_name[0] ? target_name : "", target_name[0] ? " " : "",
             bd_addr_to_str(addr));
}

static void menu_forget(char *reply, int reply_len) {
    if (!have_target) { snprintf(reply, reply_len, "No headphones are remembered."); return; }
    printf("Forgetting %s %s.\n", bd_addr_to_str(target_addr), target_name);
    gap_drop_link_key_for_bd_addr(target_addr);
    known_remove(target_addr);
    have_target = false;
    target_from_windows = false;
    target_name[0] = 0;
    btstack_run_loop_remove_timer(&reconnect_timer);
    bool connected = a2dp_cid && state >= APP_CONNECTED;
    if (connected) a2dp_source_disconnect(a2dp_cid);
    if (load_device(target_addr)) {                // next known headphones, if any
        have_target = true;
        if (!connected && state == APP_IDLE) schedule_reconnect();
        snprintf(reply, reply_len, "Forgotten. Switching to %s.", target_name[0] ? target_name : bd_addr_to_str(target_addr));
    } else {
        snprintf(reply, reply_len, "Forgotten. Search to pick headphones again.");
    }
}

static void menu_devices(char *reply, int reply_len) {
    int n = snprintf(reply, reply_len, "%s", menu_scan ? "Searching...\n" : "");
    if (!nfound) { snprintf(reply + n, reply_len - n, "No devices found yet (use: scan)."); return; }
    for (int i = 0; i < nfound && n < reply_len; i++)
        n += snprintf(reply + n, reply_len - n, "%s  %s%s\n", bd_addr_to_str(found[i].addr),
                      found[i].name[0] ? found[i].name : "(no name)", cod_is_audio(found[i].cod) ? "" : "  [not audio]");
}

// ------------------------------------------------------------------ encoder
static bool setup_encoder(void) {
    if (!params_valid) {
        printf("No usable LHDC v5 configuration was agreed with the headphones.\n");
        return false;
    }
    int max_payload = a2dp_max_media_payload_size(a2dp_cid, local_seid);
    if (max_payload <= 2) {
        printf("Bluetooth link MTU too small (%d)\n", max_payload);
        return false;
    }
    encoder_mtu = (uint32_t)max_payload - 2;           // 2-byte LHDC media header
    if (encoder_mtu > LHDC_MTU_MAX) encoder_mtu = LHDC_MTU_MAX;
    if (encoder_mtu < LHDC_MTU_MIN) {
        printf("Bluetooth link MTU %u is below the LHDC minimum %u\n", encoder_mtu, LHDC_MTU_MIN);
        return false;
    }

    // start at 500 kbps when more is allowed: the adaptive logic climbs from there if the radio
    // keeps up (starting at the top floods the link while it is still settling)
    uint32_t quality = params.max_bitrate_index;
    if (quality > LHDC_QUALITY_MID && params.min_bitrate_index <= LHDC_QUALITY_MID) quality = LHDC_QUALITY_MID;
    if (opt_quality >= 0) {
        quality = (uint32_t)opt_quality;
        if (quality < params.min_bitrate_index) quality = params.min_bitrate_index;
        if (quality > params.max_bitrate_index) quality = params.max_bitrate_index;
    }

    enc = lhdcv5_enc_new(LHDC_VERSION_1);
    if (!enc) { printf("LHDC: out of memory\n"); return false; }
    uint32_t interval = params.low_latency ? LHDC_ENC_INTERVAL_10MS : LHDC_ENC_INTERVAL_20MS;
    int32_t r = lhdcv5_enc_init_encoder(enc, params.sample_rate, params.bits_per_sample,
                                        quality, encoder_mtu, interval);
    if (r == LHDC_FRET_SUCCESS) r = lhdcv5_enc_set_min_bitrate_index(enc, params.min_bitrate_index);
    if (r == LHDC_FRET_SUCCESS && params.max_bitrate_index >= LHDC_QUALITY_LOW)
        r = lhdcv5_enc_set_max_bitrate_index(enc, params.max_bitrate_index);
    if (r == LHDC_FRET_SUCCESS) r = lhdcv5_enc_set_bitrate_index(enc, quality, true);
    if (r == LHDC_FRET_SUCCESS) r = lhdcv5_enc_get_block_size(enc, &block_frames);
    if (r != LHDC_FRET_SUCCESS || block_frames == 0) {
        printf("LHDC encoder setup failed (%d)\n", (int)r);
        lhdcv5_enc_free(enc);
        enc = NULL;
        return false;
    }
    current_quality = quality;

    free(pcm_float);
    free(pcm_packed);
    pcm_float = (float *)malloc(sizeof(float) * 2 * block_frames);
    pcm_packed = (uint8_t *)malloc((size_t)block_frames * 2 * 3);
    if (!pcm_float || !pcm_packed) return false;

    printf("LHDC v5 encoder: %u Hz, %u-bit, %u kbps (range %u-%u), %s, MTU %u\n",
           params.sample_rate, params.bits_per_sample, quality_kbps(quality),
           quality_kbps(params.min_bitrate_index), quality_kbps(params.max_bitrate_index),
           params.low_latency ? "low-latency 10 ms" : "20 ms interval", encoder_mtu);

    return true;
}

static void set_quality(uint32_t q, uint32_t now) {
    if (q == current_quality || !enc) return;
    if (lhdcv5_enc_set_bitrate_index(enc, q, true) == LHDC_FRET_SUCCESS) {
        printf("Bitrate -> %u kbps\n", quality_kbps(q));
        current_quality = q;
        last_quality_change_ms = now;
    }
}

static void pack_pcm(uint32_t frames) {
    uint32_t n = frames * 2;
    float g0 = soft_gain_applied, g1 = soft_gain;
    soft_gain_applied = g1;
    for (uint32_t i = 0; i < n; i++) {
        float f = pcm_float[i];
        if (g0 != 1.0f || g1 != 1.0f) f *= g0 + (g1 - g0) * (float)(i / 2) / (float)frames;
        if (f > 1.0f) f = 1.0f;
        if (f < -1.0f) f = -1.0f;
        if (params.bits_per_sample == 24) {
            int32_t v = (int32_t)(f * 8388607.0f);
            pcm_packed[i * 3]     = (uint8_t)(v & 0xff);
            pcm_packed[i * 3 + 1] = (uint8_t)((v >> 8) & 0xff);
            pcm_packed[i * 3 + 2] = (uint8_t)((v >> 16) & 0xff);
        } else {
            int32_t v = (int32_t)(f * 32767.0f);
            pcm_packed[i * 2]     = (uint8_t)(v & 0xff);
            pcm_packed[i * 2 + 1] = (uint8_t)((v >> 8) & 0xff);
        }
    }
}

static void enqueue_packet(const uint8_t *data, uint32_t len, uint32_t frames, uint32_t ts) {
    if (q_count == MAX_PACKET_QUEUE) {           // radio can't keep up: drop oldest
        q_head = (q_head + 1) % MAX_PACKET_QUEUE;
        q_count--;
        stat_dropped_packets++;
    }
    media_packet_t *p = &queue[q_tail];
    p->data[0] = (uint8_t)((frames & 0x3f) << 2);  // latency:2 (0), frame_count:6
    p->data[1] = lhdc_seq++;
    memcpy(&p->data[2], data, len);
    p->len = (uint16_t)(len + 2);
    p->ts = ts;
    q_tail = (q_tail + 1) % MAX_PACKET_QUEUE;
    q_count++;
}

static void encode_available(void) {
    static uint8_t out[LHDC_MTU_MAX];
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    uint64_t elapsed = (uint64_t)(now.QuadPart - qpc_start.QuadPart);
    uint64_t due = elapsed * params.sample_rate / (uint64_t)qpc_freq.QuadPart;

    // keep capture latency bounded (clock drift between sound card and PC timer)
    uint32_t high = params.sample_rate * RING_HIGH_MS / 1000;
    if (wasapi_capture_available() > high) {
        stat_trimmed += wasapi_capture_trim(params.sample_rate * RING_KEEP_MS / 1000);
    }

    int budget = 40; // never spend more than 200 ms of audio per tick
    while (frames_encoded + block_frames <= due && budget-- > 0) {
        uint32_t got = wasapi_capture_read(pcm_float, block_frames);
        if (got < block_frames) {
            memset(pcm_float + got * 2, 0, sizeof(float) * 2 * (block_frames - got));
            if (got > 0) stat_underruns++;
        }
        pack_pcm(block_frames);
        size_t pcm_bytes = (size_t)block_frames * 2 * (params.bits_per_sample / 8);
        uint32_t written = 0, frames = 0;
        int32_t r = lhdcv5_enc_encode(enc, pcm_packed, pcm_bytes, out, sizeof(out), &written, &frames);
        if (r != LHDC_FRET_SUCCESS) {
            printf("LHDC encode error %d\n", (int)r);
            break;
        }
        if (written > 0 && frames > 0 && written <= encoder_mtu) {
            enqueue_packet(out, written, frames, rtp_timestamp);
            rtp_timestamp += frames * block_frames;
        }
        frames_encoded += block_frames;
    }
    if (frames_encoded + block_frames <= due) {   // fell far behind (e.g. PC stalled): skip ahead
        frames_encoded = due;
    }
}

static uint32_t climb_wait_ms = CLIMB_INITIAL_MS;
static bool     just_climbed;
static uint32_t last_sent_packets, last_progress_ms;

static void adapt_bitrate(uint32_t now) {
    if (opt_quality >= 0 || !enc) return;
    uint8_t max_q = params.max_bitrate_index;
    // CSR8510 clones (0a12:0001) have a tiny 310x10 ACL buffer and deadlock above 500 kbps.
    if (radio_used >= 0 && radios[radio_used].vid == 0x0a12 && radios[radio_used].pid == 0x0001 &&
        max_q > LHDC_QUALITY_MID) {
        max_q = LHDC_QUALITY_MID;
    }
    if (max_q < params.min_bitrate_index) max_q = params.min_bitrate_index;
    if (current_quality > max_q) {
        // Returning from a fixed rate can leave both the encoder and queued packets
        // above the adapter's adaptive limit even when there is no congestion yet.
        set_quality(max_q, now);
        if (current_quality == max_q) {
            stat_dropped_packets += q_count;
            queue_reset();
            just_climbed = false;
            last_congestion_ms = now;
        }
        return;
    }
    // congestion: step down quickly; recovery: step up slowly, and more slowly each time
    // a step up did not hold (so it does not keep bouncing off the radio's limit)
    if (q_count > MAX_PACKET_QUEUE / 2) {
        // step down at once, then at most every 1.5 s while the queue stays congested
        // (the queue needs a moment to drain after a step)
        if ((now - last_congestion_ms > 500 || now - last_quality_change_ms > 1500) &&
            current_quality > params.min_bitrate_index) {
            if (just_climbed) {
                climb_wait_ms *= 2;
                if (climb_wait_ms > CLIMB_MAX_MS) climb_wait_ms = CLIMB_MAX_MS;
            }
            just_climbed = false;
            set_quality(current_quality - 1, now);
        }
        last_congestion_ms = now;
    } else {
        if (just_climbed && now - last_quality_change_ms >= CLIMB_STABLE_MS &&
            now - last_congestion_ms >= CLIMB_STABLE_MS) {
            just_climbed = false;
            climb_wait_ms = CLIMB_INITIAL_MS;
        }
        if (q_count <= 2 && current_quality < max_q &&
            now - last_congestion_ms >= climb_wait_ms && now - last_quality_change_ms >= climb_wait_ms) {
            uint32_t next_quality = current_quality + 1;
            set_quality(next_quality, now);
            if (current_quality == next_quality) just_climbed = true;
        }
    }
}

static void tick_handler(btstack_timer_source_t *ts) {
    if (state != APP_STREAMING || !enc) return;
    uint32_t now = btstack_run_loop_get_time_ms();
    adapt_bitrate(now);
    encode_available();
    if (q_count > 0) a2dp_source_stream_endpoint_request_can_send_now(a2dp_cid, local_seid);

    if (stat_packets != last_sent_packets) {
        last_sent_packets = stat_packets;
        last_progress_ms = now;
    } else if (q_count >= MAX_PACKET_QUEUE && now - last_progress_ms >= 5000) {
        printf("Audio stream stalled (radio queue full for 5 s); resetting connection.\n");
        last_progress_ms = now;
        if (opt_tray && restart_self(false)) { lhdc_quit(); return; }
        if (a2dp_cid) a2dp_source_disconnect(a2dp_cid);
        return;
    }

    if (now - last_stat_ms >= 10000) {
        printf("[stats] packets %u, queue %u, dropped %u, bitrate %u kbps, capture gaps %u, trimmed %u frames\n",
               stat_packets, q_count, stat_dropped_packets, quality_kbps(current_quality), stat_underruns, stat_trimmed);
        last_stat_ms = now;
    }
    btstack_run_loop_set_timer(ts, TICK_MS);
    btstack_run_loop_add_timer(ts);
}

static void start_streaming_clock(void) {
    queue_reset();
    frames_encoded = 0;
    rtp_timestamp = 0;
    stat_packets = stat_dropped_packets = stat_underruns = stat_trimmed = 0;
    last_sent_packets = 0;
    climb_wait_ms = CLIMB_INITIAL_MS;
    just_climbed = false;
    last_progress_ms = btstack_run_loop_get_time_ms();
    wasapi_capture_trim(params.sample_rate * RING_KEEP_MS / 1000);
    QueryPerformanceFrequency(&qpc_freq);
    QueryPerformanceCounter(&qpc_start);
    last_stat_ms = last_congestion_ms = last_quality_change_ms = btstack_run_loop_get_time_ms();
    btstack_run_loop_remove_timer(&tick_timer);
    btstack_run_loop_set_timer_handler(&tick_timer, tick_handler);
    btstack_run_loop_set_timer(&tick_timer, TICK_MS);
    btstack_run_loop_add_timer(&tick_timer);
}

static void send_one_packet(void) {
    if (q_count == 0) return;
    media_packet_t *p = &queue[q_head];
    uint8_t status = a2dp_source_stream_send_media_payload_rtp(a2dp_cid, local_seid, 0, p->ts, p->data, p->len);
    if (status == ERROR_CODE_SUCCESS) {
        q_head = (q_head + 1) % MAX_PACKET_QUEUE;
        q_count--;
        stat_packets++;
    } else if (status == ERROR_CODE_MEMORY_CAPACITY_EXCEEDED) {
        printf("Packet larger than link MTU, dropping\n");
        q_head = (q_head + 1) % MAX_PACKET_QUEUE;
        q_count--;
        stat_dropped_packets++;
    }
    if (q_count > 0) a2dp_source_stream_endpoint_request_can_send_now(a2dp_cid, local_seid);
}

// ------------------------------------------------------------------ volume
// The buds get their own volume, separate from the speakers (VB-Cable ignores Windows'
// device volume, and roomfix keeps its own). The master is this program's own slider,
// "LHDC buds", in the Windows Volume Mixer / taskbar volume flyout; Windows remembers it.
//  - buds with AVRCP absolute volume: we send the slider position to the buds, which
//    turn down in their own amplifier (no bits lost); the buds' own volume gesture
//    moves the slider back.
//  - otherwise: we scale the audio in software before encoding (24-bit keeps the detail).
static float slider_to_gain(float s) {      // audio taper: 50% = -18 dB, 10% = -60 dB
    return s * s * s;
}
static uint8_t scalar_to_abs(float s) {
    int v = (int)(s * 127.0f + 0.5f);
    return (uint8_t)(v < 0 ? 0 : v > 127 ? 127 : v);
}

static void volume_handler(btstack_timer_source_t *ts) {
    wasapi_volume_t v;
    wasapi_get_volume(&v);
    uint32_t now = btstack_run_loop_get_time_ms();
    if (v.valid && opt_volume_mode != 2) {
        if (opt_volume_mode == 0 && buds_abs_volume && avrcp_cid) {
            soft_gain = v.mute ? 0.0f : 1.0f;
            uint8_t a = scalar_to_abs(v.scalar);
            if ((int)a != buds_volume && (int32_t)(now - ignore_windows_until) >= 0) {
                if (avrcp_controller_set_absolute_volume(avrcp_cid, a) == ERROR_CODE_SUCCESS) buds_volume = a;
            }
        } else {
            soft_gain = v.mute ? 0.0f : slider_to_gain(v.scalar);
        }
    } else {
        soft_gain = 1.0f;
    }
    btstack_run_loop_set_timer(ts, VOLUME_POLL_MS);
    btstack_run_loop_add_timer(ts);
}

static void start_volume_poll(void) {
    btstack_run_loop_remove_timer(&volume_timer);
    btstack_run_loop_set_timer_handler(&volume_timer, volume_handler);
    btstack_run_loop_set_timer(&volume_timer, VOLUME_POLL_MS);
    btstack_run_loop_add_timer(&volume_timer);
}

static void volume_step(int dir) {
    wasapi_volume_t v;
    wasapi_get_volume(&v);
    if (!v.valid) return;
    float s = v.scalar + dir * VOLUME_STEP;
    wasapi_request_volume(s);
    printf("Buds: volume %s -> %d%%\n", dir > 0 ? "up" : "down", (int)((s < 0 ? 0 : s > 1 ? 1 : s) * 100.0f + 0.5f));
}

// Keyboard volume keys: dir +1 / -1 steps the level (and unmutes), 0 toggles mute.
// Key repeat is faster than the slider is read back, so keep our own target meanwhile.
static void volume_key(int dir) {
    static float target;
    static bool muted;
    static uint32_t last_ms;
    wasapi_volume_t v;
    wasapi_get_volume(&v);
    if (!v.valid) return;
    uint32_t now = btstack_run_loop_get_time_ms();
    if (!last_ms || now - last_ms > 400) { target = v.scalar; muted = v.mute; }
    last_ms = now;
    if (dir == 0) {
        muted = !muted;
    } else {
        target += dir * VOLUME_STEP;
        target = target < 0.0f ? 0.0f : target > 1.0f ? 1.0f : target;
        muted = false;
        wasapi_request_volume(target);
    }
    wasapi_request_mute(muted);
}

// ------------------------------------------------------------------ AVRCP (buds' touch controls)
static void press_media_key(WORD vk) {
    INPUT in[2];
    memset(in, 0, sizeof(in));
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = vk;
    in[1] = in[0];
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

// Forward the absolute command so playback controls used in Windows cannot make
// the last status we reported to the earbuds suppress a valid button press.
static bool send_playback_command(UINT command) {
    HWND foreground = GetForegroundWindow();
    if (foreground && PostMessageW(foreground, WM_APPCOMMAND, (WPARAM)foreground,
                                   MAKELPARAM(0, command | FAPPCOMMAND_KEY))) {
        return true;
    }
    printf("Could not forward the buds' playback command to Windows.\n");
    return false;
}

static void set_play_status(avrcp_playback_status_t st) {
    play_status = st;
    if (avrcp_cid) avrcp_target_set_playback_status(avrcp_cid, st);
}

static void avrcp_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel; (void)size;
    if (packet_type != HCI_EVENT_PACKET || hci_event_packet_get_type(packet) != HCI_EVENT_AVRCP_META) return;
    switch (packet[2]) {
        case AVRCP_SUBEVENT_CONNECTION_ESTABLISHED:
            if (avrcp_subevent_connection_established_get_status(packet) != ERROR_CODE_SUCCESS) {
                printf("Touch controls unavailable (AVRCP status 0x%02x)\n",
                       avrcp_subevent_connection_established_get_status(packet));
                break;
            }
            avrcp_cid = avrcp_subevent_connection_established_get_avrcp_cid(packet);
            avrcp_target_support_event(avrcp_cid, AVRCP_NOTIFICATION_EVENT_PLAYBACK_STATUS_CHANGED);
            avrcp_target_support_event(avrcp_cid, AVRCP_NOTIFICATION_EVENT_TRACK_CHANGED);
            avrcp_target_set_playback_status(avrcp_cid, play_status);
            avrcp_controller_enable_notification(avrcp_cid, AVRCP_NOTIFICATION_EVENT_BATT_STATUS_CHANGED);
            if (opt_volume_mode == 0)
                avrcp_controller_enable_notification(avrcp_cid, AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED);
            printf("Touch controls connected: play/pause and track skip control Windows media.\n");
            break;
        case AVRCP_SUBEVENT_CONNECTION_RELEASED:
            avrcp_cid = 0;
            buds_abs_volume = false;
            buds_abs_announced = false;
            buds_volume = -1;
            break;
        default:
            break;
    }
}

static void avrcp_target_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel; (void)size;
    if (packet_type != HCI_EVENT_PACKET || hci_event_packet_get_type(packet) != HCI_EVENT_AVRCP_META) return;
    switch (packet[2]) {
        case AVRCP_SUBEVENT_PLAY_STATUS_QUERY:
            avrcp_target_play_status(avrcp_cid, 0xFFFFFFFF, 0xFFFFFFFF, play_status);
            break;
        case AVRCP_SUBEVENT_OPERATION: {
            if (avrcp_subevent_operation_get_button_pressed(packet) == 0) break;   // act on press only
            avrcp_operation_id_t op = (avrcp_operation_id_t)avrcp_subevent_operation_get_operation_id(packet);
            switch (op) {
                case AVRCP_OPERATION_ID_PLAY:
                    printf("Buds: play\n");
                    if (send_playback_command(APPCOMMAND_MEDIA_PLAY))
                        set_play_status(AVRCP_PLAYBACK_STATUS_PLAYING);
                    break;
                case AVRCP_OPERATION_ID_PAUSE:
                    printf("Buds: pause\n");
                    if (send_playback_command(APPCOMMAND_MEDIA_PAUSE))
                        set_play_status(AVRCP_PLAYBACK_STATUS_PAUSED);
                    break;
                case AVRCP_OPERATION_ID_STOP:
                    printf("Buds: stop\n");
                    press_media_key(VK_MEDIA_STOP);
                    set_play_status(AVRCP_PLAYBACK_STATUS_STOPPED);
                    break;
                case AVRCP_OPERATION_ID_FORWARD:
                    printf("Buds: next track\n");
                    press_media_key(VK_MEDIA_NEXT_TRACK);
                    break;
                case AVRCP_OPERATION_ID_BACKWARD:
                    printf("Buds: previous track\n");
                    press_media_key(VK_MEDIA_PREV_TRACK);
                    break;
                case AVRCP_OPERATION_ID_VOLUME_UP:
                    volume_step(+1);
                    break;
                case AVRCP_OPERATION_ID_VOLUME_DOWN:
                    volume_step(-1);
                    break;
                default:
                    printf("Buds: button %s (ignored)\n", avrcp_operation2str(op));
                    break;
            }
            break;
        }
        default:
            break;
    }
}

static void avrcp_controller_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel; (void)size;
    if (packet_type != HCI_EVENT_PACKET || hci_event_packet_get_type(packet) != HCI_EVENT_AVRCP_META) return;
    if (packet[2] == AVRCP_SUBEVENT_NOTIFICATION_VOLUME_CHANGED) {
        uint8_t a = avrcp_subevent_notification_volume_changed_get_absolute_volume(packet) & 0x7f;
        buds_abs_volume = true;
        if (!buds_abs_announced) {
            // first report: the buds support it. Windows' slider wins; the poll sends it.
            buds_abs_announced = true;
            buds_volume = a;
            printf("Volume: the buds' amplifier follows the \"LHDC buds\" slider in the Volume Mixer.\n");
            return;
        }
        if ((int)a != buds_volume) {
            buds_volume = a;
            ignore_windows_until = btstack_run_loop_get_time_ms() + VOLUME_ECHO_MS;
            wasapi_request_volume(a / 127.0f);
            printf("Buds: volume %d%%\n", (int)(a * 100 / 127));
        }
        return;
    }
    if (packet[2] == AVRCP_SUBEVENT_NOTIFICATION_EVENT_BATT_STATUS_CHANGED) {
        static const char *names[] = {"normal", "warning", "critical", "external power", "full"};
        uint8_t b = avrcp_subevent_notification_event_batt_status_changed_get_battery_status(packet);
        printf("Buds battery: %s\n", b < 5 ? names[b] : "unknown");
    }
}

static void incoming_setup_handler(btstack_timer_source_t *ts) {
    (void)ts;
    if (state != APP_CONNECTED || params_valid) return;
    uint16_t cid;
    if (a2dp_source_establish_stream(target_addr, &cid) == ERROR_CODE_SUCCESS) {
        a2dp_cid = cid;
        printf("Opening the audio stream...\n");
    }
}

static void append_codec(const char *name) {
    if (strstr(remote_codecs, name)) return;
    if (remote_codecs[0]) strncat(remote_codecs, ", ", sizeof(remote_codecs) - strlen(remote_codecs) - 1);
    strncat(remote_codecs, name, sizeof(remote_codecs) - strlen(remote_codecs) - 1);
}

static void a2dp_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel; (void)size;
    if (shutting_down || packet_type != HCI_EVENT_PACKET || hci_event_packet_get_type(packet) != HCI_EVENT_A2DP_META) return;

    uint8_t status;
    char desc[200];
    const char *why;

    switch (hci_event_a2dp_meta_get_subevent_code(packet)) {
        case A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED:
            status = a2dp_subevent_signaling_connection_established_get_status(packet);
            if (status != ERROR_CODE_SUCCESS) {
                if (failed_reconnects == 0)
                    printf("Connection failed (status 0x%02x). Are the buds out of the case and in range?\n", status);
                if (failed_reconnects == 1)
                    printf("Waiting for the buds; take them out of the case and they will connect.\n");
                failed_reconnects++;
                schedule_reconnect();
                break;
            }
            a2dp_cid = a2dp_subevent_signaling_connection_established_get_a2dp_cid(packet);
            {
                bd_addr_t a;
                a2dp_subevent_signaling_connection_established_get_bd_addr(packet, a);
                bool other = have_target && bd_addr_cmp(a, target_addr);
                if (other && (state == APP_CONNECTING || !known_find(a))) {
                    // An old attempt that landed after a switch in the menu, or unknown headphones
                    // connecting to us while others are chosen: drop it.
                    printf("%s connected, but %s is chosen; disconnecting it.\n", bd_addr_to_str(a), bd_addr_to_str(target_addr));
                    a2dp_source_disconnect(a2dp_cid);
                    break;
                }
                if (other || !have_target) {    // known headphones (or any, if none are chosen) connected to us
                    if (other) printf("%s connected to us; switching to them.\n", bd_addr_to_str(a));
                    bd_addr_copy(target_addr, a);
                    have_target = true;
                    select_peer_name(a);
                }
            }
            printf("Connected, reading the headphones' codec list...\n");
            bool incoming = state != APP_CONNECTING;
            state = APP_CONNECTED;
            target_from_windows = false;
            failed_reconnects = 0;
            btstack_run_loop_remove_timer(&reconnect_timer);
            gap_connectable_control(1);
            if (!target_name[0]) gap_remote_name_request(target_addr, 1, 0);   // for the menu
            oppo_connect(target_addr);
            if (!avrcp_cid) avrcp_connect(target_addr, &avrcp_cid);
            if (incoming) {
                printf("The buds connected to us.\n");
                btstack_run_loop_remove_timer(&incoming_timer);
                btstack_run_loop_set_timer_handler(&incoming_timer, incoming_setup_handler);
                btstack_run_loop_set_timer(&incoming_timer, INCOMING_SETUP_MS);
                btstack_run_loop_add_timer(&incoming_timer);
            }
            break;

        case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CAPABILITY:
            append_codec("SBC");
            break;
        case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_MPEG_AAC_CAPABILITY:
            append_codec("AAC");
            break;

        case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_OTHER_CAPABILITY: {
            const uint8_t *info = a2dp_subevent_signaling_media_codec_other_capability_get_media_codec_information(packet);
            uint16_t len = a2dp_subevent_signaling_media_codec_other_capability_get_media_codec_information_len(packet);
            uint32_t vendor; uint16_t codec;
            if (!lhdc_parse_vendor(info, len, &vendor, &codec)) break;
            const char *name = lhdc_vendor_codec_name(vendor, codec);
            char unknown[48];
            if (!name) {
                snprintf(unknown, sizeof(unknown), "vendor 0x%04x/0x%04x", (unsigned)vendor, codec);
                name = unknown;
            }
            append_codec(name);
            if (vendor != LHDC_VENDOR_ID || codec != LHDC_V5_CODEC_ID) break;

            lhdc_v5_describe(info, len, desc, sizeof(desc));
            printf("Headphones offer LHDC v5: %s\n", desc);
            if (lhdc_v5_select_config(info, len, capture_rate, chosen_config, &why) < 0) {
                printf("  cannot use it at %u Hz: %s\n", capture_rate, why);
                break;
            }
            uint8_t remote_seid = a2dp_subevent_signaling_media_codec_other_capability_get_remote_seid(packet);
            status = a2dp_source_set_config_other(a2dp_subevent_signaling_media_codec_other_capability_get_a2dp_cid(packet),
                                                  local_seid, remote_seid, chosen_config, LHDC_V5_INFO_LEN);
            if (status == ERROR_CODE_SUCCESS) {
                remote_has_lhdc_v5 = true;
                lhdc_v5_describe(chosen_config, LHDC_V5_INFO_LEN, desc, sizeof(desc));
                printf("  requesting: %s\n", desc);
            } else {
                printf("  set configuration failed (0x%02x)\n", status);
            }
            break;
        }

        case A2DP_SUBEVENT_SIGNALING_CAPABILITIES_COMPLETE:
            printf("Headphones support: %s\n", remote_codecs[0] ? remote_codecs : "(nothing reported)");
            if (!remote_has_lhdc_v5) {
                printf("\nNo compatible LHDC v5 configuration for %u Hz.\n"
                       "Check the rate in lhdc_prefs.ini and enable LHDC on the headphones.\n", capture_rate);
            }
            break;

        case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_OTHER_CONFIGURATION: {
            const uint8_t *cfg = a2dp_subevent_signaling_media_codec_other_configuration_get_media_codec_information(packet);
            uint16_t len = a2dp_subevent_signaling_media_codec_other_configuration_get_media_codec_information_len(packet);
            stop_streaming();
            params_valid = false;
            if (lhdc_v5_parse_config(cfg, len, &params, &why) < 0) {
                printf("Unusable codec configuration: %s\n", why);
                break;
            }
            if (params.sample_rate != capture_rate) {
                printf("Headphones requested %u Hz, but capture runs at %u Hz. "
                       "Set a matching rate in lhdc_prefs.ini and restart.\n",
                       params.sample_rate, capture_rate);
                break;
            }
            params_valid = true;
            lhdc_v5_describe(cfg, len, desc, sizeof(desc));
            printf("Configured: %s\n", desc);
            break;
        }

        case A2DP_SUBEVENT_STREAM_ESTABLISHED:
            status = a2dp_subevent_stream_established_get_status(packet);
            if (status != ERROR_CODE_SUCCESS) {
                printf("Audio stream could not be opened (status 0x%02x)\n", status);
                if (!remote_has_lhdc_v5) printf("(no compatible LHDC v5 endpoint was found on the headphones)\n");
                break;
            }
            a2dp_cid = a2dp_subevent_stream_established_get_a2dp_cid(packet);
            stop_streaming();
            if (!setup_encoder()) {
                a2dp_source_disconnect(a2dp_cid);
                break;
            }
            printf("Stream open, starting playback.\n");
            a2dp_source_start_stream(a2dp_cid, local_seid);
            break;

        case A2DP_SUBEVENT_STREAM_STARTED:
            if (!enc && !setup_encoder()) {
                a2dp_source_disconnect(a2dp_cid);
                break;
            }
            state = APP_STREAMING;
            save_device(target_addr);
            printf("Streaming LHDC v5. Play something on \"%s\". Ctrl-C to quit.\n", capture_name);
            start_streaming_clock();
            break;

        case A2DP_SUBEVENT_STREAMING_CAN_SEND_MEDIA_PACKET_NOW:
            send_one_packet();
            break;

        case A2DP_SUBEVENT_STREAM_SUSPENDED:
            printf("Headphones paused the stream (e.g. taken out of the ear).\n");
            btstack_run_loop_remove_timer(&tick_timer);
            queue_reset();
            state = APP_CONNECTED;
            break;

        case A2DP_SUBEVENT_STREAM_RELEASED:
            printf("Stream closed.\n");
            stop_streaming();
            state = APP_CONNECTED;
            break;

        case A2DP_SUBEVENT_SIGNALING_CONNECTION_RELEASED:
            printf("Disconnected. Will try to reconnect.\n");
            oppo_disconnected();
            stop_streaming();
            schedule_reconnect();
            break;

        default:
            break;
    }
}

// ------------------------------------------------------------------ HCI / GAP events
static void hci_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel; (void)size;
    if (packet_type != HCI_EVENT_PACKET) return;

    switch (hci_event_packet_get_type(packet)) {
        case BTSTACK_EVENT_STATE:
            if (btstack_event_state_get_state(packet) != HCI_STATE_WORKING) break;
            InterlockedExchange(&hci_ready, 1);
            printf("Controller ready in %lu ms after preparation.\n", GetTickCount() - hci_started_at);
            if (opt_addr[0]) {
                if (!sscanf_bd_addr(opt_addr, target_addr)) {
                    printf("Invalid address \"%s\"\n", opt_addr);
                    break;
                }
                have_target = true;
            } else if (!opt_pair_new && load_device(target_addr)) {
                have_target = true;
                printf("Using %s%s%s (%d known; switch in the tray's Headphones menu or run with --pair).\n",
                       target_name[0] ? target_name : "", target_name[0] ? " " : "", bd_addr_to_str(target_addr), known_count());
            }
            if (!have_target && opt_name[0]) {
                char wname[256];
                if (find_in_windows_paired(opt_name, target_addr, wname, sizeof(wname))) {
                    printf("Found \"%s\" (%s) in Windows' paired Bluetooth devices; connecting to it directly.\n",
                           wname, bd_addr_to_str(target_addr));
                    snprintf(target_name, sizeof(target_name), "%s", wname);
                    printf("Keep the buds in pairing mode (case open, case button held until the light blinks).\n");
                    have_target = true;
                    target_from_windows = true;
                    windows_attempts = 0;
                }
            }
            // Clone CSR chips may default to a very low search transmit power; ask for the maximum.
            if (hci_can_send_command_packet_now()) hci_send_cmd(&hci_write_inquiry_transmit_power_level, 20);
            if (opt_visible) {
                printf("Radio test: the dongle is now visible as \"LHDC Streamer 00:1A:7D:...\".\n");
                printf("On your phone, open Bluetooth settings and scan for new devices.\n");
                printf("If the phone lists it, the dongle's radio works. Tapping it should print RADIO OK here.\n");
                break;          // stay idle so the radio is free to answer the phone
            }
            if (have_target) start_connect();
            else if (opt_name[0]) start_scan();          // --name: pick the first match automatically
            else if (prefs()->auto_search || opt_pair_new) {
                char r[200];
                menu_scan_start(r, sizeof(r));
                printf("Choose a device in the LHDC Streamer window. You can also press its number\n"
                       "(1-9) after the search, or --send \"connect AA:BB:CC:DD:EE:FF\".\n");
            } else {
                printf("No headphones known yet. Click the tray icon and choose Search.\n");
                tray_notify("No headphones yet", "Put your headphones in pairing mode, then click the tray icon and choose Search.");
            }
            break;

        case HCI_EVENT_CONNECTION_REQUEST: {
            bd_addr_t a;
            hci_event_connection_request_get_bd_addr(packet, a);
            printf("RADIO OK: incoming Bluetooth connection from %s\n", bd_addr_to_str(a));
            if (hci_event_connection_request_get_link_type(packet) == HCI_LINK_TYPE_ACL &&
                remember_incoming_peer(a)) {
                status_handler(NULL);
                if (state < APP_CONNECTED && (!have_target || bd_addr_cmp(a, target_addr)))
                    tray_show_headphones();
            }
            break;
        }

        case HCI_EVENT_COMMAND_COMPLETE:
            if (!InterlockedCompareExchange(&hci_ready, 0, 0))
                InterlockedExchange(&last_hci_progress, (LONG)GetTickCount());
            if (inquiry_mode_pending && hci_event_command_complete_get_command_opcode(packet) == 0x0c45) {
                inquiry_mode_pending = false;
                if ((state == APP_SCANNING || menu_scan) &&
                    gap_inquiry_start(10) != ERROR_CODE_SUCCESS && menu_scan)
                    menu_scan_finish();
            }
            break;

        case GAP_EVENT_INQUIRY_RESULT: {
            if (state != APP_SCANNING && !menu_scan) break;
            bd_addr_t addr;
            char name[249] = "";
            gap_event_inquiry_result_get_bd_addr(packet, addr);
            if (gap_event_inquiry_result_get_name_available(packet)) {
                int len = gap_event_inquiry_result_get_name_len(packet);
                if (len > (int)sizeof(name) - 1) len = sizeof(name) - 1;
                memcpy(name, gap_event_inquiry_result_get_name(packet), len);
                name[len] = 0;
            }
            incoming_peer_t *peer = incoming_peer(addr);
            if (peer && name[0]) snprintf(peer->name, sizeof(peer->name), "%s", name);
            if (menu_scan) {              // pairing menu: collect, the user picks
                found_dev_t *d = found_add(addr);
                if (d) {
                    if (name[0]) snprintf(d->name, sizeof(d->name), "%s", name);
                    d->cod = gap_event_inquiry_result_get_class_of_device(packet);
                    d->psrm = gap_event_inquiry_result_get_page_scan_repetition_mode(packet);
                    d->clock_offset = gap_event_inquiry_result_get_clock_offset(packet);
                }
                break;
            }
            printf("  found %s  %s\n", bd_addr_to_str(addr), name[0] ? name : "(no name)");
            bool match = false;
            if (name[0]) {
                size_t hn = strlen(name), nn = strlen(opt_name);
                for (size_t i = 0; i + nn <= hn && !match; i++) match = _strnicmp(name + i, opt_name, nn) == 0;
            }
            if (match) {
                printf("Selected \"%s\".\n", name);
                snprintf(target_name, sizeof(target_name), "%s", name);
                bd_addr_copy(target_addr, addr);
                have_target = true;
                state = APP_CONNECTING;
                gap_inquiry_stop();
            }
            break;
        }

        case GAP_EVENT_INQUIRY_COMPLETE:
            if (menu_scan) { menu_inquiry_complete(); break; }
            if (state == APP_CONNECTING && have_target) start_connect();
            else if (state == APP_SCANNING) {
                next_scan_round();
            }
            break;

        case HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE: {
            bd_addr_t addr;
            hci_event_remote_name_request_complete_get_bd_addr(packet, addr);
            if (hci_event_remote_name_request_complete_get_status(packet) == 0) {
                const char *name = (const char *)hci_event_remote_name_request_complete_get_remote_name(packet);
                incoming_peer_t *peer = incoming_peer(addr);
                if (peer && name[0]) snprintf(peer->name, sizeof(peer->name), "%s", name);
                if (have_target && !target_name[0] && !bd_addr_cmp(addr, target_addr) && name[0]) {
                    snprintf(target_name, sizeof(target_name), "%s", name);
                    printf("Headphones' name: %s\n", target_name);
                    known_set_name(target_addr, target_name);
                }
                if (name_pending) {
                    for (int i = 0; i < nfound; i++)
                        if (!bd_addr_cmp(found[i].addr, addr))
                            snprintf(found[i].name, sizeof(found[i].name), "%s", name);
                }
            }
            if (!name_pending) break;
            name_pending = false;
            if (menu_scan) menu_scan_next_name();
            break;
        }

        case HCI_EVENT_PIN_CODE_REQUEST: {
            bd_addr_t addr;
            hci_event_pin_code_request_get_bd_addr(packet, addr);
            gap_pin_code_response(addr, "0000");
            break;
        }

        case HCI_EVENT_USER_CONFIRMATION_REQUEST:
            printf("Pairing...\n");
            break;

        case GAP_EVENT_PAIRING_COMPLETE:
            if (gap_event_pairing_complete_get_status(packet) == ERROR_CODE_SUCCESS) printf("Paired.\n");
            else printf("Pairing failed (0x%02x). Put the buds in pairing mode and try again.\n",
                        gap_event_pairing_complete_get_status(packet));
            break;

        default:
            break;
    }
}

// ------------------------------------------------------------------ setup
static void usage(void) {
    printf("lhdc_streamer %s - stream Windows audio to LHDC v5 headphones\n\n"
           "Options:\n"
           "  --name TEXT     part of the headphones' Bluetooth name (default \"Buds\")\n"
           "  --addr ADDR     headphones' Bluetooth address, skips searching\n"
           "  --pair          forget the remembered headphones and search again\n"
           "  --visible       radio test: make the dongle visible as \"LHDC Streamer\" to phones\n"
           "  --device TEXT   part of the Windows playback device to capture (default: default device)\n"
           "  --list-devices  show playback devices and exit\n"
           "  --bitrate KBPS  fixed bitrate: 400, 500, 900 or 1000 (default: adaptive, starts at max)\n"
           "  --volume MODE   auto (default): the buds follow the \"LHDC buds\" Volume Mixer slider\n"
           "                  (or software volume if the buds can't); software: always scale the\n"
           "                  audio here; off: no volume control\n"
           "  --max-bitrate KBPS  EXPERIMENTAL: ask for up to 500/900/1000 kbps even though the buds\n"
           "                  advertise less. The buds may refuse the connection or play garbage.\n"
           "  --meter         no Bluetooth: show the captured level and the device volume, to check setup\n"
           "  --send \"CMD\"    send a command to the running streamer and print the answer:\n"
           "                  status | battery | anc off|transparency|on|low|medium|smart|0xNN |\n"
           "                  hires on|off | game on|off | bitrate auto|400|500|900|1000 |\n"
           "                  scan | devices | connect ADDR | forget | reconnect | autostart on|off |\n"
           "                  update | quit\n"
           "  --get-firmware [HEX]  download adapter firmware now (Realtek chip, default 8771; MediaTek 7925) and exit\n"
           "  --realtek-pid HEX  Realtek dongle: chip id for the firmware table (default: from USB, 8771)\n"
           "  --list-dongles  show the Bluetooth adapters in this PC and exit\n"
           "  --probe-intel   read Intel firmware state for an adapter on WinUSB and exit\n"
           "  --dongle V:P    use this adapter (USB id, e.g. 0a12:0001) this time\n"
           "  --log           write a Bluetooth packet log to hci_dump.pklg (for debugging)\n", APP_VERSION);
}

static int parse_args(int argc, const char *argv[]) {
    for (int i = 1; i < argc; i++) {
        int first = i;
        restart_arg_t kind = RESTART_KEEP;
        const char *a = argv[i];
        const char *v = (i + 1 < argc) ? argv[i + 1] : NULL;
        if (!strcmp(a, "--name") && v) { snprintf(opt_name, sizeof(opt_name), "%s", v); i++; }
        else if (!strcmp(a, "--addr") && v) { snprintf(opt_addr, sizeof(opt_addr), "%s", v); i++; }
        else if (!strcmp(a, "--device") && v) { snprintf(opt_device, sizeof(opt_device), "%s", v); i++; }
        else if (!strcmp(a, "--pair")) opt_pair_new = true;
        else if (!strcmp(a, "--visible")) opt_visible = true;
        else if (!strcmp(a, "--list-devices")) { wasapi_list_devices(); return 1; }
        else if (!strcmp(a, "--list-dongles")) opt_list_dongles = true;
        else if (!strcmp(a, "--probe-intel")) opt_probe_intel = true;
        else if (!strcmp(a, "--dongle") && v) {
            snprintf(opt_dongle, sizeof(opt_dongle), "%s", v);
            kind = RESTART_DONGLE;
            i++;
        }
        else if (!strcmp(a, "--restore-panel") && i + 2 < argc) {
            panel_position.x = strtol(argv[++i], NULL, 10);
            panel_position.y = strtol(argv[++i], NULL, 10);
            opt_restore_panel = true;
            kind = RESTART_SKIP;
        }
        else if (!strcmp(a, "--startup-retry")) {
            opt_startup_retry = true;
            kind = RESTART_SKIP;
        }
        else if (!strcmp(a, "--wait-pid") && v) {
            opt_wait_pid = (DWORD)strtoul(v, NULL, 10);
            kind = RESTART_SKIP;
            i++;
        }
        else if (!strcmp(a, "--bitrate") && v) {
            int k = atoi(v); i++;
            if (k == 400) opt_quality = LHDC_QUALITY_LOW;
            else if (k == 500) opt_quality = LHDC_QUALITY_MID;
            else if (k == 900) opt_quality = LHDC_QUALITY_HIGH;
            else if (k == 1000) opt_quality = LHDC_QUALITY_HIGH1;
            else { printf("--bitrate must be 400, 500, 900 or 1000\n"); return -1; }
            cli_bitrate = true;
            kind = RESTART_BITRATE;
        }
        else if (!strcmp(a, "--log")) { /* handled in main.c */ }
        else if (!strcmp(a, "--realtek-pid") && v) { i++; /* handled in main.c */ }
        else if (!strcmp(a, "--meter")) opt_meter = true;
        else if (!strcmp(a, "--tray")) opt_tray = true;
        else if (!strcmp(a, "--no-splash")) opt_no_splash = true;
        else if (!strcmp(a, "--send") && v) { snprintf(opt_send, sizeof(opt_send), "%s", v); i++; }
        else if (!strcmp(a, "--volume") && v) {
            i++;
            if (!strcmp(v, "auto")) opt_volume_mode = 0;
            else if (!strcmp(v, "software")) opt_volume_mode = 1;
            else if (!strcmp(v, "off")) opt_volume_mode = 2;
            else { printf("--volume must be auto, software or off\n"); return -1; }
            cli_volume = true;
            kind = RESTART_VOLUME;
        }
        else if (!strcmp(a, "--max-bitrate") && v) {
            opt_max_kbps = (uint32_t)atoi(v); i++;
            if (opt_max_kbps != 400 && opt_max_kbps != 500 && opt_max_kbps != 900 && opt_max_kbps != 1000) {
                printf("--max-bitrate must be 400, 500, 900 or 1000\n");
                return -1;
            }
            lhdc_v5_set_max_bitrate_override(opt_max_kbps);
        }
        else if (!strcmp(a, "--help") || !strcmp(a, "-h")) { usage(); return 1; }
        else { printf("Unknown option %s\n\n", a); usage(); return -1; }
        for (int j = first; j <= i; j++) restart_args[j] = kind;
    }
    return 0;
}

// ------------------------------------------------------------------ app commands
#define AUTOSTART_KEY      "Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define AUTOSTART_NAME     "LHDC Streamer"
#define AUTOSTART_OLD_NAME "LHDC buds"

static bool autostart_enabled(void) {
    HKEY k;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, AUTOSTART_KEY, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    bool on = RegQueryValueExA(k, AUTOSTART_NAME, NULL, NULL, NULL, NULL) == ERROR_SUCCESS ||
              RegQueryValueExA(k, AUTOSTART_OLD_NAME, NULL, NULL, NULL, NULL) == ERROR_SUCCESS;
    RegCloseKey(k);
    return on;
}

static void autostart_set(bool on) {
    HKEY k;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, AUTOSTART_KEY, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    RegDeleteValueA(k, AUTOSTART_OLD_NAME); // clean up legacy entry name
    if (on) {
        char exe[MAX_PATH], val[MAX_PATH + 16];
        GetModuleFileNameA(NULL, exe, sizeof(exe));
        snprintf(val, sizeof(val), "\"%s\" --tray", exe);
        RegSetValueExA(k, AUTOSTART_NAME, 0, REG_SZ, (const BYTE *)val, (DWORD)strlen(val) + 1);
    } else {
        RegDeleteValueA(k, AUTOSTART_NAME);
    }
    RegCloseKey(k);
}

static int fixed_kbps(void) {
    switch (opt_quality) {
        case LHDC_QUALITY_LOW:   return 400;
        case LHDC_QUALITY_MID:   return 500;
        case LHDC_QUALITY_HIGH:  return 900;
        case LHDC_QUALITY_HIGH1: return 1000;
        default:                 return 0;
    }
}

void lhdc_quit(void) {
    if (shutting_down) return;
    InterlockedExchange(&exit_requested, 1);
    shutting_down = true;
    stop_streaming();
    btstack_run_loop_remove_timer(&status_timer);
    btstack_run_loop_remove_timer(&volume_timer);
    btstack_run_loop_remove_timer(&reconnect_timer);
    btstack_run_loop_remove_timer(&incoming_timer);
    tray_stop();
    lhdc_request_shutdown();
}

// Update check result (worker thread): log, notify, and open the release page if there is one.
static void update_result(const char *title, const char *text, const char *url) {
    printf("%s: %s\n", title, text);
    tray_notify(title, text);
    if (url) ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL);
}

// Commands from the tray menu, `--send`, and the console keys. Bluetooth thread only.
static void app_command(const char *cmd, char *reply, int reply_len) {
    char dummy[8];
    if (!reply) { reply = dummy; reply_len = sizeof(dummy); }
    reply[0] = 0;
    if (shutting_down) {
        snprintf(reply, reply_len, "Shutting down.");
        return;
    }
    if (!strncmp(cmd, "bitrate ", 8)) {
        const char *v = cmd + 8;
        int k = atoi(v);
        if (!strcmp(v, "auto")) opt_quality = -1;
        else if (k == 400) opt_quality = LHDC_QUALITY_LOW;
        else if (k == 500) opt_quality = LHDC_QUALITY_MID;
        else if (k == 900) opt_quality = LHDC_QUALITY_HIGH;
        else if (k == 1000) opt_quality = LHDC_QUALITY_HIGH1;
        else { snprintf(reply, reply_len, "Use: bitrate auto | 400 | 500 | 900 | 1000"); return; }
        if (enc && params_valid && opt_quality >= 0) {
            uint32_t q = (uint32_t)opt_quality;
            if (q < params.min_bitrate_index) q = params.min_bitrate_index;
            if (q > params.max_bitrate_index) q = params.max_bitrate_index;
            set_quality(q, btstack_run_loop_get_time_ms());
        }
        char err[120];
        prefs_set("bitrate", v, err, sizeof(err));
        cli_bitrate = false;
        if (enc && params_valid && opt_quality > (int)params.max_bitrate_index) {
            snprintf(reply, reply_len, "Bitrate: %s kbps requested (saved). Connection maximum: %u kbps.",
                     v, quality_kbps(params.max_bitrate_index));
        } else {
            snprintf(reply, reply_len, "Bitrate: %s (saved)", opt_quality < 0 ? "automatic" : v);
        }
        return;
    }
    if (!strcmp(cmd, "vol up") || !strcmp(cmd, "vol down") || !strcmp(cmd, "vol mute")) {
        volume_key(cmd[4] == 'u' ? 1 : cmd[4] == 'd' ? -1 : 0);
        snprintf(reply, reply_len, "ok");
        return;
    }
    if (!strcmp(cmd, "reconnect")) {
        if (a2dp_cid && state >= APP_CONNECTED) a2dp_source_disconnect(a2dp_cid);   // auto-reconnect follows
        else if (state == APP_IDLE) start_connect();
        snprintf(reply, reply_len, "Reconnecting.");
        return;
    }
    if (!strcmp(cmd, "update")) {
        update_check(APP_VERSION, false, update_result);
        snprintf(reply, reply_len, "Checking for updates (you have %s); the answer comes as a notification.", APP_VERSION);
        return;
    }
    if (!strncmp(cmd, "adapter ", 8)) {
        char err[160];
        if (!prefs_set("dongle", cmd + 8, err, sizeof(err))) { snprintf(reply, reply_len, "%s", err); return; }
        if (!opt_tray) { snprintf(reply, reply_len, "Saved; restart the streamer to use it."); return; }
        printf("Switching the Bluetooth adapter to %s: restarting.\n", cmd + 8);
        if (!restart_self(true)) { snprintf(reply, reply_len, "Saved; quit and start again to use it."); return; }
        lhdc_quit();
        return;
    }
    if (!strcmp(cmd, "prefs"))             { prefs_describe(reply, reply_len); return; }
    if (!strncmp(cmd, "pref ", 5)) {
        char key[32] = "";
        const char *v = cmd + 5;
        int n = 0;
        while (*v && *v != ' ' && n < 31) key[n++] = *v++;
        key[n] = 0;
        while (*v == ' ') v++;
        char err[160];
        if (!prefs_set(key, v, err, sizeof(err))) { snprintf(reply, reply_len, "%s", err); return; }
        if (!strcmp(key, "bitrate")) cli_bitrate = false;
        if (!strcmp(key, "volume")) cli_volume = false;
        apply_prefs();
        snprintf(reply, reply_len, "Saved %s=%s%s", key, v,
                 !strcmp(key, "capture") ? " (takes effect after a restart)" :
                 !strcmp(key, "codecs") ? " (only LHDC v5 is implemented so far)" : "");
        return;
    }
    if (!strcmp(cmd, "prefer") || !strcmp(cmd, "prefer off")) {
        if (!have_target) { snprintf(reply, reply_len, "No headphones chosen."); return; }
        known_touch(target_addr, target_name);
        known_set_preferred(target_addr, cmd[6] == 0);
        snprintf(reply, reply_len, cmd[6] == 0 ? "These headphones are now preferred: connected first at start."
                                               : "No preferred headphones: the most recently used connect first.");
        return;
    }
    if (!strcmp(cmd, "scan"))              { menu_scan_start(reply, reply_len); return; }
    if (!strcmp(cmd, "devices"))           { menu_devices(reply, reply_len); return; }
    if (!strncmp(cmd, "connect ", 8))      { menu_connect(cmd + 8, reply, reply_len); return; }
    if (!strcmp(cmd, "forget"))            { menu_forget(reply, reply_len); return; }
    if (!strcmp(cmd, "autostart on") || !strcmp(cmd, "autostart off")) {
        autostart_set(cmd[10] == 'o' && cmd[11] == 'n');
        snprintf(reply, reply_len, "Start with Windows: %s", autostart_enabled() ? "on" : "off");
        return;
    }
    if (!strcmp(cmd, "quit")) {
        snprintf(reply, reply_len, "Shutting down.");
        lhdc_quit();
        return;
    }
    oppo_command(cmd, reply, reply_len);
}

// tray thread -> Bluetooth thread
typedef struct { btstack_context_callback_registration_t reg; char cmd[64]; } tray_cmd_t;

static void tray_cmd_on_main(void *ctx) {
    tray_cmd_t *t = (tray_cmd_t *)ctx;
    char reply[300];
    app_command(t->cmd, reply, sizeof(reply));
    if (reply[0]) printf("%s\n", reply);
    if (!strcmp(t->cmd, "scan") && !menu_scan && reply[0])
        tray_notify("Bluetooth search", reply);
    free(t);
}

static bool fast_startup_check_enabled(void) {
    return opt_tray && !opt_startup_retry && radio_used >= 0 && radios[radio_used].mtk_chip == 0x7925;
}

static void tray_command(const char *cmd) {
    if (!strcmp(cmd, "startup-check")) {
        // Leave the normal 15-second deadline intact if initialization is progressing.
        DWORD last = (DWORD)InterlockedCompareExchange(&last_hci_progress, 0, 0);
        if (!fast_startup_check_enabled() || GetTickCount() - last < MT7925_IDLE_MS) return;
        cmd = "startup-timeout";
    }
    if (!strcmp(cmd, "startup-timeout")) {
        if (InterlockedCompareExchange(&hci_ready, 0, 0) ||
            InterlockedCompareExchange(&exit_requested, 0, 0) ||
            InterlockedExchange(&startup_timed_out, 1)) return;
        DWORD now = GetTickCount();
        printf("No HCI ready event after %lu ms (idle %lu ms, retry=%d).\n",
               now - hci_started_at, now - (DWORD)InterlockedCompareExchange(&last_hci_progress, 0, 0),
               opt_startup_retry);
        // A fresh process releases the old WinUSB handle even if HCI is stuck.
        // Never loop or interrupt a console debugging session.
        if (!opt_tray || opt_startup_retry || radio_used < 0 || !request_restart(false, true)) return;
        cmd = "quit";
    }
    if (!InterlockedCompareExchange(&hci_ready, 0, 0)) {
        // Adapter preparation can block the main thread. Start the replacement
        // before asking the current process to shut down.
        if (!strncmp(cmd, "adapter ", 8)) {
            char err[160];
            if (!prefs_set("dongle", cmd + 8, err, sizeof(err))) return;
            if (!restart_self(true)) {
                tray_notify("LHDC Streamer", "Adapter saved. Quit and start again to use it.");
                return;
            }
            cmd = "quit";
        }
    }
    if (!strcmp(cmd, "quit")) {
        InterlockedExchange(&exit_requested, 1);
        lhdc_arm_shutdown_watchdog();
    }
    tray_cmd_t *t = (tray_cmd_t *)calloc(1, sizeof(*t));
    if (!t) return;
    snprintf(t->cmd, sizeof(t->cmd), "%s", cmd);
    t->reg.callback = tray_cmd_on_main;
    t->reg.context = t;
    btstack_run_loop_execute_on_main_thread(&t->reg);
}

// Publish the state to the tray once a second (it only redraws when something changed).

// One notification per real connection: none on disconnect, none for the short drop
// the buds do after a settings change.
static void connect_notification(const tray_status_t *st) {
    static bool told;
    static uint32_t gone_since, streaming_since;
    uint32_t now = btstack_run_loop_get_time_ms();
    if (!st->connected) {
        if (!gone_since) gone_since = now;
        if (now - gone_since > 60000) told = false;
        streaming_since = 0;
        return;
    }
    gone_since = 0;
    if (!st->streaming || told) return;
    if (!streaming_since) streaming_since = now;
    if (st->batt[0] < 0 && st->batt[1] < 0 && now - streaming_since < 10000) return;   // wait for the battery
    told = true;
    if (!prefs()->notifications) return;
    char title[80], text[200];
    snprintf(title, sizeof(title), "%s connected", target_name[0] ? target_name : "Headphones");
    int n = snprintf(text, sizeof(text), "%s", st->codec);
    if (st->batt[0] >= 0 && st->batt[1] >= 0)
        snprintf(text + n, sizeof(text) - n, "\nBattery: left %d%%, right %d%%", st->batt[0], st->batt[1]);
    tray_notify(title, text);
}

static void status_handler(btstack_timer_source_t *ts) {
    tray_status_t st;
    memset(&st, 0, sizeof(st));
    st.connected = state >= APP_CONNECTED;
    st.streaming = state == APP_STREAMING;
    st.adapter_ready = InterlockedCompareExchange(&hci_ready, 0, 0) != 0;
    const char *dev_label = target_name[0] ? target_name : (have_target ? bd_addr_to_str(target_addr) : "headphones");
    if (!st.adapter_ready) {
        if (adapter_start_failed)
            snprintf(st.status, sizeof(st.status), "Intel firmware unavailable (see log or switch dongle)");
        else if (!awaiting_hci)
            snprintf(st.status, sizeof(st.status), "Preparing Bluetooth adapter and firmware...");
        else if (InterlockedCompareExchange(&startup_timed_out, 0, 0)) {
            st.adapter_timeout = true;
            snprintf(st.status, sizeof(st.status), "Adapter not responding. Select it again to retry.");
        } else {
            st.waiting_for_radio = true;
            snprintf(st.status, sizeof(st.status), "%s Bluetooth adapter...",
                     opt_startup_retry ? "Retrying" : "Starting");
        }
    } else if (state == APP_STREAMING) {
        snprintf(st.status, sizeof(st.status), "Streaming to %s", dev_label);
    } else if (state == APP_CONNECTED) {
        snprintf(st.status, sizeof(st.status), "Connected to %s (opening audio...)", dev_label);
    } else if (state == APP_CONNECTING) {
        snprintf(st.status, sizeof(st.status), "Connecting to %s...", dev_label);
    } else if (state == APP_SCANNING || menu_scan) {
        snprintf(st.status, sizeof(st.status), "Searching for headphones...");
    } else if (have_target) {
        if (failed_reconnects > 0)
            snprintf(st.status, sizeof(st.status), "Waiting for %s (not in range / in case)", dev_label);
        else
            snprintf(st.status, sizeof(st.status), "Reconnecting to %s...", dev_label);
    } else {
        snprintf(st.status, sizeof(st.status), "No headphones connected.");
    }
    if (st.streaming && params_valid)
        snprintf(st.codec, sizeof(st.codec), "LHDC v5  %u kHz  %u-bit  %u kbps",
                 params.sample_rate / 1000, params.bits_per_sample, quality_kbps(current_quality));
    oppo_get_info(st.batt, st.charging, &st.anc, &st.hires, &st.game, &st.control_ok);
    st.fixed_kbps = fixed_kbps();
    if (st.connected && params_valid)
        st.negotiated_max_kbps = quality_kbps(params.max_bitrate_index);
    st.case_old = oppo_case_is_old();
    st.battery_icon = prefs()->battery_icon;
    wasapi_volume_t v;
    wasapi_get_volume(&v);
    st.volume = v.valid ? (int)(v.scalar * 100.0f + 0.5f) : 0;
    st.autostart = autostart_enabled();
    if (prefs_changed_on_disk()) {
        prefs_load();
        apply_prefs();
        if (have_target) name_from_known(target_addr);
        printf("Reloaded %s.\n", PREFS_FILE);
    }
    prefs_codec_text(st.codecs, sizeof(st.codecs));
    st.volume_mode = opt_volume_mode;
    st.volume_keys = prefs()->volume_keys;
    st.notifications = prefs()->notifications;
    st.preferred = have_target && known_find(target_addr) && known_find(target_addr)->preferred;
    for (int i = 0; i < known_count() && st.nknown < TRAY_MAX_KNOWN; i++) {
        known_dev_t *k = known_get(i);
        snprintf(st.known[st.nknown].addr, sizeof(st.known[0].addr), "%s", bd_addr_to_str(k->addr));
        snprintf(st.known[st.nknown].name, sizeof(st.known[0].name), "%s", k->name);
        st.known[st.nknown].preferred = k->preferred;
        st.known[st.nknown].current = have_target && !bd_addr_cmp(k->addr, target_addr);
        st.nknown++;
    }
    for (int i = 0; i < nradios && i < TRAY_MAX_RADIOS; i++) {
        snprintf(st.radios[i].id, sizeof(st.radios[i].id), "%04x:%04x", radios[i].vid, radios[i].pid);
        snprintf(st.radios[i].name, sizeof(st.radios[i].name), "%s", radios[i].name);
        st.radios[i].usable = radios[i].winusb;
        st.radios[i].builtin = radios[i].composite;
        st.radios[i].current = i == radio_used;
        st.nradios = i + 1;
    }
    if (have_target) {
        snprintf(st.selected_addr, sizeof(st.selected_addr), "%s", bd_addr_to_str(target_addr));
        snprintf(st.device, sizeof(st.device), "%s%s%s%s", target_name, target_name[0] ? " (" : "",
                 bd_addr_to_str(target_addr), target_name[0] ? ")" : "");
    }
    st.nincoming = nincoming_peers;
    for (int i = 0; i < nincoming_peers; i++) {
        const uint8_t *addr = incoming_peers[i].addr;
        snprintf(st.incoming[i].addr, sizeof(st.incoming[i].addr), "%s", bd_addr_to_str(addr));
        known_dev_t *known_peer = known_find(addr);
        if (known_peer && known_peer->name[0]) {
            snprintf(st.incoming[i].name, sizeof(st.incoming[i].name), "%s", known_peer->name);
        } else if (have_target && target_name[0] && !bd_addr_cmp(target_addr, addr)) {
            snprintf(st.incoming[i].name, sizeof(st.incoming[i].name), "%s", target_name);
        } else {
            snprintf(st.incoming[i].name, sizeof(st.incoming[i].name), "%s", incoming_peers[i].name);
        }
    }
    st.scanning = menu_scan;
    st.scanned = menu_scanned;
    for (int pass = 0; pass < 2; pass++)          // audio devices first
        for (int i = 0; i < nfound && st.nfound < TRAY_MAX_FOUND; i++) {
            bool audio = cod_is_audio(found[i].cod);
            if (audio != (pass == 0) || known_find(found[i].addr)) continue;
            snprintf(st.found[st.nfound].addr, sizeof(st.found[0].addr), "%s", bd_addr_to_str(found[i].addr));
            snprintf(st.found[st.nfound].name, sizeof(st.found[0].name), "%s", found[i].name);
            st.found[st.nfound].audio = audio;
            st.nfound++;
        }
    tray_update(&st);
    connect_notification(&st);
    // A new sample rate in Windows' sound settings ends the capture: start over, which
    // also agrees the matching rate with the headphones.
    static bool restarting;
    if (!restarting && wasapi_capture_lost()) {
        restarting = true;
        printf("The captured device changed (sample rate or device): restarting.\n");
        if (restart_self(false)) { lhdc_quit(); return; }
        printf("Could not restart; quit and start again.\n");
    }
    if (ts) {
        btstack_run_loop_set_timer(ts, 1000);
        btstack_run_loop_add_timer(ts);
    }
}

static btstack_timer_source_t update_timer;

static void update_timer_handler(btstack_timer_source_t *ts) {
    (void)ts;
    update_check(APP_VERSION, true, update_result);   // quiet: only says something if there is a newer one
}

static void start_tray(void) {
    tray_start(tray_command);
    if (opt_restore_panel) tray_restore_panel(panel_position);
    if (!opt_no_splash && !opt_wait_pid) tray_show_splash();
    btstack_run_loop_set_timer_handler(&update_timer, update_timer_handler);
    btstack_run_loop_set_timer(&update_timer, 60000);
    btstack_run_loop_add_timer(&update_timer);
    btstack_run_loop_set_timer_handler(&status_timer, status_handler);
    btstack_run_loop_set_timer(&status_timer, 500);
    btstack_run_loop_add_timer(&status_timer);
}

// ------------------------------------------------------------------ remote commands
// Another window (or a .bat) runs `lhdc_streamer.exe --send "anc on"`; it talks to the
// running streamer over a named pipe. The command runs on the Bluetooth thread.
#define PIPE_NAME "\\\\.\\pipe\\lhdc_streamer"

typedef struct {
    btstack_context_callback_registration_t reg;
    char cmd[128];
    char reply[1500];
    HANDLE done;
    volatile LONG refs;
    volatile LONG cancelled;
} remote_cmd_t;

static void remote_cmd_release(remote_cmd_t *rc) {
    if (InterlockedDecrement(&rc->refs) == 0) {
        CloseHandle(rc->done);
        free(rc);
    }
}

static void remote_cmd_on_main(void *ctx) {
    remote_cmd_t *rc = ctx;
    if (!InterlockedCompareExchange(&rc->cancelled, 0, 0))
        app_command(rc->cmd, rc->reply, sizeof(rc->reply));
    SetEvent(rc->done);
    remote_cmd_release(rc);
}

static void dispatch_remote_command(HANDLE pipe, const char *cmd) {
    bool quitting = !strcmp(cmd, "quit");
    if (quitting) {
        InterlockedExchange(&exit_requested, 1);
        lhdc_arm_shutdown_watchdog();
    }

    const char *reply = "Could not queue the command.";
    remote_cmd_t *rc = NULL;
    if (!quitting && !InterlockedCompareExchange(&hci_ready, 0, 0)) {
        reply = "Bluetooth adapter is not ready.";
    } else {
        rc = calloc(1, sizeof(*rc));
        if (rc) {
            rc->done = CreateEvent(NULL, TRUE, FALSE, NULL);
            if (rc->done) {
                rc->refs = 2;  // pipe server and Bluetooth callback
                snprintf(rc->cmd, sizeof(rc->cmd), "%s", cmd);
                rc->reg.callback = remote_cmd_on_main;
                rc->reg.context = rc;
                btstack_run_loop_execute_on_main_thread(&rc->reg);
                if (WaitForSingleObject(rc->done, 2000) == WAIT_OBJECT_0) {
                    reply = rc->reply;
                } else {
                    if (!quitting) InterlockedExchange(&rc->cancelled, 1);
                    reply = quitting ? "Shutdown requested." : "Bluetooth thread did not respond.";
                }
            } else {
                free(rc);
                rc = NULL;
            }
        }
    }
    DWORD written;
    WriteFile(pipe, reply, (DWORD)strlen(reply), &written, NULL);
    if (rc) remote_cmd_release(rc);
    FlushFileBuffers(pipe);
}

static DWORD WINAPI pipe_server(LPVOID arg) {
    (void)arg;
    for (;;) {
        HANDLE h = CreateNamedPipeA(PIPE_NAME, PIPE_ACCESS_DUPLEX, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
                                    1, 2048, 2048, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) return 0;
        if (ConnectNamedPipe(h, NULL) || GetLastError() == ERROR_PIPE_CONNECTED) {
            char cmd[128];
            DWORD got = 0;
            if (ReadFile(h, cmd, sizeof(cmd) - 1, &got, NULL) && got > 0) {
                cmd[got] = 0;
                dispatch_remote_command(h, cmd);
            }
        }
        DisconnectNamedPipe(h);
        CloseHandle(h);
    }
}

static int send_remote(const char *cmd) {
    HANDLE h = CreateFileA(PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("The streamer is not running.\n");
        return 1;
    }
    DWORD mode = PIPE_READMODE_MESSAGE, wr, got = 0;
    SetNamedPipeHandleState(h, &mode, NULL, NULL);
    WriteFile(h, cmd, (DWORD)strlen(cmd), &wr, NULL);
    char reply[2048];
    if (ReadFile(h, reply, sizeof(reply) - 1, &got, NULL) && got > 0) {
        reply[got] = 0;
        printf("%s\n", reply);
    }
    CloseHandle(h);
    return 0;
}

static void stdin_key(char c) {
    const char *cmd = NULL;
    switch (c) {
        case 'n': cmd = "anc on"; break;
        case 't': cmd = "anc transparency"; break;
        case 'o': cmd = "anc off"; break;
        case 's': cmd = "anc smart"; break;
        case 'b': cmd = "battery"; break;
        case 'h': cmd = "hires on"; break;
        case 'H': cmd = "hires off"; break;
        case 'g': cmd = "game on"; break;
        case 'G': cmd = "game off"; break;
        case '?': cmd = "status"; break;
        case '1': case '2': case '3': case '4': case '5': case '6': case '7': case '8': case '9': {
            if (have_target || state != APP_IDLE || menu_scan) {
                printf("Use the tray Headphones menu to change the selected device.\n");
                return;
            }
            static char pick[40];
            int i = c - '1';
            if (i >= nfound) { printf("No search result %c.\n", c); return; }
            snprintf(pick, sizeof(pick), "connect %s", bd_addr_to_str(found[i].addr));
            cmd = pick;
            break;
        }
        default:
            printf("Keys: n = noise cancelling, s = smart ANC, t = transparency, o = ANC off, b = battery,\n"
                   "      h/H = hi-res on/off, g/G = game mode on/off, ? = status,\n"
                   "      1-9 = pick a search result during initial pairing, Ctrl-C = quit\n");
            return;
    }
    char reply[1500];
    app_command(cmd, reply, sizeof(reply));
    printf("%s\n", reply);
}

int btstack_main(int argc, const char *argv[]) {
    launch_argc = argc;
    launch_argv = argv;
    restart_args = calloc((size_t)argc, sizeof(*restart_args));
    if (!restart_args) exit(1);
    int r = parse_args(argc, argv);
    if (r != 0) exit(r < 0 ? 1 : 0);
    if (opt_send[0]) exit(send_remote(opt_send));

    if (opt_list_dongles || opt_probe_intel) {
        nradios = usb_radio_list(radios, MAX_RADIOS);
        usb_radio_print(radios, nradios, -1);
        if (!opt_probe_intel) exit(0);

        HANDLE probe_lock = CreateMutexA(NULL, FALSE, "lhdc_streamer_running");
        if (!probe_lock || GetLastError() == ERROR_ALREADY_EXISTS) {
            printf("Quit the running streamer before probing the Intel adapter.\n");
            if (probe_lock) CloseHandle(probe_lock);
            exit(1);
        }

        bool found = false;
        bool operational = false;
        for (int i = 0; i < nradios; i++) {
            if (radios[i].vid != 0x8087 || !radios[i].winusb) continue;
            char id[10];
            snprintf(id, sizeof(id), "%04x:%04x", radios[i].vid, radios[i].pid);
            if (opt_dongle[0] && _stricmp(opt_dongle, id)) continue;
            found = true;
            if (usb_radio_probe_intel(&radios[i])) operational = true;
        }
        if (!found) printf("No matching Intel Bluetooth adapter on WinUSB. Use --list-dongles to identify the adapter.\n");
        exit(operational ? 0 : 1);
    }
    if (opt_wait_pid) {
        HANDLE old = OpenProcess(SYNCHRONIZE, FALSE, opt_wait_pid);
        if (old) { WaitForSingleObject(old, 15000); CloseHandle(old); }
    }

    // one streamer at a time (the dongle can only have one owner)
    if (!opt_meter) CreateMutexA(NULL, FALSE, "lhdc_streamer_running");
    if (!opt_meter && GetLastError() == ERROR_ALREADY_EXISTS) {
        printf("The streamer is already running (see the tray icon).\n");
        if (opt_tray) MessageBoxA(NULL, "LHDC Streamer is already running.\nUse its icon in the notification area.",
                                  "LHDC Streamer", MB_OK | MB_ICONINFORMATION);
        exit(0);
    }
    if (opt_tray) {
        // started from autostart or a shortcut: work next to the exe, log to a file, no console
        char dir[MAX_PATH];
        GetModuleFileNameA(NULL, dir, sizeof(dir));
        char *slash = strrchr(dir, '\\');
        if (slash) { *slash = 0; SetCurrentDirectoryA(dir); }
        DWORD pids[4];
        // Our own console window: close it (Windows Terminal ignores a request to hide it).
        // A console shared with a shell stays.
        if (GetConsoleWindow() && GetConsoleProcessList(pids, 4) <= 1) {
            ShowWindow(GetConsoleWindow(), SW_HIDE);
            FreeConsole();
        }
        // Open the log only now: FreeConsole() also closes handles that were opened before it.
        MoveFileExA("run_log.txt", "run_log.previous.txt", MOVEFILE_REPLACE_EXISTING);
        if (freopen("run_log.txt", "w", stdout)) setvbuf(stdout, NULL, _IONBF, 0);
        _dup2(_fileno(stdout), 2);
    }

    prefs_load();
    apply_prefs();
    if (!opt_device[0] && prefs()->capture[0]) snprintf(opt_device, sizeof(opt_device), "%s", prefs()->capture);

    wasapi_set_rate((uint32_t)prefs()->rate);
    if (!wasapi_capture_start(opt_device, &capture_rate, capture_name, sizeof(capture_name))) {
        printf("Could not capture Windows audio. Use --list-devices and --device to pick a playback device.\n");
        exit(1);
    }
    printf("Capturing \"%s\" at %u Hz.\n", capture_name, capture_rate);

    if (opt_meter) {
        printf("Meter: play something. Ctrl-C to quit.\n");
        for (;;) {
            Sleep(500);
            wasapi_volume_t v;
            wasapi_get_volume(&v);
            float pk = wasapi_peak_and_reset();
            printf("peak %6.1f dBFS | \"LHDC buds\" slider %3d%%%s\n",
                   pk > 0 ? 20.0f * log10f(pk) : -120.0f, (int)(v.scalar * 100.0f + 0.5f),
                   v.mute ? " MUTED" : "");
        }
    }
    // First run: Windows starts a new app's slider at 100%; start the buds at 40% instead.
    // After that, Windows remembers wherever the user puts it.
    if (GetFileAttributesA("lhdc_volume_init.flag") == INVALID_FILE_ATTRIBUTES) {
        wasapi_request_volume(0.4f);
        FILE *f = fopen("lhdc_volume_init.flag", "w");
        if (f) { fputs("first-run volume set to 40%\n", f); fclose(f); }
    }
    if (opt_volume_mode == 1) printf("Volume: software, following the \"LHDC buds\" slider in the Volume Mixer.\n");

    queue = (media_packet_t *)calloc(MAX_PACKET_QUEUE, sizeof(media_packet_t));
    if (!queue) exit(1);

    // classic only, headphones become slave
    hci_set_master_slave_policy(0);
    hci_set_inquiry_mode(INQUIRY_MODE_RSSI_AND_EIR);
    gap_ssp_set_io_capability(SSP_IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
    gap_ssp_set_auto_accept(1);

    l2cap_init();
    rfcomm_init();
    oppo_init();
    if (!opt_tray) btstack_stdin_setup(stdin_key);      // no keyboard input in tray mode
    CreateThread(NULL, 0, pipe_server, NULL, 0, NULL);
    a2dp_source_init();
    a2dp_source_register_packet_handler(&a2dp_handler);

    lhdc_v5_fill_caps(local_caps);
    memcpy(local_config, local_caps, sizeof(local_config));
    avdtp_stream_endpoint_t *ep = a2dp_source_create_stream_endpoint(AVDTP_AUDIO, AVDTP_CODEC_NON_A2DP,
                                                                     local_caps, sizeof(local_caps),
                                                                     local_config, sizeof(local_config));
    if (!ep) { printf("Could not create stream endpoint\n"); exit(1); }
    local_seid = avdtp_local_seid(ep);
    avdtp_source_register_delay_reporting_category(local_seid);

    sdp_init();
    memset(sdp_a2dp_source_service_buffer, 0, sizeof(sdp_a2dp_source_service_buffer));
    a2dp_source_create_sdp_record(sdp_a2dp_source_service_buffer, sdp_create_service_record_handle(),
                                  AVDTP_SOURCE_FEATURE_MASK_PLAYER, NULL, NULL);
    sdp_register_service(sdp_a2dp_source_service_buffer);

    // AVRCP: the buds send play/pause/skip to us (we are the target), we listen for battery (controller)
    avrcp_init();
    avrcp_register_packet_handler(&avrcp_handler);
    avrcp_target_init();
    avrcp_target_register_packet_handler(&avrcp_target_handler);
    avrcp_controller_init();
    avrcp_controller_register_packet_handler(&avrcp_controller_handler);
    avrcp_target_create_sdp_record(sdp_avrcp_target_service_buffer, sdp_create_service_record_handle(),
                                   AVRCP_FEATURE_MASK_CATEGORY_PLAYER_OR_RECORDER, NULL, NULL);
    sdp_register_service(sdp_avrcp_target_service_buffer);
    avrcp_controller_create_sdp_record(sdp_avrcp_controller_service_buffer, sdp_create_service_record_handle(),
                                       AVRCP_FEATURE_MASK_CATEGORY_MONITOR_OR_AMPLIFIER, NULL, NULL);
    sdp_register_service(sdp_avrcp_controller_service_buffer);
    gap_set_page_timeout(PAGE_TIMEOUT_SLOTS);

    gap_set_local_name("LHDC Streamer 00:00:00:00:00:00");
    gap_set_class_of_device(0x200408);
    gap_discoverable_control(opt_visible ? 1 : 0);
    gap_connectable_control(1);

    hci_event_cb.callback = &hci_handler;
    hci_add_event_handler(&hci_event_cb);

    start_volume_poll();
    start_tray();
    printf("Starting Bluetooth on the USB dongle%s...\n", opt_startup_retry ? " (one-time retry)" : "");
    DWORD prepare_start = GetTickCount();
    adapter_start_failed = !setup_radio();
    printf("Adapter preparation %s in %lu ms.\n", adapter_start_failed ? "failed" : "finished", GetTickCount() - prepare_start);
    awaiting_hci = !adapter_start_failed;
    status_handler(NULL);   // populate adapters & "Starting..." immediately before HCI_POWER_ON
    if (!adapter_start_failed) {
        hci_started_at = GetTickCount();
        InterlockedExchange(&last_hci_progress, (LONG)hci_started_at);
        if (fast_startup_check_enabled()) tray_check_startup_after(MT7925_CHECK_MS);
        hci_power_control(HCI_POWER_ON);
    }
    return 0;
}

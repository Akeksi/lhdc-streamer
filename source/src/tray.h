// Notification-area (tray) icon: status tooltip and a right-click menu.
// Runs its own thread with a hidden window; menu choices come back as text
// commands (the same ones `--send` accepts), handed to the callback.
#ifndef TRAY_H
#define TRAY_H

#include <stdbool.h>

#define TRAY_MAX_FOUND 10
#define TRAY_MAX_KNOWN 8
#define TRAY_MAX_INCOMING 8
#define TRAY_MAX_RADIOS 8

typedef struct {
    bool connected;          // buds connected (A2DP signalling)
    bool streaming;
    bool adapter_ready;
    bool waiting_for_radio;  // firmware preparation finished, awaiting HCI
    bool adapter_timeout;
    char status[96];         // human-readable live status (e.g. "Connecting...", "Adapter not responding...")
    char codec[96];          // e.g. "LHDC v5 · 48 kHz · 24-bit · 500 kbps"
    int  batt[3];            // left, right, case; -1 unknown
    bool charging[3];
    bool case_old;           // batt[2] is the last seen level, not a current one
    bool battery_icon;       // show the battery as a number in the tray icon
    int  anc;                // noise control code, -1 unknown
    int  hires, game;        // -1 unknown, 0/1
    bool control_ok;         // buds' control channel open
    int  fixed_kbps;         // requested setting, 0 = adaptive
    unsigned negotiated_max_kbps;  // 0 until the current link has a codec configuration
    int  volume;             // LHDC buds slider, percent
    bool autostart;
    char selected_addr[18];  // selected peer, even before the first successful stream
    char device[80];         // remembered headphones: "Name (AA:BB:..)" or "" if none
    bool scanning;           // a search from the menu is running
    bool scanned;            // a search finished (show its results, even if empty)
    int  nfound;
    struct { char addr[18]; char name[48]; bool audio; } found[TRAY_MAX_FOUND];
    int  nincoming;
    struct { char addr[18]; char name[48]; } incoming[TRAY_MAX_INCOMING];
    int  nknown;             // remembered headphones, preferred first, then most recent
    struct { char addr[18]; char name[48]; bool preferred, current; } known[TRAY_MAX_KNOWN];
    bool preferred;          // the current headphones are the preferred ones
    char codecs[64];         // codec preference, e.g. "LHDC > LDAC > AAC > SBC"
    int  volume_mode;        // 0 auto, 1 software, 2 off
    bool volume_keys;        // the keyboard volume keys control the buds while streaming
    bool notifications;      // show a notification when the buds connect
    int  nradios;            // Bluetooth adapters in this PC
    struct { char id[10]; char name[48]; bool usable, current, builtin; } radios[TRAY_MAX_RADIOS];
} tray_status_t;

// Start the tray thread. command() is called on the tray thread; it must hand the
// command over to the Bluetooth thread itself.
void tray_start(void (*command)(const char *cmd));

// Publish new status (any thread). Cheap; the icon updates only when something changed.
void tray_update(const tray_status_t *s);

// Open the modeless headphone picker without taking focus.
void tray_show_headphones(void);

// Schedule a one-shot controller progress check independent of the Bluetooth thread.
void tray_check_startup_after(unsigned milliseconds);
bool tray_panel_position(POINT *position);
void tray_restore_panel(POINT position);

// Show a balloon notification.
void tray_notify(const char *title, const char *text);

// Show the translucent Apple Liquid Glass startup logo briefly (non-blocking).
void tray_show_splash(void);

// Remove the icon (before exiting).
void tray_stop(void);

#endif

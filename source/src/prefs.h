// Saved preferences and the list of known headphones, in lhdc_prefs.ini next to the exe.
// Plain text, one "key=value" per line; safe to edit by hand (the streamer reloads it when
// the file changes).
#ifndef PREFS_H
#define PREFS_H

#include <stdbool.h>
#include <stdint.h>

#include "bluetooth.h"

#define PREFS_FILE  "lhdc_prefs.ini"
#define MAX_KNOWN   16

typedef struct {
    char codecs[64];       // preference order, e.g. "lhdc,ldac,aac,sbc"
    int  bitrate;          // 0 = automatic, else 400/500/900/1000
    int  volume_mode;      // 0 auto, 1 software, 2 off
    char capture[128];     // part of the playback device name to capture; "" = Windows default
    bool auto_search;      // search by itself when no headphones are known
    char dongle[16];       // Bluetooth adapter to use, "vvvv:pppp"; "" = automatic
    bool volume_keys;      // keyboard volume keys control the buds while streaming
    bool notifications;    // notify when the buds connect
    int  rate;             // stream sample rate, 48000 or 96000
    bool battery_icon;     // battery percent as the tray icon
} prefs_t;

typedef struct {
    bd_addr_t addr;
    char      name[48];
    uint32_t  last_used;   // unix time of the last connection
    bool      preferred;   // connect to these first
} known_dev_t;

void         prefs_load(void);          // also migrates the old lhdc_device.txt
void         prefs_save(void);
bool         prefs_changed_on_disk(void);   // true once after the file was edited outside
prefs_t     *prefs(void);

// Set one preference from text ("codecs", "bitrate", "volume", "capture", "auto_search", "dongle",
// "volume_keys", "notifications").
// Returns false with a message in err for an unknown key or bad value. Saves on success.
bool         prefs_set(const char *key, const char *value, char *err, int err_len);
void         prefs_describe(char *out, int len);
void         prefs_codec_text(char *out, int len);   // "LHDC > LDAC > AAC > SBC"

// Known headphones, ordered: preferred first, then most recently used.
int          known_count(void);
known_dev_t *known_get(int i);
known_dev_t *known_find(const bd_addr_t addr);
void         known_touch(const bd_addr_t addr, const char *name);   // add or mark as just used; saves
void         known_set_name(const bd_addr_t addr, const char *name); // saves if it changed
void         known_remove(const bd_addr_t addr);
void         known_set_preferred(const bd_addr_t addr, bool on);   // only one is preferred; saves

#endif

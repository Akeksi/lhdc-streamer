// Preferences and known headphones (see prefs.h).
//
// lhdc_prefs.ini:
//   codecs=lhdc,ldac,aac,sbc
//   bitrate=auto
//   volume=auto
//   capture=CABLE Input
//   auto_search=on
//   device=AA:BB:CC:DD:EE:FF,1765180800,1,OnePlus Buds Pro 2      (addr,last used,preferred,name)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "btstack_util.h"
#include "prefs.h"

#define OLD_DEVICE_FILE "lhdc_device.txt"

static prefs_t     p = { "lhdc,ldac,aac,sbc", 0, 0, "", true, "", true, true, 48000, true };
static known_dev_t known[MAX_KNOWN];
static int         nknown;
static time_t      file_mtime;

prefs_t *prefs(void) { return &p; }

// ---------------------------------------------------------------- known devices
static void sort_known(void) {
    for (int i = 1; i < nknown; i++) {          // insertion sort: preferred first, then newest
        known_dev_t k = known[i];
        int j = i - 1;
        while (j >= 0 && (known[j].preferred < k.preferred ||
                          (known[j].preferred == k.preferred && known[j].last_used < k.last_used))) {
            known[j + 1] = known[j];
            j--;
        }
        known[j + 1] = k;
    }
}

int known_count(void) { return nknown; }
known_dev_t *known_get(int i) { return (i >= 0 && i < nknown) ? &known[i] : NULL; }

known_dev_t *known_find(const bd_addr_t addr) {
    for (int i = 0; i < nknown; i++) if (!bd_addr_cmp(known[i].addr, addr)) return &known[i];
    return NULL;
}

void known_touch(const bd_addr_t addr, const char *name) {
    known_dev_t *k = known_find(addr);
    if (!k) {
        if (nknown == MAX_KNOWN) nknown--;      // drop the oldest (last after sorting)
        k = &known[nknown++];
        memset(k, 0, sizeof(*k));
        bd_addr_copy(k->addr, addr);
    }
    if (name && name[0]) snprintf(k->name, sizeof(k->name), "%s", name);
    k->last_used = (uint32_t)time(NULL);
    sort_known();
    prefs_save();
}

void known_set_name(const bd_addr_t addr, const char *name) {
    known_dev_t *k = known_find(addr);
    if (!k || !name || !name[0] || !strcmp(k->name, name)) return;
    snprintf(k->name, sizeof(k->name), "%s", name);
    prefs_save();
}

void known_remove(const bd_addr_t addr) {
    known_dev_t *k = known_find(addr);
    if (!k) return;
    int i = (int)(k - known);
    memmove(&known[i], &known[i + 1], (size_t)(nknown - i - 1) * sizeof(known[0]));
    nknown--;
    prefs_save();
}

void known_set_preferred(const bd_addr_t addr, bool on) {
    for (int i = 0; i < nknown; i++)
        known[i].preferred = on && !bd_addr_cmp(known[i].addr, addr);
    sort_known();
    prefs_save();
}

// ---------------------------------------------------------------- preferences
static const char *codec_names[] = { "lhdc", "ldac", "aac", "sbc" };

static bool parse_codecs(const char *v, char *out, int out_len, char *err, int err_len) {
    char buf[64], res[64] = "";
    snprintf(buf, sizeof(buf), "%s", v);
    for (char *t = strtok(buf, ", >"); t; t = strtok(NULL, ", >")) {
        for (char *c = t; *c; c++) if (*c >= 'A' && *c <= 'Z') *c = (char)(*c - 'A' + 'a');
        if (!strncmp(t, "aptx", 4)) { snprintf(err, err_len, "aptX is left out on purpose; use lhdc, ldac, aac, sbc."); return false; }
        bool ok = false;
        for (int i = 0; i < 4; i++) if (!strcmp(t, codec_names[i])) ok = true;
        if (!ok) { snprintf(err, err_len, "Unknown codec \"%s\"; use lhdc, ldac, aac, sbc.", t); return false; }
        if (strstr(res, t)) continue;
        if (res[0]) strncat(res, ",", sizeof(res) - strlen(res) - 1);
        strncat(res, t, sizeof(res) - strlen(res) - 1);
    }
    if (!res[0]) { snprintf(err, err_len, "Give at least one codec, e.g. lhdc,ldac,aac,sbc."); return false; }
    snprintf(out, out_len, "%s", res);
    return true;
}

static bool set_one(const char *key, const char *v, char *err, int err_len) {
    if (!strcmp(key, "codecs")) return parse_codecs(v, p.codecs, sizeof(p.codecs), err, err_len);
    if (!strcmp(key, "bitrate")) {
        int k = atoi(v);
        if (!strcmp(v, "auto")) p.bitrate = 0;
        else if (k == 400 || k == 500 || k == 900 || k == 1000) p.bitrate = k;
        else { snprintf(err, err_len, "bitrate: auto, 400, 500, 900 or 1000"); return false; }
        return true;
    }
    if (!strcmp(key, "volume")) {
        if (!strcmp(v, "auto")) p.volume_mode = 0;
        else if (!strcmp(v, "software")) p.volume_mode = 1;
        else if (!strcmp(v, "off")) p.volume_mode = 2;
        else { snprintf(err, err_len, "volume: auto, software or off"); return false; }
        return true;
    }
    if (!strcmp(key, "capture")) { snprintf(p.capture, sizeof(p.capture), "%s", v); return true; }
    if (!strcmp(key, "auto_search")) {
        if (!strcmp(v, "on")) p.auto_search = true;
        else if (!strcmp(v, "off")) p.auto_search = false;
        else { snprintf(err, err_len, "auto_search: on or off"); return false; }
        return true;
    }
    if (!strcmp(key, "volume_keys") || !strcmp(key, "notifications")) {
        bool *b = key[0] == 'v' ? &p.volume_keys : &p.notifications;
        if (!strcmp(v, "on")) *b = true;
        else if (!strcmp(v, "off")) *b = false;
        else { snprintf(err, err_len, "%s: on or off", key); return false; }
        return true;
    }
    if (!strcmp(key, "battery_icon")) {
        if (!strcmp(v, "on")) p.battery_icon = true;
        else if (!strcmp(v, "off")) p.battery_icon = false;
        else { snprintf(err, err_len, "battery_icon: on or off"); return false; }
        return true;
    }
    if (!strcmp(key, "rate")) {
        int k = atoi(v);
        if (k != 48000 && k != 96000) { snprintf(err, err_len, "rate: 48000 or 96000"); return false; }
        p.rate = k;
        return true;
    }
    if (!strcmp(key, "dongle")) {
        unsigned vid, pid;
        if (!strcmp(v, "auto") || !v[0]) p.dongle[0] = 0;
        else if (sscanf(v, "%x:%x", &vid, &pid) == 2 && vid <= 0xffff && pid <= 0xffff)
            snprintf(p.dongle, sizeof(p.dongle), "%04x:%04x", vid, pid);
        else { snprintf(err, err_len, "dongle: auto, or vvvv:pppp (see --list-dongles)"); return false; }
        return true;
    }
    snprintf(err, err_len, "Unknown preference \"%s\" (codecs, bitrate, volume, capture, auto_search, dongle, volume_keys, notifications, rate, battery_icon).", key);
    return false;
}

bool prefs_set(const char *key, const char *value, char *err, int err_len) {
    err[0] = 0;
    if (!set_one(key, value, err, err_len)) return false;
    prefs_save();
    return true;
}

void prefs_codec_text(char *out, int len) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%s", p.codecs);
    out[0] = 0;
    for (char *t = strtok(buf, ","); t; t = strtok(NULL, ",")) {
        char up[8];
        int i = 0;
        for (; t[i] && i < 7; i++) up[i] = (char)((t[i] >= 'a' && t[i] <= 'z') ? t[i] - 'a' + 'A' : t[i]);
        up[i] = 0;
        if (out[0]) strncat(out, " > ", len - strlen(out) - 1);
        strncat(out, up, len - strlen(out) - 1);
    }
}

void prefs_describe(char *out, int len) {
    char codecs[64];
    prefs_codec_text(codecs, sizeof(codecs));
    static const char *vol[] = { "auto", "software", "off" };
    char br[8] = "auto";
    if (p.bitrate) snprintf(br, sizeof(br), "%d", p.bitrate);
    int n = snprintf(out, len, "codecs=%s  bitrate=%s  volume=%s  capture=%s  auto_search=%s  dongle=%s\nKnown headphones:",
                     codecs, br, vol[p.volume_mode], p.capture[0] ? p.capture : "(Windows default)",
                     p.auto_search ? "on" : "off", p.dongle[0] ? p.dongle : "auto");
    if (!nknown && n < len) n += snprintf(out + n, len - n, " none");
    for (int i = 0; i < nknown && n < len; i++)
        n += snprintf(out + n, len - n, "\n  %s  %s%s", bd_addr_to_str(known[i].addr),
                      known[i].name[0] ? known[i].name : "(no name)", known[i].preferred ? "  [preferred]" : "");
}

// ---------------------------------------------------------------- file
static time_t mtime_of(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? st.st_mtime : 0;
}

void prefs_save(void) {
    FILE *f = fopen(PREFS_FILE, "w");
    if (!f) return;
    static const char *vol[] = { "auto", "software", "off" };
    fprintf(f, "# lhdc_streamer preferences. Edit freely; the streamer reloads this file when it changes.\n");
    fprintf(f, "# codecs: preference order (lhdc, ldac, aac, sbc). Only LHDC v5 is implemented so far.\n");
    fprintf(f, "codecs=%s\n", p.codecs);
    fprintf(f, "# bitrate: auto, 400, 500, 900 or 1000 (kbps)\n");
    if (p.bitrate) fprintf(f, "bitrate=%d\n", p.bitrate); else fprintf(f, "bitrate=auto\n");
    fprintf(f, "# volume: auto (headphones' own volume), software, off\n");
    fprintf(f, "volume=%s\n", vol[p.volume_mode]);
    fprintf(f, "# capture: part of the Windows playback device name to send; empty = Windows default device\n");
    fprintf(f, "capture=%s\n", p.capture);
    fprintf(f, "# auto_search: search for headphones by itself when none are known (on/off)\n");
    fprintf(f, "auto_search=%s\n", p.auto_search ? "on" : "off");
    fprintf(f, "# dongle: Bluetooth adapter as vvvv:pppp (empty = automatic). Takes effect after a restart.\n");
    fprintf(f, "dongle=%s\n", p.dongle);
    fprintf(f, "# volume_keys: the keyboard volume keys control the buds while they stream (on/off)\n");
    fprintf(f, "volume_keys=%s\n", p.volume_keys ? "on" : "off");
    fprintf(f, "# notifications: a notification when the buds connect (on/off)\n");
    fprintf(f, "notifications=%s\n", p.notifications ? "on" : "off");
    fprintf(f, "# rate: 48000 (recommended) or 96000 (experimental); takes effect after a restart\n");
    fprintf(f, "rate=%d\n", p.rate);
    fprintf(f, "# battery_icon: the lower bud's battery percent as the tray icon (on/off)\n");
    fprintf(f, "battery_icon=%s\n", p.battery_icon ? "on" : "off");
    fprintf(f, "# known headphones: address,last used (unix time),preferred (1/0),name\n");
    for (int i = 0; i < nknown; i++)
        fprintf(f, "device=%s,%u,%d,%s\n", bd_addr_to_str(known[i].addr), (unsigned)known[i].last_used,
                known[i].preferred ? 1 : 0, known[i].name);
    fclose(f);
    file_mtime = mtime_of(PREFS_FILE);
}

static void migrate_old_device_file(void) {
    char line[64], name[64] = "";
    bd_addr_t addr;
    FILE *f = fopen(OLD_DEVICE_FILE, "r");
    if (!f) return;
    bool ok = fgets(line, sizeof(line), f) && sscanf_bd_addr(line, addr);
    if (ok && fgets(name, sizeof(name), f)) name[strcspn(name, "\r\n")] = 0;
    fclose(f);
    if (!ok) return;
    if (!known_find(addr)) {
        known_dev_t *k = &known[nknown++];
        memset(k, 0, sizeof(*k));
        bd_addr_copy(k->addr, addr);
        snprintf(k->name, sizeof(k->name), "%s", name);
        k->last_used = (uint32_t)time(NULL);
    }
    remove(OLD_DEVICE_FILE);
    printf("Moved the remembered headphones from %s to %s.\n", OLD_DEVICE_FILE, PREFS_FILE);
}

void prefs_load(void) {
    nknown = 0;
    FILE *f = fopen(PREFS_FILE, "r");
    if (f) {
        char line[300], err[120];
        while (fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (line[0] == '#' || !line[0]) continue;
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = 0;
            const char *key = line, *v = eq + 1;
            if (!strcmp(key, "device")) {
                char a[32];
                unsigned last = 0;
                int pref = 0, used = 0;
                if (nknown < MAX_KNOWN && sscanf(v, "%31[^,],%u,%d,%n", a, &last, &pref, &used) >= 3) {
                    known_dev_t *k = &known[nknown];
                    memset(k, 0, sizeof(*k));
                    if (!sscanf_bd_addr(a, k->addr)) continue;
                    k->last_used = last;
                    k->preferred = pref != 0;
                    if (used) snprintf(k->name, sizeof(k->name), "%s", v + used);
                    nknown++;
                }
            } else if (!set_one(key, v, err, sizeof(err))) {
                printf("%s: %s\n", PREFS_FILE, err);
            }
        }
        fclose(f);
    }
    int before = nknown;
    migrate_old_device_file();
    sort_known();
    if (!f || nknown != before) prefs_save();
    file_mtime = mtime_of(PREFS_FILE);
}

bool prefs_changed_on_disk(void) {
    time_t m = mtime_of(PREFS_FILE);
    if (m == 0 || m == file_mtime) return false;
    file_mtime = m;
    return true;
}

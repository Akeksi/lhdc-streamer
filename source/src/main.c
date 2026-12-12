// Windows entry point: BTstack over WinUSB (adapted from BTstack's windows-winusb port).

#include <windows.h>
#include <urlmon.h>
#include <wininet.h>
#include <mmsystem.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "btstack_config.h"
#include "driver_wizard.h"

#include "btstack_debug.h"
#include "btstack_event.h"
#include "btstack_memory.h"
#include "btstack_run_loop.h"
#include "btstack_run_loop_windows.h"
#include "btstack_stdin.h"
#include "btstack_stdin_windows.h"
#include "btstack_tlv_windows.h"
#include "classic/btstack_link_key_db_tlv.h"
#include "hci.h"
#include "hci_dump.h"
#include "hci_dump_windows_fs.h"
#include "hci_transport.h"
#include "hci_transport_usb.h"

#include "btstack_chipset_realtek.h"
#include "wasapi_capture.h"
#include "usb_radio.h"

int btstack_main(int argc, const char *argv[]);

static btstack_packet_callback_registration_t hci_event_callback_registration;
static char tlv_db_path[100];
static const btstack_tlv_t *tlv_impl;
static btstack_tlv_windows_t tlv_context;
static bd_addr_t local_addr;
static bool shutdown_triggered;

// --- Realtek dongles (RTL8761B/BU: TP-Link UB500/UB600-class, ASUS BT500, many "BT 5.x" sticks)
// They boot without firmware; Windows' driver normally uploads it. BTstack's Realtek chipset
// code does the same from the "realtek" folder next to the exe (files from linux-firmware's
// rtl_bt, without the .bin extension).
static char realtek_dir[MAX_PATH];
static uint16_t realtek_pid_override;   // --realtek-pid XXXX / LHDC_REALTEK_PID

static bool realtek_vendor(uint16_t vid) {
    switch (vid) {
        case 0x0bda:  // Realtek
        case 0x2357:  // TP-Link
        case 0x0b05:  // ASUS
        case 0x7392:  // Edimax
        case 0x2550:  // Realtek-based no-name
        case 0x2c0a:  // Realtek-based no-name
            return true;
        default:
            return false;
    }
}

static bool realtek_known_pid(uint16_t pid) {
    uint16_t n = btstack_chipset_realtek_get_num_usb_controllers();
    for (uint16_t i = 0; i < n; i++) {
        uint16_t v, p;
        btstack_chipset_realtek_get_vendor_product_id(i, &v, &p);
        if (p == pid) return true;
    }
    return false;
}

// Missing firmware: offer to fetch it from the Linux firmware collection (GitLab mirror of
// linux-firmware; kernel.org's web frontend blocks non-browser downloads). Files are checked
// for Realtek's signatures before they are used, so an error page never ends up as "firmware".
#define FIRMWARE_URL "https://gitlab.com/kernel-firmware/linux-firmware/-/raw/main/rtl_bt/"

static bool file_has_prefix(const char *path, const uint8_t *sig, size_t n) {
    uint8_t buf[8];
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t got = fread(buf, 1, n, f);
    fclose(f);
    return got == n && memcmp(buf, sig, n) == 0;
}

static bool firmware_file_ok(const char *path, bool config) {
    static const uint8_t cfg_magic[4] = { 0x55, 0xab, 0x23, 0x87 };
    if (config) return file_has_prefix(path, cfg_magic, 4);
    return file_has_prefix(path, (const uint8_t *)"Realtech", 8) || file_has_prefix(path, (const uint8_t *)"RTBTCore", 8);
}

static bool download_firmware_file(const char *name, const char *dest, bool config) {
    char url[256], tmp[MAX_PATH + 8];
    snprintf(url, sizeof(url), FIRMWARE_URL "%s.bin", name);
    snprintf(tmp, sizeof(tmp), "%s.part", dest);
    printf("  downloading %s\n", url);
    DeleteUrlCacheEntryA(url);
    if (URLDownloadToFileA(NULL, url, tmp, 0, NULL) != S_OK) {
        printf("  download failed.\n");
        return false;
    }
    if (!firmware_file_ok(tmp, config)) {
        printf("  the downloaded file is not Realtek firmware; not using it.\n");
        DeleteFileA(tmp);
        return false;
    }
    return MoveFileExA(tmp, dest, MOVEFILE_REPLACE_EXISTING) != 0;
}

// Returns true when both files are present (possibly after downloading them).
static bool ensure_realtek_firmware(uint16_t chip_pid, bool ask) {
    const char *names[2];
    if (!btstack_chipset_realtek_get_file_names(chip_pid, &names[0], &names[1])) return false;
    char paths[2][MAX_PATH + 64];
    bool missing[2], any = false;
    for (int i = 0; i < 2; i++) {
        snprintf(paths[i], sizeof(paths[i]), "%s/%s", realtek_dir, names[i]);
        missing[i] = !firmware_file_ok(paths[i], i == 1);
        any |= missing[i];
    }
    if (!any) return true;

    char msg[600];
    snprintf(msg, sizeof(msg),
             "This Realtek Bluetooth dongle needs firmware that is not in the \"realtek\" folder:\n\n"
             "  %s%s%s\n\n"
             "Download it now from the Linux firmware collection (gitlab.com/kernel-firmware, under 100 KB)?\n\n"
             "Without it the dongle will not start.",
             missing[0] ? names[0] : "", (missing[0] && missing[1]) ? ", " : "", missing[1] ? names[1] : "");
    printf("Realtek firmware missing: %s%s%s\n", missing[0] ? names[0] : "", (missing[0] && missing[1]) ? ", " : "",
           missing[1] ? names[1] : "");
    if (ask && MessageBoxA(NULL, msg, "LHDC buds: dongle firmware",
                    MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND | MB_TOPMOST) != IDYES) {
        printf("Not downloading. Put the files in %s yourself (linux-firmware rtl_bt, drop the .bin).\n", realtek_dir);
        return false;
    }
    CreateDirectoryA(realtek_dir, NULL);
    for (int i = 0; i < 2; i++) {
        if (missing[i] && !download_firmware_file(names[i], paths[i], i == 1)) {
            if (ask) MessageBoxA(NULL, "The firmware download failed. See run_log.txt.", "LHDC buds: dongle firmware",
                        MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
            return false;
        }
    }
    printf("Firmware downloaded.\n");
    return true;
}

// The adapter probe found a specific Realtek chip (--realtek-pid still wins).
void lhdc_set_realtek_chip(uint16_t chip) {
    if (!realtek_pid_override) realtek_pid_override = chip;
}

static void set_realtek_dir(void) {
    char exe[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, exe, sizeof(exe));
    char *slash = n ? strrchr(exe, '\\') : NULL;
    if (slash) { *slash = 0; snprintf(realtek_dir, sizeof(realtek_dir), "%s/realtek", exe); }
    else btstack_strcpy(realtek_dir, sizeof(realtek_dir), "realtek");
}

static void usb_info(uint16_t vid, uint16_t pid) {
    printf("USB dongle %04x:%04x.\n", vid, pid);
    if (!realtek_pid_override && !realtek_vendor(vid)) return;

    uint16_t chip_pid = pid;
    if (realtek_pid_override) {
        chip_pid = realtek_pid_override;
    } else if (vid != 0x0bda || !realtek_known_pid(pid)) {
        // Rebranded sticks use their own vendor/product IDs; nearly all current ones are RTL8761BU.
        chip_pid = 0x8771;
    }
    if (!realtek_known_pid(chip_pid)) {
        printf("Realtek dongle with unknown chip id %04x: not loading firmware.\n", chip_pid);
        return;
    }

    set_realtek_dir();
    printf("Realtek dongle: loading firmware from %s (chip id %04x).\n", realtek_dir, chip_pid);
    ensure_realtek_firmware(chip_pid, true);   // asks before downloading anything
    btstack_chipset_realtek_set_firmware_folder_path(realtek_dir);
    btstack_chipset_realtek_set_config_folder_path(realtek_dir);
    btstack_chipset_realtek_set_product_id(chip_pid);
    hci_set_chipset(btstack_chipset_realtek_instance());
    hci_enable_custom_pre_init();
}

static void packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel; (void)size;
    if (packet_type != HCI_EVENT_PACKET) return;
    if (hci_event_packet_get_type(packet) == HCI_EVENT_TRANSPORT_USB_INFO) {
        usb_info(hci_event_transport_usb_info_get_vendor_id(packet),
                 hci_event_transport_usb_info_get_product_id(packet));
        return;
    }
    if (hci_event_packet_get_type(packet) != BTSTACK_EVENT_STATE) return;
    switch (btstack_event_state_get_state(packet)) {
        case HCI_STATE_WORKING:
            gap_local_bd_addr(local_addr);
            printf("Bluetooth dongle ready (%s).\n", bd_addr_to_str(local_addr));
            btstack_strcpy(tlv_db_path, sizeof(tlv_db_path), "btstack_");
            btstack_strcat(tlv_db_path, sizeof(tlv_db_path), bd_addr_to_str_with_delimiter(local_addr, '-'));
            btstack_strcat(tlv_db_path, sizeof(tlv_db_path), ".tlv");
            tlv_impl = btstack_tlv_windows_init_instance(&tlv_context, tlv_db_path);
            btstack_tlv_set_instance(tlv_impl, &tlv_context);
            hci_set_link_key_db(btstack_link_key_db_tlv_get_instance(tlv_impl, &tlv_context));
            break;
        case HCI_STATE_OFF:
            btstack_tlv_windows_deinit(&tlv_context);
            if (!shutdown_triggered) break;
            btstack_stdin_reset();
            wasapi_capture_stop();
            timeEndPeriod(1);
            exit(0);
            break;
        default:
            break;
    }
}

static VOID CALLBACK shutdown_deadline(PVOID context, BOOLEAN fired) {
    (void)context;
    (void)fired;
    TerminateProcess(GetCurrentProcess(), 1);
}

// The tray can arm this while the Bluetooth thread is still starting.
void lhdc_arm_shutdown_watchdog(void) {
    static volatile LONG armed;
    if (InterlockedCompareExchange(&armed, 1, 0)) return;

    HANDLE watchdog;
    if (!CreateTimerQueueTimer(&watchdog, NULL, shutdown_deadline, NULL, 3000, 0, WT_EXECUTEONLYONCE)) {
        printf("Could not start the shutdown watchdog (error %lu).\n", GetLastError());
        InterlockedExchange(&armed, 0);
    }
}

// Called on the BTstack thread. Keep dispatching Bluetooth events until HCI_STATE_OFF.
void lhdc_request_shutdown(void) {
    if (shutdown_triggered) return;
    shutdown_triggered = true;
    lhdc_arm_shutdown_watchdog();
    printf("Shutting down...\n");
    hci_power_control(HCI_POWER_OFF);
}

void lhdc_quit(void);  // lhdc_streamer.c

int main(int argc, const char *argv[]) {
    // In --tray mode, detach our own console window immediately so even early dialogs
    // (like "already running") never show a terminal window behind them.
    bool tray = false;
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--tray")) tray = true;
    if (tray && GetConsoleWindow()) {
        DWORD pids[4];
        if (GetConsoleProcessList(pids, 4) <= 1) {
            ShowWindow(GetConsoleWindow(), SW_HIDE);
            FreeConsole();
        }
    }

    // Enable Per-Monitor V2 DPI awareness so tray icons, dialogs, and startup logo are razor-sharp.
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32) {
        typedef BOOL (WINAPI *set_dpi_fn)(HANDLE);
        set_dpi_fn fn = (set_dpi_fn)(void *)GetProcAddress(u32, "SetProcessDpiAwarenessContext");
        if (fn) fn((HANDLE)(intptr_t)-4); // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
    }
    if (argc >= 2 && !strcmp(argv[1], "--restore-windows"))
        return argc == 3 ? driver_restore(argv[2]) : 1;
    setvbuf(stdout, NULL, _IONBF, 0);
    SetConsoleOutputCP(CP_UTF8);
    timeBeginPeriod(1);   // 1 ms timer resolution for smooth packet pacing

    bool log = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--log") == 0) log = true;
        if (strcmp(argv[i], "--realtek-pid") == 0 && i + 1 < argc)
            realtek_pid_override = (uint16_t)strtoul(argv[i + 1], NULL, 16);
    }
    const char *env_pid = getenv("LHDC_REALTEK_PID");
    if (env_pid && !realtek_pid_override) realtek_pid_override = (uint16_t)strtoul(env_pid, NULL, 16);

    // --get-firmware [HEX]: fetch a Realtek dongle's firmware ahead of time (default chip 8771), then exit.
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--get-firmware") != 0) continue;
        uint16_t chip = (i + 1 < argc && argv[i + 1][0] != '-') ? (uint16_t)strtoul(argv[i + 1], NULL, 16) : 0x8771;
        if (chip == 0x7961 || chip == 0x7922 || chip == 0x7925 || chip == 0x7902)
            return usb_radio_get_mediatek_firmware(chip) ? 0 : 1;
        set_realtek_dir();
        if (!realtek_known_pid(chip)) { printf("Unknown Realtek chip id %04x.\n", chip); return 1; }
        bool ok = ensure_realtek_firmware(chip, false);
        printf("%s\n", ok ? "Firmware is in place." : "Could not get the firmware.");
        return ok ? 0 : 1;
    }

    btstack_memory_init();
    btstack_run_loop_init(btstack_run_loop_windows_get_instance());

    if (log) {
        hci_dump_windows_fs_open("hci_dump.pklg", HCI_DUMP_PACKETLOGGER);
        hci_dump_init(hci_dump_windows_fs_get_instance());
        printf("Writing Bluetooth packet log to hci_dump.pklg\n");
    }

    hci_init(hci_transport_usb_instance(), NULL);

    hci_event_callback_registration.callback = &packet_handler;
    hci_add_event_handler(&hci_event_callback_registration);

    // Keyboard input only with a console: --tray closes it, and reading a closed one spins.
    if (!tray) {
        btstack_stdin_windows_init();
        btstack_stdin_window_register_ctrl_c_callback(&lhdc_quit);
    }

    btstack_main(argc, argv);
    btstack_run_loop_execute();
    return 0;
}

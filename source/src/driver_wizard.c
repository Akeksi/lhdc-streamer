// Bluetooth adapter identification and per-device Windows driver rollback.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <setupapi.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "driver_wizard.h"
#include "usb_radio.h"
#include "resource.h"

static HWND wizard;
static usb_radio_t radios[MAX_RADIOS];
static int radio_count;
static void (*send_command)(const char *);

static bool has_service(const char *instance, bool winusb) {
    usb_radio_t found[MAX_RADIOS];
    int count = usb_radio_list_for_setup(found, MAX_RADIOS);
    for (int i = 0; i < count; ++i)
        if (!_stricmp(found[i].instance, instance)) return found[i].winusb == winusb;
    return false;
}

static DWORD rollback(const char *instance, BOOL *reboot) {
    typedef BOOL (WINAPI *rollback_fn)(HDEVINFO, PSP_DEVINFO_DATA, HWND, DWORD, PBOOL);
    HMODULE lib = LoadLibraryExW(L"newdev.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!lib) return GetLastError();
    rollback_fn run = (rollback_fn)(void *)GetProcAddress(lib, "DiRollbackDriver");
    DWORD error = ERROR_PROC_NOT_FOUND;
    if (run) {
        HDEVINFO set = SetupDiCreateDeviceInfoList(NULL, NULL);
        SP_DEVINFO_DATA dev = { .cbSize = sizeof(dev) };
        if (set == INVALID_HANDLE_VALUE || !SetupDiOpenDeviceInfoA(set, instance, NULL, 0, &dev))
            error = GetLastError();
        else if (!has_service(instance, true))
            error = ERROR_DEVICE_NOT_CONNECTED;
        else
            error = run(set, &dev, NULL, 0, reboot) ? ERROR_SUCCESS : GetLastError();
        if (set != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(set);
    }
    FreeLibrary(lib);
    return error;
}

// Elevated, short-lived process. Reserve the streamer's single-instance slot
// during rollback so a restart cannot reclaim the WinUSB interface.
int driver_restore(const char *instance) {
    const char *title = "Restore Windows Bluetooth";
    HANDLE slot = NULL;
    for (int i = 0; i < 100; ++i) {
        slot = CreateMutexA(NULL, FALSE, "lhdc_streamer_running");
        if (!slot || GetLastError() != ERROR_ALREADY_EXISTS) break;
        CloseHandle(slot);
        slot = NULL;
        Sleep(100);
    }
    if (!slot || !has_service(instance, true)) {
        MessageBoxA(NULL, slot ? "The selected WinUSB Bluetooth adapter is no longer present. No changes made."
                               : "Could not get exclusive access. Quit LHDC Streamer and retry.",
                    title, MB_ICONWARNING);
        if (slot) CloseHandle(slot);
        return 1;
    }
    BOOL reboot = FALSE;
    DWORD error = rollback(instance, &reboot);
    bool verified = false;
    if (!error && !reboot) {
        for (int i = 0; i < 25; ++i) {
            if (has_service(instance, false)) { verified = true; break; }
            Sleep(200);
        }
    }
    CloseHandle(slot);
    char message[1024], reason[128];
    if (error) snprintf(reason, sizeof(reason), "Windows could not roll back this driver (error 0x%08lX).", error);
    else snprintf(reason, sizeof(reason), "Could not verify the Windows Bluetooth driver.");
    if (verified) snprintf(message, sizeof(message), "Windows Bluetooth driver (BTHUSB) detected on\n%s", instance);
    else if (!error && reboot) snprintf(message, sizeof(message),
        "Windows requested a restart. Restart the computer and check this adapter in Device Manager:\n%s", instance);
    else snprintf(message, sizeof(message),
        "%s\n%s\n\nIn Device Manager, match Details > Device instance path. Choose Update driver > "
        "Browse my computer > Let me pick and select a compatible Bluetooth driver. "
        "If none is listed, install the manufacturer's Bluetooth driver.", reason, instance);
    MessageBoxA(NULL, message, title, verified || (!error && reboot) ? MB_ICONINFORMATION : MB_ICONWARNING);
    return error || (!verified && !reboot);
}

static void request_restore(HWND dialog) {
    LRESULT index = SendDlgItemMessageW(dialog, IDC_DRV_LIST, LB_GETCURSEL, 0, 0);
    if (!send_command || index < 0 || index >= radio_count || !radios[index].winusb) return;
    char args[320], prompt[600], exe[MAX_PATH];
    const char *instance = radios[index].instance;
    if (strchr(instance, '"') || !has_service(instance, true)) {
        MessageBoxA(dialog, "Adapter changed. Refresh and select it again.", "Bluetooth driver setup", MB_ICONWARNING);
        return;
    }
    snprintf(args, sizeof(args), "--restore-windows \"%s\"", instance);
    snprintf(prompt, sizeof(prompt), "Quit LHDC Streamer and ask Windows to roll back the driver for\n%s\n%s?\n\n"
             "This stops playback. Windows needs administrator approval.", radios[index].name, instance);
    if (MessageBoxA(dialog, prompt, "Restore Windows Bluetooth", MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES)
        return;
    DWORD len = GetModuleFileNameA(NULL, exe, ARRAYSIZE(exe));
    if (len && len < ARRAYSIZE(exe) &&
        (INT_PTR)ShellExecuteA(dialog, "runas", exe, args, NULL, SW_HIDE) > 32) {
        EnableWindow(GetDlgItem(dialog, IDC_DRV_RESTORE), FALSE);
        send_command("quit");
    } else {
        MessageBoxA(dialog, "Rollback was cancelled or could not start. No changes made.",
                    "Bluetooth driver setup", MB_ICONWARNING);
    }
}

static void show_adapter(HWND dialog) {
    LRESULT selected = SendDlgItemMessageW(dialog, IDC_DRV_LIST, LB_GETCURSEL, 0, 0);
    const usb_radio_t *radio = selected >= 0 && selected < radio_count ? &radios[selected] : NULL;
    SetDlgItemTextA(dialog, IDC_DRV_INSTANCE, radio ? radio->instance : "");
    EnableWindow(GetDlgItem(dialog, IDC_DRV_RESTORE), radio && radio->winusb && send_command);
    const wchar_t *instructions;
    if (!radio) {
        instructions = L"No USB Bluetooth adapter found. Check Device Manager or plug in your dongle and click Refresh.";
    } else if (radio->winusb) {
        instructions = L"Restore to Windows quits the streamer and requests Roll Back Driver. If unavailable, match the "
                       L"device instance ID above in Device Manager and install the compatible Bluetooth "
                       L"driver from the adapter or laptop manufacturer.";
    } else {
        instructions = L"To use this adapter with LHDC Streamer, match its device instance ID in Device Manager, then "
                       L"install WinUSB for that adapter with Zadig. This replaces Windows Bluetooth on that "
                       L"adapter. Restart the streamer after the change.";
    }
    SetDlgItemTextW(dialog, IDC_DRV_NOTE, instructions);
}

static void refresh_adapters(HWND dialog) {
    HWND list = GetDlgItem(dialog, IDC_DRV_LIST);
    LRESULT previous = SendMessageW(list, LB_GETCURSEL, 0, 0);
    char instance[sizeof(radios[0].instance)] = "";
    if (previous >= 0 && previous < radio_count)
        snprintf(instance, sizeof(instance), "%s", radios[previous].instance);

    radio_count = usb_radio_list_for_setup(radios, MAX_RADIOS);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    int selected = 0;
    for (int i = 0; i < radio_count; i++) {
        const usb_radio_t *radio = &radios[i];
        const char *service = radio->winusb ? (radio->path[0] ? "WinUSB" : "WinUSB (no usable interface)")
                                          : "Windows Bluetooth";
        char row[160];
        snprintf(row, sizeof(row), "%s [%04x:%04x] - %s", radio->name, radio->vid, radio->pid, service);
        SendMessageA(list, LB_ADDSTRING, 0, (LPARAM)row);
        if (!strcmp(radio->instance, instance)) selected = i;
    }
    if (radio_count) SendMessageW(list, LB_SETCURSEL, selected, 0);
    show_adapter(dialog);
}

static INT_PTR CALLBACK wizard_proc(HWND dialog, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_INITDIALOG:
            refresh_adapters(dialog);
            return TRUE;
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDC_DRV_LIST:
                    if (HIWORD(wp) == LBN_SELCHANGE) show_adapter(dialog);
                    return TRUE;
                case IDC_DRV_RESTORE:
                    request_restore(dialog);
                    return TRUE;
                case IDC_DRV_REFRESH:
                    refresh_adapters(dialog);
                    return TRUE;
                case IDC_DRV_MANAGER: {
                    wchar_t path[MAX_PATH];
                    UINT len = GetSystemDirectoryW(path, ARRAYSIZE(path));
                    if (len && len + ARRAYSIZE(L"\\devmgmt.msc") <= ARRAYSIZE(path)) {
                        wcscat(path, L"\\devmgmt.msc");
                        if ((INT_PTR)ShellExecuteW(dialog, L"open", path, NULL, NULL, SW_SHOWNORMAL) > 32)
                            return TRUE;
                    }
                    MessageBoxW(dialog, L"Could not open Device Manager. Open it from the Start menu.",
                                L"Bluetooth driver setup", MB_OK | MB_ICONWARNING);
                    return TRUE;
                }
                case IDCANCEL:
                    DestroyWindow(dialog);
                    return TRUE;
            }
            break;
        case WM_CLOSE:
            DestroyWindow(dialog);
            return TRUE;
        case WM_DESTROY:
            wizard = NULL;
            radio_count = 0;
            return TRUE;
    }
    (void)lp;
    return FALSE;
}

void driver_wizard_open(HWND parent, HICON icon_big, HICON icon_small, void (*command)(const char *)) {
    send_command = command;
    if (!wizard) {
        wizard = CreateDialogParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDD_DRIVER_WIZARD),
                                    parent, wizard_proc, 0);
        if (!wizard) return;
        SendMessageW(wizard, WM_SETICON, ICON_BIG, (LPARAM)icon_big);
        SendMessageW(wizard, WM_SETICON, ICON_SMALL, (LPARAM)icon_small);
        ShowWindow(wizard, SW_SHOW);
    }
    SetForegroundWindow(wizard);
}

bool driver_wizard_handle_message(MSG *msg) {
    return wizard && IsDialogMessageW(wizard, msg);
}

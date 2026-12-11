// Read-only Bluetooth adapter identification and driver setup help.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "driver_wizard.h"
#include "usb_radio.h"
#include "resource.h"

static HWND wizard;
static usb_radio_t radios[MAX_RADIOS];
static int radio_count;

static void show_adapter(HWND dialog) {
    LRESULT selected = SendDlgItemMessageW(dialog, IDC_DRV_LIST, LB_GETCURSEL, 0, 0);
    const usb_radio_t *radio = selected >= 0 && selected < radio_count ? &radios[selected] : NULL;
    SetDlgItemTextA(dialog, IDC_DRV_INSTANCE, radio ? radio->instance : "");
    const wchar_t *instructions;
    if (!radio) {
        instructions = L"No USB Bluetooth adapter found. Check Device Manager or plug in your dongle and click Refresh.";
    } else if (radio->winusb) {
        instructions = L"To return this adapter to Windows Bluetooth, quit the streamer first. In Device Manager, match the "
                       L"device instance ID above, then use Driver > Roll Back Driver or reinstall the Bluetooth "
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

void driver_wizard_open(HWND parent, HICON icon_big, HICON icon_small) {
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

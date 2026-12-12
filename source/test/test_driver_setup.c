// Offline dialog test with two simulated radios. Run from source after building.
// gcc -Isrc test/test_driver_setup.c ../build/release/CMakeFiles/lhdc_streamer.dir/src/app.rc.obj -lsetupapi -lshell32 -luser32 -o test_driver_setup.exe
#include <assert.h>
#include "driver_wizard.c"

static bool swapped;
int usb_radio_list_for_setup(usb_radio_t *out, int max) {
    assert(max >= 2);
    const usb_radio_t windows = { .vid=0x8087, .pid=0x0026, .name="Adapter A",
                                  .instance="USB\\VID_8087&PID_0026\\FIRST" };
    const usb_radio_t winusb = { .vid=0x8087, .pid=0x0026, .winusb=true, .name="Adapter B",
                                 .instance="USB\\VID_8087&PID_0026\\SECOND" };
    out[swapped ? 1 : 0] = windows;
    out[swapped ? 0 : 1] = winusb;
    return 2;
}

static void no_command(const char *cmd) { (void)cmd; assert(0); }
int main(void) {
    driver_wizard_open(NULL, NULL, NULL, no_command);
    assert(!IsWindowEnabled(GetDlgItem(wizard, IDC_DRV_RESTORE)));
    assert(wizard && IsWindow(wizard));
    char ids[256], note[600];
    HWND dlg = wizard;
    HWND list = GetDlgItem(dlg, IDC_DRV_LIST);
    assert(SendMessageW(list, LB_GETCOUNT, 0, 0) == 2);
    SendMessageW(list, LB_SETCURSEL, 1, 0);
    SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(IDC_DRV_LIST, LBN_SELCHANGE), (LPARAM)list);
    GetDlgItemTextA(dlg, IDC_DRV_INSTANCE, ids, sizeof(ids));
    assert(!strcmp(ids, "USB\\VID_8087&PID_0026\\SECOND"));
    GetDlgItemTextA(dlg, IDC_DRV_NOTE, note, sizeof(note));
    assert(strstr(note, "Roll Back Driver"));
    assert(IsWindowEnabled(GetDlgItem(dlg, IDC_DRV_RESTORE)));
    assert(has_service(ids, true) && !has_service(ids, false));
    swapped = true;
    SendDlgItemMessageW(dlg, IDC_DRV_REFRESH, BM_CLICK, 0, 0);
    assert(SendMessageW(list, LB_GETCURSEL, 0, 0) == 0);
    GetDlgItemTextA(dlg, IDC_DRV_INSTANCE, ids, sizeof(ids));
    assert(!strcmp(ids, "USB\\VID_8087&PID_0026\\SECOND"));
    SendMessageW(dlg, WM_CLOSE, 0, 0);
    assert(!wizard);
    puts("PASS: setup identifies duplicate USB IDs and preserves exact device selection");
    return 0;
}

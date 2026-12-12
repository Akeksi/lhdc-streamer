// Offline startup and restart regression test. Run test/test_startup.ps1 after a release build.
#include <assert.h>
#include <string.h>
#include <windows.h>
static char launched[2048];
static int attempts;
static BOOL fake_launch(const char *args) {
    attempts++;
    strcpy(launched, args);
    return FALSE;  // never launch or access a real radio
}
#define CreateProcessA(app,args,...) fake_launch(args)
#include "lhdc_streamer.c"
#undef CreateProcessA
#include "tray.c"
void lhdc_set_realtek_chip(uint16_t chip) { (void)chip; }
void lhdc_request_shutdown(void) {}
void lhdc_arm_shutdown_watchdog(void) {}

static char last_command[64];

static void record_command(const char *command) {
    snprintf(last_command, sizeof(last_command), "%s", command);
}

static void drain_messages(void) {
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (headphone_window && IsDialogMessageW(headphone_window, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

int main(void) {
    InitializeCriticalSection(&lock);
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"lhdc_picker_regression";
    assert(RegisterClassW(&wc));
    hwnd = CreateWindowW(wc.lpszClassName, L"Picker test host", 0, 0, 0, 0, 0,
                         NULL, NULL, wc.hInstance, NULL);
    assert(hwnd);
    on_command = record_command;
    tray_status_t snapshot = {0};
    open_headphones(false);
    HWND dialog = headphone_window;
    POINT pos, restored;
    assert(tray_panel_position(&pos));
    DestroyWindow(dialog);
    assert(!tray_panel_position(&restored));
    tray_restore_panel(pos);
    drain_messages();
    assert(tray_panel_position(&restored));
    assert(pos.x == restored.x && pos.y == restored.y);
    snapshot.waiting_for_radio = false;
    snapshot.adapter_ready = snapshot.connected = snapshot.streaming = false;
    tray_update(&snapshot);
    drain_messages();
    assert(!startup_timer_armed);
    snapshot.waiting_for_radio = true;
    tray_update(&snapshot);
    drain_messages();
    assert(startup_timer_armed);
    snapshot.waiting_for_radio = false;
    snapshot.adapter_ready = true;
    tray_update(&snapshot);
    drain_messages();
    assert(!startup_timer_armed);
    snapshot.waiting_for_radio = true;
    snapshot.adapter_ready = false;
    tray_update(&snapshot);
    drain_messages();
    SendMessage(hwnd, WM_TIMER, 1, 0);
    assert(!startup_timer_armed && cur.adapter_timeout && !strcmp(last_command, "startup-timeout"));
    const char *args[] = { "test", "--tray", "--dongle", "2c7c:7009", "--restore-panel", "-51", "87", "--wait-pid", "18", "--startup-retry" };
    launch_argc = ARRAYSIZE(args);
    launch_argv = args;
    restart_args = calloc(launch_argc, sizeof(*restart_args));
    assert(!parse_args(launch_argc, args));
    assert(opt_restore_panel && panel_position.x == -51 && panel_position.y == 87);
    radio_used = 0;
    hci_ready = 0;
    radios[0].mtk_chip = 0x7925;
    hci_started_at = GetTickCount() - MT7925_CHECK_MS;
    last_hci_progress = (LONG)hci_started_at;
    assert(!fast_startup_check_enabled());
    tray_command("startup-check");
    assert(attempts == 0 && !startup_timed_out);
    tray_command("startup-timeout");
    assert(attempts == 0);
    opt_startup_retry = false;
    startup_timed_out = 0;
    radios[0].mtk_chip = 0;
    assert(!fast_startup_check_enabled());
    tray_command("startup-check");
    radios[0].mtk_chip = 0x7925;
    opt_tray = false;
    assert(!fast_startup_check_enabled());
    opt_tray = true;
    assert(fast_startup_check_enabled());
    last_hci_progress = (LONG)GetTickCount();
    tray_command("startup-check");
    assert(!startup_timed_out && attempts == 0);
    hci_ready = 1;
    last_hci_progress = (LONG)hci_started_at;
    tray_command("startup-check");
    assert(!startup_timed_out && attempts == 0);
    hci_ready = 0;
    on_command = tray_command;
    hci_started_at = GetTickCount();
    last_hci_progress = (LONG)hci_started_at;
    tray_check_startup_after(MT7925_CHECK_MS);
    while (!attempts && GetTickCount() - hci_started_at < 5000) {
        MsgWaitForMultipleObjects(0, NULL, FALSE, 100, QS_ALLINPUT);
        drain_messages();
    }
    assert(attempts == 1 && GetTickCount() - hci_started_at >= MT7925_IDLE_MS);
    tray_command("startup-timeout");
    assert(attempts == 1 && strstr(launched, "--startup-retry") && strstr(launched, "2c7c:7009"));
    restart_self(true);
    assert(attempts == 2 && !strstr(launched, "--startup-retry") && !strstr(launched, "--dongle"));
    assert(strstr(launched, "--restore-panel") && !strstr(launched, "-51"));
    DestroyWindow(headphone_window);
    restart_self(true);
    assert(!strstr(launched, "--restore-panel"));
    puts("PASS: restore panel, cancel timer, timeout, MT7925 fast retry, retry cap, switch args and closed panel");

    free(restart_args);
    DestroyWindow(hwnd);
    DeleteCriticalSection(&lock);
    return 0;
}

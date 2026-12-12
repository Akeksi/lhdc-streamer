// Tray icon (see tray.h). Plain Win32 with embedded Apple Liquid Glass icons & startup splash.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "tray.h"
#include "resource.h"
#include "driver_wizard.h"

#define WM_TRAY       (WM_APP + 1)
#define WM_REFRESH    (WM_APP + 2)
#define WM_BALLOON    (WM_APP + 3)
#define WM_HEADPHONES (WM_APP + 4)
#define WM_RESTORE_PANEL (WM_APP + 5)
#define WM_ARM_STARTUP_CHECK (WM_APP + 6)
#define TRAY_ID       1
#define LOW_BATTERY   15

enum {
    ID_HEADPHONES = 100, ID_AUTOSTART, ID_LOG, ID_QUIT, ID_FORGET, ID_UPDATE,
    ID_PREFER, ID_PREFS_EDIT, ID_VOL_AUTO, ID_VOL_SOFT, ID_VOL_OFF, ID_VOL_KEYS,
    ID_NOTIFY, ID_BATT_ICON, ID_DRIVER_WIZARD,
    ID_RADIO_BASE = 400
};

static CRITICAL_SECTION lock;
static tray_status_t    cur, shown;
static bool             have_shown;
static HWND             hwnd;
static UINT             wm_taskbar_created;
static void           (*on_command)(const char *cmd);
static HICON            icons[3];       // off, connected, streaming
static HICON            app_icon_large; // for notifications & window
static int              icon_shown = -1;
static wchar_t          balloon_title[64], balloon_text[200];
static bool             low_warned[2];

// ------------------------------------------------------------------ icon
static HICON load_tray_icon(UINT id) {
    int cx = GetSystemMetrics(SM_CXSMICON);
    int cy = GetSystemMetrics(SM_CYSMICON);
    if (cx < 16) cx = 32;
    if (cy < 16) cy = 32;
    HICON h = (HICON)LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(id),
                                IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR);
    if (!h) h = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP));
    return h;
}

static float clampf_01(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }
static float smoothf(float e0, float e1, float x) {
    float t = clampf_01((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}

// The battery as huge, ultra-crisp digits on a dark-theme Liquid Glass squircle
// with a bright neon status rim (neon green >= 30%, bright gold 15-29%, neon red < 15%).
static HICON make_number_icon(int level) {
    int S = GetSystemMetrics(SM_CXSMICON);
    if (S < 32) S = 32;
    HDC screen = GetDC(NULL);
    HDC dc = CreateCompatibleDC(screen);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = S;
    bi.bmiHeader.biHeight = -S;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP color = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ old = SelectObject(dc, color);
    memset(bits, 0, (size_t)S * S * 4);

    // 1. Render huge extra-bold digits into a temporary black-background DIB
    void *tbits = NULL;
    HBITMAP tbm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &tbits, NULL, 0);
    HDC tdc = CreateCompatibleDC(screen);
    HGDIOBJ told = SelectObject(tdc, tbm);
    memset(tbits, 0, (size_t)S * S * 4);
    wchar_t text[8];
    wsprintfW(text, L"%d", level);
    int fsz = (level >= 100) ? -(int)(S * 0.64f) : -(int)(S * 0.90f);
    HFONT font = CreateFontW(fsz, 0, 0, 0, FW_EXTRABOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                             ANTIALIASED_QUALITY, 0, L"Segoe UI");
    HGDIOBJ of = SelectObject(tdc, font);
    SetBkMode(tdc, TRANSPARENT);
    SetTextColor(tdc, RGB(255, 255, 255));
    RECT rc = { 0, -1, S, S - 1 };
    DrawTextW(tdc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP);
    SelectObject(tdc, of);
    DeleteObject(font);
    GdiFlush();

    // 2. Dark obsidian Liquid Glass squircle + vivid neon status border + pure bright digits
    float nr, ng, nb; // neon status accent color
    if (level < 15) {
        nr = 1.00f; ng = 0.16f; nb = 0.36f; // bright neon crimson-pink
    } else if (level < 30) {
        nr = 1.00f; ng = 0.78f; nb = 0.04f; // bright electric amber-gold
    } else {
        nr = 0.04f; ng = 0.98f; nb = 0.56f; // bright neon emerald-mint
    }

    uint32_t *px = (uint32_t *)bits;
    const uint32_t *tpx = (const uint32_t *)tbits;
    float px_step = 2.0f / (float)S;
    const float r_sq = 0.94f;

    for (int y = 0; y < S; y++) {
        float ny = ((y + 0.5f) / (float)S) * 2.0f - 1.0f;
        for (int x = 0; x < S; x++) {
            float nx = ((x + 0.5f) / (float)S) * 2.0f - 1.0f;
            float ax = fabsf(nx) / r_sq;
            float ay = fabsf(ny) / r_sq;
            float d = (powf(powf(ax, 4.6f) + powf(ay, 4.6f), 1.0f / 4.6f) - 1.0f) * r_sq;

            float mask = 1.0f - smoothf(-px_step, px_step, d);
            if (mask <= 0.001f) continue;

            // Deep dark obsidian glass interior for maximum digit contrast
            float gt = clampf_01((ny + r_sq) / (2.0f * r_sq));
            float cr = 0.06f * (1.0f - gt) + 0.02f * gt;
            float cg = 0.07f * (1.0f - gt) + 0.03f * gt;
            float cb = 0.12f * (1.0f - gt) + 0.06f * gt;

            // Subtle neon under-glow near bottom edge (keeps center dark for digits)
            float edge_glow = smoothf(-0.34f, -0.02f, d) * 0.24f;
            cr = clampf_01(cr + nr * edge_glow);
            cg = clampf_01(cg + ng * edge_glow);
            cb = clampf_01(cb + nb * edge_glow);

            // Vivid glowing neon glass rim
            float rim_w = 0.14f;
            float rim = (1.0f - smoothf(0.0f, rim_w, fabsf(d + rim_w * 0.45f))) * mask;
            float rim_hi = clampf_01(0.75f - 0.18f * nx - 0.22f * ny);
            float rim_a = rim * 0.96f;

            float alpha = clampf_01((0.92f + rim * 0.08f) * mask);
            cr = cr * (1.0f - rim_a) + clampf_01(nr * rim_hi + 0.18f) * rim_a;
            cg = cg * (1.0f - rim_a) + clampf_01(ng * rim_hi + 0.18f) * rim_a;
            cb = cb * (1.0f - rim_a) + clampf_01(nb * rim_hi + 0.18f) * rim_a;

            // Ultra-crisp bright white digits with slight gamma boost for small taskbar sizes
            float raw_ta = (float)(tpx[y * S + x] & 0xFF) / 255.0f;
            float ta = raw_ta > 0.0f ? powf(raw_ta, 0.72f) : 0.0f;
            if (ta > 0.0f) {
                cr = cr * (1.0f - ta) + 1.0f * ta;
                cg = cg * (1.0f - ta) + 1.0f * ta;
                cb = cb * (1.0f - ta) + 1.0f * ta;
                if (ta > alpha) alpha = ta;
            }

            uint32_t R = (uint32_t)(clampf_01(cr) * 255.0f + 0.5f);
            uint32_t G = (uint32_t)(clampf_01(cg) * 255.0f + 0.5f);
            uint32_t B = (uint32_t)(clampf_01(cb) * 255.0f + 0.5f);
            uint32_t A = (uint32_t)(clampf_01(alpha) * 255.0f + 0.5f);
            px[y * S + x] = (A << 24) | (R << 16) | (G << 8) | B;
        }
    }

    SelectObject(tdc, told);
    DeleteObject(tbm);
    DeleteDC(tdc);

    SelectObject(dc, old);
    HBITMAP mask_bm = CreateBitmap(S, S, 1, 1, NULL);
    ICONINFO ii = { TRUE, 0, 0, mask_bm, color };
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(mask_bm);
    DeleteObject(color);
    DeleteDC(dc);
    ReleaseDC(NULL, screen);
    return icon;
}

// The lower of the two buds, or -1 if neither is known.
static int lowest_bud(const tray_status_t *s) {
    int a = s->batt[0], b = s->batt[1];
    return a < 0 ? b : b < 0 ? a : a < b ? a : b;
}

// ------------------------------------------------------------------ text
static const char *anc_text(int c) {
    switch (c) {
        case 0x01: return "Off";
        case 0x02: return "Noise cancelling";
        case 0x04: return "Transparency";
        case 0x10: return "Noise cancelling (strong)";
        case 0x20: return "Noise cancelling (medium)";
        case 0x40: return "Noise cancelling (light)";
        case 0x80: return "Noise cancelling (smart)";
        default:   return NULL;
    }
}

static void battery_text(const tray_status_t *s, char *out, int n) {
    char b[3][24];
    for (int i = 0; i < 3; i++) {
        if (s->batt[i] < 0) snprintf(b[i], sizeof(b[i]), "-");
        else snprintf(b[i], sizeof(b[i]), "%d%%%s", s->batt[i], s->charging[i] ? "+" : "");
    }
    if (s->batt[2] >= 0 && s->case_old) snprintf(b[2], sizeof(b[2]), "%d%% (last seen)", s->batt[2]);
    if (s->batt[2] < 0) snprintf(out, n, "Battery  L %s   R %s", b[0], b[1]);
    else snprintf(out, n, "Battery  L %s   R %s   case %s", b[0], b[1], b[2]);
}

static void to_wide(const char *s, wchar_t *w, int n) {
    if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n)) w[0] = 0;
}

// ------------------------------------------------------------------ icon add / update
static void apply(bool add) {
    tray_status_t s;
    EnterCriticalSection(&lock);
    s = cur;
    LeaveCriticalSection(&lock);

    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = TRAY_ID;
    nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE | NIF_SHOWTIP;
    nid.uCallbackMessage = WM_TRAY;
    int which = s.streaming ? 2 : s.connected ? 1 : 0;
    nid.hIcon = icons[which];
    static HICON number;
    static int number_level = -1;
    int level = s.connected && s.battery_icon ? lowest_bud(&s) : -1;
    HICON stale = NULL;
    if (level >= 0) {
        if (level != number_level) {
            stale = number;
            number = make_number_icon(level);
            number_level = level;
        }
        nid.hIcon = number;
    }

    char tip[128], bat[64];
    battery_text(&s, bat, sizeof(bat));
    if (!s.connected) snprintf(tip, sizeof(tip), "LHDC Streamer\n%s", s.status[0] ? s.status : "Not connected");
    else {
        const char *a = anc_text(s.anc);
        snprintf(tip, sizeof(tip), "LHDC Streamer%s%s\n%s%s%s", s.streaming ? "" : " (connected)",
                 "", s.codec[0] ? s.codec : "", s.codec[0] ? "\n" : "", bat);
        if (a && strlen(tip) + strlen(a) + 2 < sizeof(tip)) { strcat(tip, "\n"); strcat(tip, a); }
    }
    to_wide(tip, nid.szTip, ARRAYSIZE(nid.szTip));
    Shell_NotifyIconW(add ? NIM_ADD : NIM_MODIFY, &nid);
    if (add) {
        nid.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &nid);
    }
    icon_shown = which;
    if (stale) DestroyIcon(stale);
}

static void balloon(void) {
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = TRAY_ID;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = (app_icon_large ? (NIIF_USER | NIIF_LARGE_ICON) : NIIF_INFO)
                      | NIIF_NOSOUND | NIIF_RESPECT_QUIET_TIME;
    nid.hBalloonIcon = app_icon_large;
    EnterCriticalSection(&lock);
    wcsncpy(nid.szInfoTitle, balloon_title, ARRAYSIZE(nid.szInfoTitle) - 1);
    wcsncpy(nid.szInfo, balloon_text, ARRAYSIZE(nid.szInfo) - 1);
    LeaveCriticalSection(&lock);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// ------------------------------------------------------------------ control window

static void show_menu(HWND owner, const POINT *anchor);

typedef struct {
    int value;
    const wchar_t *label;
    const char *command;
} playback_choice_t;

static const playback_choice_t bitrate_choices[] = {
    { 0,    L"Automatic", "bitrate auto" },
    { 400,  L"400 kbps",  "bitrate 400" },
    { 500,  L"500 kbps",  "bitrate 500" },
    { 900,  L"900 kbps",  "bitrate 900" },
    { 1000, L"1000 kbps", "bitrate 1000" },
};

static const playback_choice_t anc_choices[] = {
    { 0x10, L"Noise cancelling (strong)", "anc on" },
    { 0x20, L"Noise cancelling (medium)", "anc medium" },
    { 0x40, L"Noise cancelling (light)",  "anc low" },
    { 0x80, L"Smart noise cancelling",   "anc smart" },
    { 0x04, L"Transparency",             "anc transparency" },
    { 0x01, L"Off",                       "anc off" },
};

static void init_choices(HWND dialog, int id, const playback_choice_t *choices, int count) {
    for (int i = 0; i < count; i++)
        SendDlgItemMessageW(dialog, id, CB_ADDSTRING, 0, (LPARAM)choices[i].label);
}

static void show_choice(HWND dialog, int id, const playback_choice_t *choices, int count, int value) {
    if (SendDlgItemMessageW(dialog, id, CB_GETDROPPEDSTATE, 0, 0)) return;
    int index = 0;
    while (index < count && choices[index].value != value) index++;
    SendDlgItemMessageW(dialog, id, CB_SETCURSEL, index < count ? index : -1, 0);
}

static void send_choice(HWND dialog, int id, const playback_choice_t *choices, int count) {
    LRESULT index = SendDlgItemMessageW(dialog, id, CB_GETCURSEL, 0, 0);
    if (on_command && IsWindowEnabled(GetDlgItem(dialog, id)) && index >= 0 && index < count)
        on_command(choices[index].command);
}

typedef struct {
    char addr[18];
    char name[48];
    const char *description;
} headphone_row_t;

static HWND headphone_window;
static PVOID volatile visible_panel;

bool tray_panel_position(POINT *position) {
    HWND panel = InterlockedCompareExchangePointer(&visible_panel, NULL, NULL);
    RECT bounds;
    if (!panel || !GetWindowRect(panel, &bounds)) return false;
    position->x = bounds.left;
    position->y = bounds.top;
    return true;
}
static headphone_row_t headphone_rows[TRAY_MAX_INCOMING + TRAY_MAX_KNOWN + TRAY_MAX_FOUND];
static int headphone_count;

// Dark-theme GDI resources for the native control window (created on open, freed on close).
static HBRUSH dlg_bg_brush;
static HBRUSH dlg_card_brush;
static HFONT  dlg_title_font;
static HICON  app_icon_small;

static void style_dark_dialog(HWND dialog) {
    HIGHCONTRASTW contrast = { .cbSize = sizeof(contrast) };
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON)) return;

    // 1. Windows 10/11 dark title bar, rounded corners, obsidian caption, and cyan accent border
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (dwm) {
        typedef HRESULT (WINAPI *dwm_attr_fn)(HWND, DWORD, LPCVOID, DWORD);
        dwm_attr_fn set_attr = (dwm_attr_fn)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
        if (set_attr) {
            BOOL dark = TRUE;
            set_attr(dialog, 20, &dark, sizeof(dark));               // DWMWA_USE_IMMERSIVE_DARK_MODE
            set_attr(dialog, 19, &dark, sizeof(dark));               // fallback for older Win10 builds
            DWORD corner = 2;                                         // DWMWCP_ROUND
            set_attr(dialog, 33, &corner, sizeof(corner));           // DWMWA_WINDOW_CORNER_PREFERENCE
            COLORREF border = RGB(48, 190, 238);                      // vibrant cyan Liquid Glass border
            set_attr(dialog, 34, &border, sizeof(border));           // DWMWA_BORDER_COLOR
            COLORREF caption = RGB(14, 16, 24);                       // obsidian header
            set_attr(dialog, 35, &caption, sizeof(caption));         // DWMWA_CAPTION_COLOR
            COLORREF title_txt = RGB(244, 248, 255);
            set_attr(dialog, 36, &title_txt, sizeof(title_txt));     // DWMWA_TEXT_COLOR
        }
        FreeLibrary(dwm);
    }

    // 2. Apply DarkMode_Explorer / DarkMode_CFD visual themes to native child controls
    HMODULE uxt = LoadLibraryW(L"uxtheme.dll");
    typedef HRESULT (WINAPI *set_theme_fn)(HWND, LPCWSTR, LPCWSTR);
    set_theme_fn set_theme = uxt ? (set_theme_fn)(void *)GetProcAddress(uxt, "SetWindowTheme") : NULL;
    if (set_theme) {
        for (HWND child = GetWindow(dialog, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
            wchar_t cls[32] = L"";
            GetClassNameW(child, cls, ARRAYSIZE(cls));
            if (!_wcsicmp(cls, L"ComboBox")) {
                set_theme(child, L"DarkMode_CFD", NULL);
            } else if (!_wcsicmp(cls, L"ListBox")) {
                set_theme(child, L"DarkMode_Explorer", NULL);
            } else if (!_wcsicmp(cls, L"Button")) {
                LONG st = GetWindowLongW(child, GWL_STYLE) & BS_TYPEMASK;
                if (st == BS_GROUPBOX) {
                    // Disable light visual style on group box text so WM_CTLCOLORSTATIC paints crisp light text
                    set_theme(child, L"", L"");
                } else {
                    set_theme(child, L"DarkMode_Explorer", NULL);
                }
            }
        }
    }

    if (uxt) FreeLibrary(uxt);
    if (!dlg_bg_brush)   dlg_bg_brush   = CreateSolidBrush(RGB(14, 16, 24));
    if (!dlg_card_brush) dlg_card_brush = CreateSolidBrush(RGB(22, 26, 38));
    if (!dlg_title_font) {
        HDC hdc = GetDC(dialog);
        int dpi = hdc ? GetDeviceCaps(hdc, LOGPIXELSY) : 96;
        if (hdc) ReleaseDC(dialog, hdc);
        dlg_title_font = CreateFontW(-MulDiv(11, dpi, 72), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                     CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    }
    if (dlg_title_font)
        SendDlgItemMessageW(dialog, IDC_PICK_STATUS, WM_SETFONT, (WPARAM)dlg_title_font, TRUE);
}

static int headphone_index(const headphone_row_t *rows, int count, const char *addr) {
    for (int i = 0; i < count; i++)
        if (!strcmp(rows[i].addr, addr)) return i;
    return -1;
}

static void add_headphone(headphone_row_t *rows, int *count, const char *addr, const char *name,
                          const char *description) {
    int index = headphone_index(rows, *count, addr);
    if (index < 0) {
        index = (*count)++;
        snprintf(rows[index].addr, sizeof(rows[index].addr), "%s", addr);
        rows[index].description = description;
    }
    if (!rows[index].name[0])
        snprintf(rows[index].name, sizeof(rows[index].name), "%s", name);
}

static void headphone_buttons(HWND dialog, const tray_status_t *s) {
    LRESULT selected = SendDlgItemMessageW(dialog, IDC_PICK_LIST, LB_GETCURSEL, 0, 0);
    bool can_connect = selected >= 0 && selected < headphone_count &&
                       !(s->connected && !strcmp(headphone_rows[selected].addr, s->selected_addr));
    EnableWindow(GetDlgItem(dialog, IDOK), s->adapter_ready && can_connect);
    EnableWindow(GetDlgItem(dialog, IDC_PICK_SEARCH), s->adapter_ready && !s->scanning);
}

static void refresh_headphones(HWND dialog) {
    tray_status_t s;
    EnterCriticalSection(&lock);
    s = cur;
    LeaveCriticalSection(&lock);

    headphone_row_t rows[ARRAYSIZE(headphone_rows)];
    memset(rows, 0, sizeof(rows));
    int count = 0;
    for (int i = 0; i < s.nincoming; i++)
        add_headphone(rows, &count, s.incoming[i].addr, s.incoming[i].name, "Incoming request");
    for (int i = 0; i < s.nknown; i++)
        add_headphone(rows, &count, s.known[i].addr, s.known[i].name, "Remembered");
    for (int i = 0; i < s.nfound; i++)
        add_headphone(rows, &count, s.found[i].addr, s.found[i].name,
                      s.found[i].audio ? "Search result" : "Search result, non-audio");

    HWND list = GetDlgItem(dialog, IDC_PICK_LIST);
    if (count != headphone_count || memcmp(rows, headphone_rows, count * sizeof(rows[0])) != 0) {
        LRESULT previous = SendMessageW(list, LB_GETCURSEL, 0, 0);
        const char *addr = previous >= 0 && previous < headphone_count
                           ? headphone_rows[previous].addr : s.selected_addr;
        int selected = headphone_index(rows, count, addr);

        SendMessageW(list, WM_SETREDRAW, FALSE, 0);
        SendMessageW(list, LB_RESETCONTENT, 0, 0);
        memcpy(headphone_rows, rows, sizeof(rows));
        headphone_count = count;
        for (int i = 0; i < count; i++) {
            wchar_t label[128];
            char line[128];
            const headphone_row_t *row = &rows[i];
            if (row->name[0])
                snprintf(line, sizeof(line), "%s (%s)  -  %s", row->name, row->addr, row->description);
            else
                snprintf(line, sizeof(line), "%s  -  %s", row->addr, row->description);
            to_wide(line, label, ARRAYSIZE(label));
            SendMessageW(list, LB_ADDSTRING, 0, (LPARAM)label);
        }
        if (count) SendMessageW(list, LB_SETCURSEL, selected >= 0 ? selected : 0, 0);
        SendMessageW(list, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(list, NULL, TRUE);
    }

    wchar_t status[96];
    const char *headline = s.status[0] ? s.status : "Starting Bluetooth adapter...";
    if (s.scanning) headline = "Searching for Bluetooth devices...";
    else if (s.adapter_ready && s.scanned && !count && !s.selected_addr[0])
        headline = "No Bluetooth devices found.";
    to_wide(headline, status, ARRAYSIZE(status));
    SetDlgItemTextW(dialog, IDC_PICK_STATUS, status);
    SetDlgItemTextW(dialog, IDC_PICK_HINT,
        s.scanning ? L"Put your headphones in pairing mode to find them."
                   : !count ? L"Put your headphones in pairing mode and click Search." : L"");
    SetDlgItemTextW(dialog, IDC_PICK_SEARCH, (s.scanning || s.scanned) ? L"Search &again" : L"Se&arch");
    headphone_buttons(dialog, &s);
    EnableWindow(GetDlgItem(dialog, IDC_PICK_RECONNECT), s.adapter_ready && s.selected_addr[0]);

    char battery[64], details[180];
    wchar_t text[180];
    battery_text(&s, battery, sizeof(battery));
    snprintf(details, sizeof(details), "%s%s%s", s.codec, s.codec[0] && s.connected ? "   |   " : "",
             s.connected ? battery : "");
    to_wide(details, text, ARRAYSIZE(text));
    SetDlgItemTextW(dialog, IDC_PICK_DETAILS, text);

    snprintf(details, sizeof(details), "No Bluetooth adapter selected");
    for (int i = 0; i < s.nradios && i < TRAY_MAX_RADIOS; i++) {
        if (!s.radios[i].current) continue;
        snprintf(details, sizeof(details), "Adapter   [%s]   %s", s.radios[i].id, s.radios[i].name);
        break;
    }
    to_wide(details, text, ARRAYSIZE(text));
    SetDlgItemTextW(dialog, IDC_PICK_ADAPTER, text);

    bool buds_keys = s.volume_keys && s.volume_mode != 2;
    SetDlgItemTextW(dialog, IDC_PICK_KEYS, buds_keys ? L"Volume &keys: Buds" : L"Volume &keys: Windows");
    CheckDlgButton(dialog, IDC_PICK_KEYS, buds_keys ? BST_CHECKED : BST_UNCHECKED);
    EnableWindow(GetDlgItem(dialog, IDC_PICK_KEYS), s.volume_mode != 2);
    bool control = s.adapter_ready && s.control_ok;
    SetDlgItemTextW(dialog, IDC_PICK_HIRES, !control || s.hires < 0 ? L"&Hi-res codec" :
                    s.hires ? L"&Hi-res: On" : L"&Hi-res: Off");
    SetDlgItemTextW(dialog, IDC_PICK_GAME, !control || s.game < 0 ? L"&Game mode" :
                    s.game ? L"&Game mode: On" : L"&Game mode: Off");
    show_choice(dialog, IDC_PICK_BITRATE, bitrate_choices, ARRAYSIZE(bitrate_choices), s.fixed_kbps);
    show_choice(dialog, IDC_PICK_ANC, anc_choices, ARRAYSIZE(anc_choices), s.anc);
    EnableWindow(GetDlgItem(dialog, IDC_PICK_BITRATE), s.adapter_ready);
    EnableWindow(GetDlgItem(dialog, IDC_PICK_ANC), control);
    EnableWindow(GetDlgItem(dialog, IDC_PICK_HIRES), control);
    EnableWindow(GetDlgItem(dialog, IDC_PICK_GAME), control);
    CheckDlgButton(dialog, IDC_PICK_HIRES, s.hires == 1 ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_PICK_GAME, s.game == 1 ? BST_CHECKED : BST_UNCHECKED);
    if (s.negotiated_max_kbps) swprintf(text, ARRAYSIZE(text), L"Link limit %u kbps", s.negotiated_max_kbps);
    else text[0] = 0;
    SetDlgItemTextW(dialog, IDC_PICK_MAX_RATE, text);
    swprintf(text, ARRAYSIZE(text), L"&Volume mixer (%d%%)", s.volume);
    SetDlgItemTextW(dialog, IDC_PICK_VOLUME, text);
}

static INT_PTR CALLBACK headphone_proc(HWND dialog, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_INITDIALOG:
            SendMessageW(dialog, WM_SETICON, ICON_BIG, (LPARAM)app_icon_large);
            SendMessageW(dialog, WM_SETICON, ICON_SMALL, (LPARAM)(app_icon_small ? app_icon_small : app_icon_large));
            style_dark_dialog(dialog);
            init_choices(dialog, IDC_PICK_BITRATE, bitrate_choices, ARRAYSIZE(bitrate_choices));
            init_choices(dialog, IDC_PICK_ANC, anc_choices, ARRAYSIZE(anc_choices));
            refresh_headphones(dialog);
            return TRUE;
        case WM_CTLCOLORDLG:
            return (INT_PTR)dlg_bg_brush;
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT: {
            if (!dlg_card_brush) return FALSE;
            HDC hdc = (HDC)wp;
            SetTextColor(hdc, RGB(242, 247, 255));
            SetBkColor(hdc, RGB(22, 26, 38));
            return (INT_PTR)dlg_card_brush;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            if (!dlg_bg_brush) return FALSE;
            HDC hdc = (HDC)wp;
            HWND ctrl = (HWND)lp;
            int id = GetDlgCtrlID(ctrl);
            SetBkMode(hdc, TRANSPARENT);
            SetBkColor(hdc, RGB(14, 16, 24));
            if (id == IDC_PICK_STATUS) {
                EnterCriticalSection(&lock);
                bool streaming = cur.streaming;
                bool connected = cur.connected;
                bool stuck = cur.adapter_timeout;
                LeaveCriticalSection(&lock);
                SetTextColor(hdc, streaming ? RGB(45, 245, 165)
                                : connected ? RGB(72, 232, 255)
                                : stuck     ? RGB(255, 96, 132)
                                            : RGB(255, 200, 64));
            } else if (id == IDC_PICK_DETAILS) {
                SetTextColor(hdc, RGB(188, 204, 232));
            } else if (id == IDC_PICK_HINT) {
                SetTextColor(hdc, RGB(140, 156, 186));
            } else if (id == IDC_PICK_MAX_RATE) {
                SetTextColor(hdc, RGB(128, 212, 255));
            } else {
                SetTextColor(hdc, RGB(232, 238, 250));
            }
            return (INT_PTR)dlg_bg_brush;
        }
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDC_PICK_LIST:
                    if (HIWORD(wp) == LBN_SELCHANGE) refresh_headphones(dialog);
                    if (HIWORD(wp) != LBN_DBLCLK) return TRUE;
                    // Double-click and Connect use the same selected row.
                    /* fall through */
                case IDOK: {
                    LRESULT selected = SendDlgItemMessageW(dialog, IDC_PICK_LIST, LB_GETCURSEL, 0, 0);
                    if (on_command && IsWindowEnabled(GetDlgItem(dialog, IDOK)) &&
                        selected >= 0 && selected < headphone_count) {
                        char command[32];
                        snprintf(command, sizeof(command), "connect %s", headphone_rows[selected].addr);
                        on_command(command);
                    }
                    return TRUE;
                }
                case IDC_PICK_SEARCH:
                    if (on_command && IsWindowEnabled(GetDlgItem(dialog, IDC_PICK_SEARCH))) on_command("scan");
                    return TRUE;
                case IDC_PICK_RECONNECT:
                    if (on_command && IsWindowEnabled(GetDlgItem(dialog, IDC_PICK_RECONNECT)))
                        on_command("reconnect");
                    return TRUE;
                case IDC_PICK_BITRATE:
                    if (HIWORD(wp) == CBN_SELENDOK)
                        send_choice(dialog, IDC_PICK_BITRATE, bitrate_choices, ARRAYSIZE(bitrate_choices));
                    return TRUE;
                case IDC_PICK_ANC:
                    if (HIWORD(wp) == CBN_SELENDOK)
                        send_choice(dialog, IDC_PICK_ANC, anc_choices, ARRAYSIZE(anc_choices));
                    return TRUE;
                case IDC_PICK_HIRES:
                case IDC_PICK_GAME: {
                    int id = LOWORD(wp);
                    if (on_command && IsWindowEnabled(GetDlgItem(dialog, id))) {
                        bool on = IsDlgButtonChecked(dialog, id) == BST_CHECKED;
                        on_command(id == IDC_PICK_HIRES ? (on ? "hires off" : "hires on")
                                                        : (on ? "game off" : "game on"));
                    }
                    return TRUE;
                }
                case IDC_PICK_KEYS:
                    if (on_command && IsWindowEnabled(GetDlgItem(dialog, IDC_PICK_KEYS)))
                        on_command(IsDlgButtonChecked(dialog, IDC_PICK_KEYS) == BST_CHECKED ?
                                   "pref volume_keys off" : "pref volume_keys on");
                    return TRUE;
                case IDC_PICK_VOLUME:
                    ShellExecuteW(dialog, L"open", L"ms-settings:apps-volume", NULL, NULL, SW_SHOWNORMAL);
                    return TRUE;
                case IDC_PICK_SETTINGS: {
                    RECT button;
                    GetWindowRect(GetDlgItem(dialog, IDC_PICK_SETTINGS), &button);
                    POINT anchor = { button.left, button.top };
                    show_menu(dialog, &anchor);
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
            InterlockedExchangePointer(&visible_panel, NULL);
            headphone_window = NULL;
            headphone_count = 0;
            if (dlg_bg_brush)   { DeleteObject(dlg_bg_brush);   dlg_bg_brush = NULL; }
            if (dlg_card_brush) { DeleteObject(dlg_card_brush); dlg_card_brush = NULL; }
            if (dlg_title_font) { DeleteObject(dlg_title_font); dlg_title_font = NULL; }
            return TRUE;
    }
    return FALSE;
}

static void open_headphones(bool activate) {
    if (!headphone_window) {
        headphone_window = CreateDialogParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDD_HEADPHONES),
                                               hwnd, headphone_proc, 0);
        if (!headphone_window) return;
        InterlockedExchangePointer(&visible_panel, headphone_window);
        ShowWindow(headphone_window, activate ? SW_SHOW : SW_SHOWNOACTIVATE);
    }
    if (activate) SetForegroundWindow(headphone_window);
}


// ------------------------------------------------------------------ menu
static void add_item(HMENU m, UINT id, const char *text, bool checked, bool enabled) {
    wchar_t w[128];
    to_wide(text, w, 128);
    AppendMenuW(m, MF_STRING | (checked ? MF_CHECKED : 0) | (enabled ? 0 : MF_GRAYED), id, w);
}

static bool             menu_open;
static bool             startup_timer_armed;

static void show_menu(HWND owner, const POINT *anchor) {
    if (menu_open) return;
    menu_open = true;
    tray_status_t s;
    EnterCriticalSection(&lock);
    s = cur;
    LeaveCriticalSection(&lock);

    HMENU m = CreatePopupMenu();
    char line[128];
    if (owner == hwnd) {
        add_item(m, ID_HEADPHONES, "Open LHDC Streamer", false, true);
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    }

    // Bluetooth adapter: those on WinUSB can be used; the others still belong to Windows
    HMENU ra = CreatePopupMenu();
    for (int i = 0; i < s.nradios && i < TRAY_MAX_RADIOS; i++) {
        snprintf(line, sizeof(line), "%s%s  [%s]%s", s.radios[i].name, s.radios[i].builtin ? " (built-in)" : "",
                 s.radios[i].id, s.radios[i].usable ? "" : "  - used by Windows");
        add_item(ra, ID_RADIO_BASE + i, line, s.radios[i].current, s.radios[i].usable && (!s.radios[i].current || s.adapter_timeout));
    }
    if (!s.nradios) add_item(ra, 0, "None found", false, false);
    AppendMenuW(ra, MF_SEPARATOR, 0, NULL);
    add_item(ra, ID_DRIVER_WIZARD, "Driver setup...", false, true);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)ra, L"Bluetooth adapter");

    // Preferences: saved in lhdc_prefs.ini
    HMENU pf = CreatePopupMenu();
    snprintf(line, sizeof(line), "Codec order: %s", s.codecs[0] ? s.codecs : "-");
    add_item(pf, 0, line, false, false);
    add_item(pf, 0, "(only LHDC v5 is implemented so far)", false, false);
    AppendMenuW(pf, MF_SEPARATOR, 0, NULL);
    add_item(pf, ID_PREFER, "Prefer the current headphones", s.preferred, s.adapter_ready && s.device[0]);
    add_item(pf, ID_FORGET, "Forget the current headphones...", false, s.adapter_ready && s.device[0]);
    AppendMenuW(pf, MF_SEPARATOR, 0, NULL);
    add_item(pf, ID_VOL_AUTO, "Volume: inside the buds (best quality, recommended)", s.volume_mode == 0, true);
    add_item(pf, ID_VOL_SOFT, "Volume: lower the audio on the PC (if the above misbehaves)", s.volume_mode == 1, true);
    add_item(pf, ID_VOL_OFF, "Volume: fixed at full (no control, can be loud)", s.volume_mode == 2, true);
    AppendMenuW(pf, MF_SEPARATOR, 0, NULL);
    add_item(pf, ID_VOL_KEYS, "Keyboard volume keys control the buds while connected", s.volume_keys, s.volume_mode != 2);
    add_item(pf, ID_BATT_ICON, "Show the battery percent as the tray icon", s.battery_icon, true);
    add_item(pf, ID_NOTIFY, "Notify when the buds connect", s.notifications, true);
    add_item(pf, ID_PREFS_EDIT, "Edit all preferences...", false, true);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)pf, L"Preferences");

    add_item(m, ID_AUTOSTART, "Start with Windows", s.autostart, s.adapter_ready);
    add_item(m, ID_UPDATE, "Check for updates", false, s.adapter_ready);
    add_item(m, ID_LOG, "Open log", false, true);
    add_item(m, ID_QUIT, "Quit", false, true);

    POINT pt;
    if (anchor) pt = *anchor;
    else GetCursorPos(&pt);
    SetForegroundWindow(owner);
    UINT flags = TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY;
    if (anchor) flags |= TPM_BOTTOMALIGN;
    UINT id = TrackPopupMenu(m, flags, pt.x, pt.y, 0, owner, NULL);
    PostMessage(owner, WM_NULL, 0, 0);
    DestroyMenu(m);
    menu_open = false;

    const char *cmd = NULL;
    char pick[48];
    if (id >= ID_RADIO_BASE && id < ID_RADIO_BASE + TRAY_MAX_RADIOS && (int)(id - ID_RADIO_BASE) < s.nradios) {
        snprintf(pick, sizeof(pick), "adapter %s", s.radios[id - ID_RADIO_BASE].id);
        cmd = pick;
    }
    switch (id) {
        case ID_HEADPHONES:       open_headphones(true); break;
        case ID_DRIVER_WIZARD:    driver_wizard_open(owner, app_icon_large, app_icon_small, on_command); break;
        case ID_PREFER:           cmd = s.preferred ? "prefer off" : "prefer"; break;
        case ID_VOL_AUTO:         cmd = "pref volume auto"; break;
        case ID_VOL_SOFT:         cmd = "pref volume software"; break;
        case ID_VOL_OFF:          cmd = "pref volume off"; break;
        case ID_VOL_KEYS:         cmd = s.volume_keys ? "pref volume_keys off" : "pref volume_keys on"; break;
        case ID_NOTIFY:           cmd = s.notifications ? "pref notifications off" : "pref notifications on"; break;
        case ID_BATT_ICON:        cmd = s.battery_icon ? "pref battery_icon off" : "pref battery_icon on"; break;
        case ID_PREFS_EDIT:       ShellExecuteW(NULL, L"open", L"notepad.exe", L"lhdc_prefs.ini", NULL, SW_SHOWNORMAL); break;
        case ID_UPDATE:           cmd = "update"; break;
        case ID_FORGET:
            if (MessageBoxW(owner, L"Forget these headphones? To use them again, put them in pairing mode and search.",
                            L"LHDC Streamer", MB_OKCANCEL | MB_ICONQUESTION | MB_SETFOREGROUND) == IDOK) cmd = "forget";
            break;
        case ID_AUTOSTART:        cmd = s.autostart ? "autostart off" : "autostart on"; break;
        case ID_LOG:              ShellExecuteW(NULL, L"open", L"run_log.txt", NULL, NULL, SW_SHOWNORMAL); break;
        case ID_QUIT:             cmd = "quit"; break;
        default: break;
    }
    if (cmd && on_command) on_command(cmd);
}

// ------------------------------------------------------------------ volume keys
// A low-level hook sees the keys before other programs' hotkeys (roomfix uses
// RegisterHotKey), so while the buds stream the keys are theirs; otherwise they pass through.
static LRESULT CALLBACK key_hook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        DWORD vk = ((KBDLLHOOKSTRUCT *)lp)->vkCode;
        if (vk == VK_VOLUME_UP || vk == VK_VOLUME_DOWN || vk == VK_VOLUME_MUTE) {
            EnterCriticalSection(&lock);
            bool ours = cur.streaming && cur.volume_keys && cur.volume_mode != 2;
            LeaveCriticalSection(&lock);
            if (ours) {
                if ((wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN) && on_command)
                    on_command(vk == VK_VOLUME_UP ? "vol up" : vk == VK_VOLUME_DOWN ? "vol down" : "vol mute");
                return 1;
            }
        }
    }
    return CallNextHookEx(NULL, code, wp, lp);
}

// Keep the hook completely out of Roomfix's path when Windows owns the keys.
static HHOOK volume_hook;

static void sync_volume_hook(void) {
    EnterCriticalSection(&lock);
    bool wanted = cur.streaming && cur.volume_keys && cur.volume_mode != 2;
    LeaveCriticalSection(&lock);
    if (wanted && !volume_hook) {
        volume_hook = SetWindowsHookExW(WH_KEYBOARD_LL, key_hook, GetModuleHandleW(NULL), 0);
        if (!volume_hook) tray_notify("Volume keys", "Could not capture volume keys. Windows still handles them.");
    } else if (!wanted && volume_hook) {
        UnhookWindowsHookEx(volume_hook);
        volume_hook = NULL;
    }
}

// ------------------------------------------------------------------ window
static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == wm_taskbar_created) { apply(true); return 0; }   // Explorer restarted
    switch (msg) {
        case WM_TRAY:
            switch (LOWORD(lp)) {
                case WM_CONTEXTMENU:      // right click (NOTIFYICON_VERSION_4)
                case WM_RBUTTONUP:        // fallback right click
                    show_menu(h, NULL);
                    break;
                case WM_LBUTTONUP:        // fallback left click
                case NIN_SELECT:          // left click
                case NIN_KEYSELECT:
                    open_headphones(true);
                    break;
                default:
                    break;
            }
            return 0;
        case WM_ARM_STARTUP_CHECK:
            SetTimer(h, 2, (UINT)wp, NULL);
            return 0;
        case WM_TIMER:
            if (wp == 2) {
                KillTimer(h, 2);
                if (on_command) on_command("startup-check");
                return 0;
            }
            if (wp == 1 && startup_timer_armed) {
                KillTimer(h, 1);
                startup_timer_armed = false;
                EnterCriticalSection(&lock);
                bool pending = cur.waiting_for_radio;
                if (pending) {
                    cur.waiting_for_radio = false;
                    cur.adapter_timeout = true;
                    snprintf(cur.status, sizeof(cur.status), "Adapter not responding. Select it again to retry.");
                }
                LeaveCriticalSection(&lock);
                if (pending) {
                    if (on_command) on_command("startup-timeout");
                    apply(false);
                    if (headphone_window) refresh_headphones(headphone_window);
                }
            }
            return 0;
        case WM_REFRESH: {
            EnterCriticalSection(&lock);
            bool waiting = cur.waiting_for_radio;
            LeaveCriticalSection(&lock);
            if (waiting && !startup_timer_armed)
                startup_timer_armed = SetTimer(h, 1, 15000, NULL) != 0;
            else if (!waiting && startup_timer_armed) {
                KillTimer(h, 1);
                startup_timer_armed = false;
            }
            sync_volume_hook();
            apply(false);
            if (headphone_window) refresh_headphones(headphone_window);
            return 0;
        }
        case WM_HEADPHONES:
        case WM_RESTORE_PANEL:
            open_headphones(false);
            if (msg == WM_RESTORE_PANEL && headphone_window) {
                POINT pos = { (LONG)wp, (LONG)lp };
                if (MonitorFromPoint(pos, MONITOR_DEFAULTTONULL))
                    SetWindowPos(headphone_window, NULL, pos.x, pos.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return 0;
        case WM_BALLOON:
            balloon();
            return 0;
        case WM_DESTROY: {
            if (volume_hook) UnhookWindowsHookEx(volume_hook);
            volume_hook = NULL;
            if (headphone_window) DestroyWindow(headphone_window);
            NOTIFYICONDATAW nid;
            memset(&nid, 0, sizeof(nid));
            nid.cbSize = sizeof(nid);
            nid.hWnd = h;
            nid.uID = TRAY_ID;
            Shell_NotifyIconW(NIM_DELETE, &nid);
            PostQuitMessage(0);
            return 0;
        }
        default:
            return DefWindowProcW(h, msg, wp, lp);
    }
}

static void enable_dark_mode(void) {
    HMODULE uxt = LoadLibraryW(L"uxtheme.dll");
    if (!uxt) return;
    typedef int (WINAPI *set_mode_fn)(int);
    typedef void (WINAPI *flush_fn)(void);
    set_mode_fn set_mode = (set_mode_fn)(void *)GetProcAddress(uxt, MAKEINTRESOURCEA(135)); // SetPreferredAppMode
    flush_fn flush = (flush_fn)(void *)GetProcAddress(uxt, MAKEINTRESOURCEA(136));         // FlushMenuThemes
    if (set_mode) set_mode(1); // AllowDark (follows Windows dark/light theme)
    if (flush) flush();
}

static DWORD WINAPI tray_thread(LPVOID arg) {
    HANDLE ready = (HANDLE)arg;
    enable_dark_mode();
    icons[0] = load_tray_icon(IDI_TRAY_IDLE);
    icons[1] = load_tray_icon(IDI_TRAY_CONNECTED);
    icons[2] = load_tray_icon(IDI_TRAY_STREAMING);
    app_icon_large = (HICON)LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP),
                                       IMAGE_ICON, 64, 64, LR_DEFAULTCOLOR);
    app_icon_small = (HICON)LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP),
                                       IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
    wm_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hIcon = app_icon_large;
    wc.lpszClassName = L"lhdc_streamer_tray";
    RegisterClassW(&wc);
    hwnd = CreateWindowW(wc.lpszClassName, L"LHDC Streamer", 0, 0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    apply(true);
    SetEvent(ready);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (driver_wizard_handle_message(&m)) continue;
        if (headphone_window && IsDialogMessageW(headphone_window, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}

// ------------------------------------------------------------------ startup glass splash logo
static DWORD WINAPI splash_thread(LPVOID arg) {
    (void)arg;
    HMODULE mod = GetModuleHandleW(NULL);
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(IDR_SPLASH_CARD), MAKEINTRESOURCEW(10));
    if (!res) return 0;
    HGLOBAL glob = LoadResource(mod, res);
    if (!glob) return 0;
    const uint8_t *data = (const uint8_t *)LockResource(glob);
    DWORD sz = SizeofResource(mod, res);
    if (!data || sz < 8) return 0;

    uint32_t w = 0, h = 0;
    memcpy(&w, data, 4);
    memcpy(&h, data + 4, 4);
    if (w == 0 || h == 0 || sz < 8 + (DWORD)(w * h * 4)) return 0;

    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = mod;
    wc.lpszClassName = L"lhdc_streamer_splash";
    RegisterClassW(&wc);

    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int base_x = wa.left + ((wa.right - wa.left) - (int)w) / 2;
    int base_y = wa.bottom - (int)h - 72;
    if (base_y < wa.top + 40) base_y = wa.top + ((wa.bottom - wa.top) - (int)h) / 2;

    HWND sh = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        wc.lpszClassName, L"LHDC Streamer", WS_POPUP,
        base_x, base_y, (int)w, (int)h, NULL, NULL, mod, NULL);
    if (!sh) return 0;

    HDC screen = GetDC(NULL);
    HDC memdc = CreateCompatibleDC(screen);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = (LONG)w;
    bi.bmiHeader.biHeight = -(LONG)h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP dib = CreateDIBSection(memdc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ old = SelectObject(memdc, dib);
    memcpy(bits, data + 8, (size_t)w * h * 4);

    ShowWindow(sh, SW_SHOWNOACTIVATE);

    SIZE size = { (LONG)w, (LONG)h };
    POINT pt_src = { 0, 0 };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 0, AC_SRC_ALPHA };

    const DWORD t_in = 320, t_hold = 1400, t_out = 420;
    const DWORD t_total = t_in + t_hold + t_out;
    DWORD t0 = GetTickCount();

    for (;;) {
        DWORD dt = GetTickCount() - t0;
        if (dt >= t_total) break;

        float alpha = 1.0f;
        int dy = 0;
        if (dt < t_in) {
            float t = (float)dt / (float)t_in;
            float ease = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
            alpha = ease;
            dy = (int)((1.0f - ease) * 14.0f + 0.5f);
        } else if (dt > t_in + t_hold) {
            float t = (float)(dt - t_in - t_hold) / (float)t_out;
            float ease = t * t;
            alpha = 1.0f - ease;
            dy = (int)(ease * 8.0f + 0.5f);
        }

        bf.SourceConstantAlpha = (BYTE)(clampf_01(alpha) * 255.0f + 0.5f);
        POINT pt_dst = { base_x, base_y + dy };
        UpdateLayeredWindow(sh, screen, &pt_dst, &size, memdc, &pt_src, 0, &bf, ULW_ALPHA);

        MSG m;
        while (PeekMessageW(&m, sh, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        Sleep(16);
    }

    SelectObject(memdc, old);
    DeleteObject(dib);
    DeleteDC(memdc);
    ReleaseDC(NULL, screen);
    DestroyWindow(sh);
    return 0;
}

void tray_show_splash(void) {
    HANDLE th = CreateThread(NULL, 0, splash_thread, NULL, 0, NULL);
    if (th) CloseHandle(th);
}

// ------------------------------------------------------------------ API
void tray_start(void (*command)(const char *cmd)) {
    InitializeCriticalSection(&lock);
    for (int i = 0; i < 3; i++) cur.batt[i] = -1;
    cur.anc = cur.hires = cur.game = -1;
    on_command = command;
    HANDLE ready = CreateEvent(NULL, TRUE, FALSE, NULL);
    CreateThread(NULL, 0, tray_thread, ready, 0, NULL);
    WaitForSingleObject(ready, 5000);
    CloseHandle(ready);
}

void tray_update(const tray_status_t *s) {
    if (!hwnd) return;
    bool changed;
    char warn[96] = "";
    EnterCriticalSection(&lock);
    cur = *s;
    changed = !have_shown || memcmp(&cur, &shown, sizeof(cur)) != 0;
    shown = cur;
    have_shown = true;
    for (int i = 0; i < 2; i++) {
        if (s->batt[i] >= 0 && s->batt[i] <= LOW_BATTERY && !s->charging[i] && !low_warned[i]) {
            low_warned[i] = true;
            snprintf(warn, sizeof(warn), "%s bud at %d%%.", i == 0 ? "Left" : "Right", s->batt[i]);
        }
        if (s->batt[i] > LOW_BATTERY + 5 || s->charging[i]) low_warned[i] = false;
    }
    LeaveCriticalSection(&lock);
    if (changed) PostMessage(hwnd, WM_REFRESH, 0, 0);
    if (warn[0]) tray_notify("Buds battery low", warn);
}

void tray_restore_panel(POINT position) {
    if (hwnd) PostMessage(hwnd, WM_RESTORE_PANEL, (WPARAM)position.x, position.y);
}

void tray_check_startup_after(unsigned milliseconds) {
    if (hwnd) PostMessage(hwnd, WM_ARM_STARTUP_CHECK, milliseconds, 0);
}

void tray_show_headphones(void) {
    if (hwnd) PostMessage(hwnd, WM_HEADPHONES, 0, 0);
}

void tray_notify(const char *title, const char *text) {
    if (!hwnd) return;
    EnterCriticalSection(&lock);
    to_wide(title, balloon_title, ARRAYSIZE(balloon_title));
    to_wide(text, balloon_text, ARRAYSIZE(balloon_text));
    LeaveCriticalSection(&lock);
    PostMessage(hwnd, WM_BALLOON, 0, 0);
}

void tray_stop(void) {
    if (hwnd) SendMessage(hwnd, WM_CLOSE, 0, 0);   // removes the icon
}

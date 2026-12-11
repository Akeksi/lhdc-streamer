// "Check for updates": compares APP_VERSION with the latest GitHub release.
// The repository is private, so the anonymous GitHub API answers 404. In that case the
// check asks the GitHub CLI (`gh`, signed in as the owner) instead. If neither works it
// opens the releases page in the browser. Nothing is downloaded or installed here.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <shellapi.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "update.h"

#define REPO          "Akeksi/lhdc-streamer"
#define RELEASES_URL  "https://github.com/" REPO "/releases"

static const char *cur_version;
static void (*report)(const char *title, const char *text, const char *url);
static volatile LONG running;
static bool quiet_run;

// ---------------------------------------------------------------- fetch
static bool fetch_api(char *buf, int len) {
    bool ok = false;
    HINTERNET s = WinHttpOpen(L"lhdc_streamer-update-check", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return false;
    WinHttpSetTimeouts(s, 5000, 5000, 5000, 10000);
    HINTERNET c = WinHttpConnect(s, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", L"/repos/Akeksi/lhdc-streamer/releases/latest", NULL,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : NULL;
    if (r && WinHttpSendRequest(r, L"Accept: application/vnd.github+json\r\n", (DWORD)-1L, NULL, 0, 0, 0) &&
        WinHttpReceiveResponse(r, NULL)) {
        DWORD code = 0, sz = sizeof(code);
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &code, &sz, NULL);
        if (code == 200) {
            int n = 0;
            DWORD got = 0;
            while (n < len - 1 && WinHttpReadData(r, buf + n, (DWORD)(len - 1 - n), &got) && got > 0) n += (int)got;
            buf[n] = 0;
            ok = n > 0;
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return ok;
}

// The GitHub CLI, if installed and signed in (it can see the private repository).
static bool fetch_gh(char *buf, int len) {
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi;
    char cmd[] = "gh api repos/" REPO "/releases/latest";
    bool started = CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    if (!started) { CloseHandle(rd); return false; }
    int n = 0;
    DWORD got = 0;
    while (n < len - 1 && ReadFile(rd, buf + n, (DWORD)(len - 1 - n), &got, NULL) && got > 0) n += (int)got;
    buf[n] = 0;
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, 15000);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return exit_code == 0 && strstr(buf, "\"tag_name\"") != NULL;
}

// ---------------------------------------------------------------- parse / compare
static bool json_string(const char *json, const char *key, char *out, int len) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p = strchr(p + strlen(pat), ':');
    if (!p) return false;
    p = strchr(p, '"');
    if (!p) return false;
    p++;
    int n = 0;
    while (*p && *p != '"' && n < len - 1) out[n++] = *p++;
    out[n] = 0;
    return n > 0;
}

static void parse_version(const char *v, int out[3]) {
    out[0] = out[1] = out[2] = 0;
    while (*v && (*v < '0' || *v > '9')) v++;   // "v0.6.0" -> "0.6.0"
    sscanf(v, "%d.%d.%d", &out[0], &out[1], &out[2]);
}

static int compare_versions(const char *a, const char *b) {
    int x[3], y[3];
    parse_version(a, x);
    parse_version(b, y);
    for (int i = 0; i < 3; i++) if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

// ---------------------------------------------------------------- worker
static DWORD WINAPI worker(LPVOID arg) {
    (void)arg;
    static char json[65536];
    char tag[64] = "", url[256] = RELEASES_URL;
    bool got = fetch_api(json, sizeof(json)) || fetch_gh(json, sizeof(json));
    if (got && json_string(json, "tag_name", tag, sizeof(tag))) {
        json_string(json, "html_url", url, sizeof(url));
        char text[200];
        if (compare_versions(cur_version, tag) < 0) {
            snprintf(text, sizeof(text), "Version %s is available (you have %s). Opening the release page.", tag, cur_version);
            report("Update available", text, url);
        } else if (!quiet_run) {
            snprintf(text, sizeof(text), "You have the latest version (%s).", cur_version);
            report("No updates", text, NULL);
        }
    } else if (!quiet_run) {
        report("Check for updates", "Could not read the latest release; opening the releases page.", RELEASES_URL);
    }
    InterlockedExchange(&running, 0);
    return 0;
}

void update_check(const char *current_version, bool quiet,
                  void (*result)(const char *title, const char *text, const char *url)) {
    if (InterlockedExchange(&running, 1)) return;
    cur_version = current_version;
    report = result;
    quiet_run = quiet;
    HANDLE t = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    if (t) CloseHandle(t);
    else InterlockedExchange(&running, 0);
}

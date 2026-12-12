// Bluetooth adapter discovery and pre-initialisation (see usb_radio.h).

#include <windows.h>
#include <objbase.h>
#include <setupapi.h>
#include <urlmon.h>
#include <wininet.h>
#include <winusb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mtk_fw.h"
#include "intel_fw.h"
#include "usb_radio.h"

#define FIRMWARE_BASE "https://gitlab.com/kernel-firmware/linux-firmware/-/raw/main/"

// ---------------------------------------------------------------- discovery
static bool contains_ci(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    for (; *hay; hay++) if (_strnicmp(hay, needle, n) == 0) return true;
    return false;
}

static bool multi_sz_contains(const char *m, const char *needle) {
    for (; *m; m += strlen(m) + 1) if (contains_ci(m, needle)) return true;
    return false;
}

static void get_prop(HDEVINFO set, SP_DEVINFO_DATA *dev, DWORD prop, char *out, DWORD len) {
    memset(out, 0, len);
    SetupDiGetDeviceRegistryPropertyA(set, dev, prop, NULL, (BYTE *)out, len - 2, NULL);
}

// The interface path of a WinUSB device: its driver INF (Zadig's) registered an interface GUID.
static bool winusb_path(HDEVINFO set, SP_DEVINFO_DATA *dev, const char *instance, char *out, size_t len) {
    HKEY key = SetupDiOpenDevRegKey(set, dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
    if (key == INVALID_HANDLE_VALUE) return false;
    char guid_text[128] = "";
    DWORD size = sizeof(guid_text) - 2, type = 0;
    LONG r = RegQueryValueExA(key, "DeviceInterfaceGUIDs", NULL, &type, (BYTE *)guid_text, &size);
    if (r != ERROR_SUCCESS) {
        size = sizeof(guid_text) - 2;
        r = RegQueryValueExA(key, "DeviceInterfaceGUID", NULL, &type, (BYTE *)guid_text, &size);
    }
    RegCloseKey(key);
    if (r != ERROR_SUCCESS) return false;

    wchar_t wide[128];
    GUID guid;
    MultiByteToWideChar(CP_ACP, 0, guid_text, -1, wide, 128);
    if (CLSIDFromString(wide, &guid) != S_OK) return false;

    HDEVINFO ifs = SetupDiGetClassDevsA(&guid, instance, NULL, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    if (ifs == INVALID_HANDLE_VALUE) return false;
    SP_DEVICE_INTERFACE_DATA ifd;
    ifd.cbSize = sizeof(ifd);
    bool ok = false;
    if (SetupDiEnumDeviceInterfaces(ifs, NULL, &guid, 0, &ifd)) {
        union { SP_DEVICE_INTERFACE_DETAIL_DATA_A d; char raw[600]; } detail;
        detail.d.cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        if (SetupDiGetDeviceInterfaceDetailA(ifs, &ifd, &detail.d, sizeof(detail), NULL, NULL)) {
            snprintf(out, len, "%s", detail.d.DevicePath);
            ok = true;
        }
    }
    SetupDiDestroyDeviceInfoList(ifs);
    return ok;
}

static int rank(const usb_radio_t *r) { return (r->winusb ? 0 : 2) + (r->composite ? 1 : 0); }

static int list_radios(usb_radio_t *out, int max, bool include_unusable) {
    HDEVINFO set = SetupDiGetClassDevsA(NULL, "USB", NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    SP_DEVINFO_DATA dev;
    dev.cbSize = sizeof(dev);
    for (DWORD i = 0; n < max && SetupDiEnumDeviceInfo(set, i, &dev); i++) {
        char instance[256], compat[1024], service[64], name[96];
        if (!SetupDiGetDeviceInstanceIdA(set, &dev, instance, sizeof(instance), NULL)) continue;
        get_prop(set, &dev, SPDRP_COMPATIBLEIDS, compat, sizeof(compat));
        if (!multi_sz_contains(compat, "Class_E0&SubClass_01&Prot_01")) continue;
        get_prop(set, &dev, SPDRP_SERVICE, service, sizeof(service));
        bool winusb = _stricmp(service, "WinUSB") == 0;
        if (!winusb && _stricmp(service, "BTHUSB") != 0) continue;
        const char *mi = strstr(instance, "&MI_");
        if (mi && strncmp(mi, "&MI_00", 6) != 0) continue;     // only the HCI interface
        const char *v = strstr(instance, "VID_"), *p = strstr(instance, "PID_");
        if (!v || !p) continue;

        usb_radio_t *r = &out[n];
        memset(r, 0, sizeof(*r));
        r->vid = (uint16_t)strtoul(v + 4, NULL, 16);
        r->pid = (uint16_t)strtoul(p + 4, NULL, 16);
        r->winusb = winusb;
        r->composite = mi != NULL;
        get_prop(set, &dev, SPDRP_FRIENDLYNAME, name, sizeof(name));
        if (!name[0]) get_prop(set, &dev, SPDRP_DEVICEDESC, name, sizeof(name));
        snprintf(r->name, sizeof(r->name), "%s", name[0] ? name : "Bluetooth adapter");
        snprintf(r->instance, sizeof(r->instance), "%s", instance);
        if (winusb && !winusb_path(set, &dev, instance, r->path, sizeof(r->path)) && !include_unusable)
            continue;
        n++;
    }
    SetupDiDestroyDeviceInfoList(set);

    for (int i = 1; i < n; i++) {                              // stable sort by rank
        usb_radio_t k = out[i];
        int j = i - 1;
        while (j >= 0 && rank(&out[j]) > rank(&k)) { out[j + 1] = out[j]; j--; }
        out[j + 1] = k;
    }
    return n;
}

int usb_radio_list(usb_radio_t *out, int max) {
    return list_radios(out, max, false);
}

int usb_radio_list_for_setup(usb_radio_t *out, int max) {
    return list_radios(out, max, true);
}

int usb_radio_pick(const usb_radio_t *list, int n, const char *wanted) {
    if (wanted && wanted[0]) {
        unsigned v = 0, p = 0;
        if (sscanf(wanted, "%x:%x", &v, &p) == 2)
            for (int i = 0; i < n; i++)
                if (list[i].winusb && list[i].vid == v && list[i].pid == p) return i;
        printf("The chosen Bluetooth adapter %s is not available; using another one if there is one.\n", wanted);
    }
    for (int i = 0; i < n; i++) if (list[i].winusb) return i;
    return -1;
}

void usb_radio_print(const usb_radio_t *list, int n, int chosen) {
    if (!n) { printf("No USB Bluetooth adapters found.\n"); return; }
    printf("Bluetooth adapters:\n");
    for (int i = 0; i < n; i++)
        printf("  %s %04x:%04x  %s%s  %s\n", i == chosen ? "*" : " ", list[i].vid, list[i].pid, list[i].name,
               list[i].composite ? " (built-in)" : "",
               list[i].winusb ? "[usable: WinUSB]" : "[used by Windows; switch to WinUSB with Zadig to use it]");
}

// ---------------------------------------------------------------- WinUSB helpers
typedef struct { HANDLE file; WINUSB_INTERFACE_HANDLE usb; } radio_handle_t;

static bool radio_open(radio_handle_t *h, const char *path) {
    h->file = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, NULL);
    if (h->file == INVALID_HANDLE_VALUE) return false;
    if (!WinUsb_Initialize(h->file, &h->usb)) { CloseHandle(h->file); return false; }
    ULONG timeout = 1000;
    WinUsb_SetPipePolicy(h->usb, 0x00, PIPE_TRANSFER_TIMEOUT, sizeof(timeout), &timeout);
    WinUsb_SetPipePolicy(h->usb, 0x81, PIPE_TRANSFER_TIMEOUT, sizeof(timeout), &timeout);
    return true;
}

static void radio_close(radio_handle_t *h) {
    WinUsb_Free(h->usb);
    CloseHandle(h->file);
}

static int control(radio_handle_t *h, uint8_t type, uint8_t request, uint16_t value, uint16_t index,
                   uint8_t *data, uint16_t len) {
    WINUSB_SETUP_PACKET s = { type, request, value, index, len };
    OVERLAPPED ov = {0};
    ov.hEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) return -1;
    ULONG got = 0;
    BOOL ok = WinUsb_ControlTransfer(h->usb, s, data, len, &got, &ov);
    if (!ok && GetLastError() == ERROR_IO_PENDING) ok = WinUsb_GetOverlappedResult(h->usb, &ov, &got, TRUE);
    CloseHandle(ov.hEvent);
    return ok ? (int)got : -1;
}

static bool usb_ctrl_out(void *ctx, uint8_t type, uint8_t request, uint16_t value, uint16_t index,
                         const uint8_t *data, uint16_t len) {
    uint8_t copy[300];
    if (len > sizeof(copy)) return false;
    memcpy(copy, data, len);
    return control((radio_handle_t *)ctx, type, request, value, index, copy, len) == len;
}

static int usb_ctrl_in(void *ctx, uint8_t type, uint8_t request, uint16_t value, uint16_t index,
                       uint8_t *data, uint16_t len) {
    return control((radio_handle_t *)ctx, type, request, value, index, data, len);
}

static void usb_delay(int ms) { Sleep((DWORD)ms); }

// Send an HCI command by control transfer and read its Command Complete on the interrupt pipe.
static int read_hci_command_complete(radio_handle_t *h, uint16_t opcode, const uint8_t *cmd,
                                     uint16_t cmd_len, uint8_t *evt, ULONG evt_len) {
    uint8_t data[4];
    if (cmd_len > sizeof(data)) return -1;
    memcpy(data, cmd, cmd_len);
    if (control(h, 0x20, 0x00, 0, 0, data, cmd_len) != cmd_len) return -1;
    for (int tries = 0; tries < 4; tries++) {
        OVERLAPPED ov = {0};
        ov.hEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
        if (!ov.hEvent) return -1;
        ULONG got = 0;
        BOOL ok = WinUsb_ReadPipe(h->usb, 0x81, evt, evt_len, &got, &ov);
        if (!ok && GetLastError() == ERROR_IO_PENDING)
            ok = WinUsb_GetOverlappedResult(h->usb, &ov, &got, TRUE);
        CloseHandle(ov.hEvent);
        if (!ok) return -1;
        if (got >= 6 && evt[0] == 0x0E && evt[3] == (opcode & 0xFF) && evt[4] == (opcode >> 8)) {
            unsigned declared = 2u + evt[1];
            if (declared < 6 || declared > got) return -1;
            return (int)declared;
        }
    }
    return -1;
}

typedef struct {
    UCHAR address;
    OVERLAPPED operation;
    bool pending;
    ULONG used;
    uint8_t bytes[4096];
} intel_input_t;

typedef struct {
    radio_handle_t *radio;
    UCHAR bulk_out;
    intel_input_t inputs[2];  // interrupt IN and bootloader bulk IN
} intel_transport_t;

static bool intel_transport_init(intel_transport_t *transport, radio_handle_t *radio) {
    transport->radio = radio;
    USB_INTERFACE_DESCRIPTOR descriptor;
    if (!WinUsb_QueryInterfaceSettings(radio->usb, 0, &descriptor)) return false;
    for (UCHAR i = 0; i < descriptor.bNumEndpoints; i++) {
        WINUSB_PIPE_INFORMATION pipe;
        if (!WinUsb_QueryPipe(radio->usb, 0, i, &pipe)) continue;
        if ((pipe.PipeId & 0x80) && pipe.PipeType == UsbdPipeTypeInterrupt)
            transport->inputs[0].address = pipe.PipeId;
        if ((pipe.PipeId & 0x80) && pipe.PipeType == UsbdPipeTypeBulk)
            transport->inputs[1].address = pipe.PipeId;
        if (!(pipe.PipeId & 0x80) && pipe.PipeType == UsbdPipeTypeBulk)
            transport->bulk_out = pipe.PipeId;
    }
    if (!transport->inputs[0].address) return false;
    ULONG read_timeout = 0;  // receive() enforces its own deadline across both pipes
    for (int i = 0; i < 2; i++) {
        intel_input_t *input = &transport->inputs[i];
        if (!input->address) continue;
        input->operation.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!input->operation.hEvent) return false;
        WinUsb_SetPipePolicy(radio->usb, input->address, PIPE_TRANSFER_TIMEOUT,
                             sizeof(read_timeout), &read_timeout);
    }
    return true;
}

static void intel_transport_close(intel_transport_t *transport) {
    for (int i = 0; i < 2; i++) {
        intel_input_t *input = &transport->inputs[i];
        if (!input->operation.hEvent) continue;
        if (input->pending) {
            ULONG discarded;
            CancelIoEx(transport->radio->file, &input->operation);
            WinUsb_GetOverlappedResult(transport->radio->usb, &input->operation, &discarded, TRUE);
        }
        CloseHandle(input->operation.hEvent);
    }
}

static bool intel_send(void *ctx, bool bulk, const uint8_t *command, uint16_t len) {
    intel_transport_t *transport = ctx;
    radio_handle_t *radio = transport->radio;
    if (!bulk) return usb_ctrl_out(radio, 0x20, 0, 0, 0, command, len);
    if (!transport->bulk_out) return false;

    uint8_t copy[258];
    if (len > sizeof(copy)) return false;
    memcpy(copy, command, len);
    OVERLAPPED operation = {0};
    operation.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!operation.hEvent) return false;
    ULONG sent = 0;
    BOOL ok = WinUsb_WritePipe(radio->usb, transport->bulk_out, copy, len, &sent, &operation);
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(operation.hEvent, 2000) != WAIT_OBJECT_0)
            CancelIoEx(radio->file, &operation);
        ok = WinUsb_GetOverlappedResult(radio->usb, &operation, &sent, TRUE);
    }
    CloseHandle(operation.hEvent);
    return ok && sent == len;
}

static bool has_hci_event(const intel_input_t *input) {
    return input->used >= 2 && input->used >= 2u + input->bytes[1];
}

static bool start_intel_read(intel_transport_t *transport, intel_input_t *input) {
    ULONG bytes = 0;
    HANDLE event = input->operation.hEvent;
    ResetEvent(event);
    input->operation = (OVERLAPPED){ .hEvent = event };
    if (WinUsb_ReadPipe(transport->radio->usb, input->address, input->bytes + input->used,
                       sizeof(input->bytes) - input->used, &bytes, &input->operation)) {
        input->used += bytes;
        return bytes != 0;
    }
    if (GetLastError() != ERROR_IO_PENDING) return false;
    input->pending = true;
    return true;
}

static int intel_receive(void *ctx, bool bootloader, uint8_t *event, uint16_t capacity, uint32_t timeout_ms) {
    intel_transport_t *transport = ctx;
    ULONGLONG deadline = GetTickCount64() + timeout_ms;
    int count = bootloader ? 2 : 1;
    while (GetTickCount64() < deadline) {
        HANDLE events[2];
        intel_input_t *waiting[2];
        DWORD pending = 0;
        for (int i = 0; i < count; i++) {
            intel_input_t *input = &transport->inputs[i];
            if (!input->address) continue;
            while (!input->pending && !has_hci_event(input) && GetTickCount64() < deadline)
                if (!start_intel_read(transport, input)) break;
            if (has_hci_event(input)) {
                ULONG size = 2u + input->bytes[1];
                if (size > capacity) return -1;
                memcpy(event, input->bytes, size);
                input->used -= size;
                memmove(input->bytes, input->bytes + size, input->used);
                return (int)size;
            }
            if (input->pending) {
                waiting[pending] = input;
                events[pending++] = input->operation.hEvent;
            }
        }
        if (!pending) return -1;
        ULONGLONG now = GetTickCount64();
        DWORD result = WaitForMultipleObjects(pending, events, FALSE, now < deadline ? (DWORD)(deadline - now) : 0);
        if (result >= WAIT_OBJECT_0 + pending) return -1;
        intel_input_t *input = waiting[result - WAIT_OBJECT_0];
        ULONG bytes;
        input->pending = false;
        if (WinUsb_GetOverlappedResult(transport->radio->usb, &input->operation, &bytes, FALSE))
            input->used += bytes;
        else
            input->used = 0;
    }
    return -1;
}

static bool read_local_version(radio_handle_t *h, uint16_t *hci_rev, uint16_t *manufacturer, uint16_t *lmp_sub) {
    const uint8_t cmd[] = { 0x01, 0x10, 0x00 };
    uint8_t evt[64];
    if (read_hci_command_complete(h, 0x1001, cmd, sizeof(cmd), evt, sizeof(evt)) < 14 || evt[5] != 0)
        return false;
    *hci_rev = (uint16_t)(evt[7] | (evt[8] << 8));
    *manufacturer = (uint16_t)(evt[10] | (evt[11] << 8));
    *lmp_sub = (uint16_t)(evt[12] | (evt[13] << 8));
    return true;
}

static void exe_dir(char *out, size_t len);
static uint8_t *read_file(const char *path, size_t *len);

static uint8_t *intel_fetch_file(const char *repo_path, const intel_ver_t *version, size_t *len) {
    const char *name = strrchr(repo_path, '/');
    name = name ? name + 1 : repo_path;
    char dir[MAX_PATH], path[MAX_PATH + 128], part[MAX_PATH + 140], url[300];
    exe_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s\\intel", dir);
    CreateDirectoryA(path, NULL);
    snprintf(path, sizeof(path), "%s\\intel\\%s", dir, name);

    uint8_t *buf = read_file(path, len);
    if (buf && (version ? intel_fw_valid(version, buf, *len) : intel_ddc_valid(buf, *len))) return buf;
    free(buf);

    snprintf(url, sizeof(url), FIRMWARE_BASE "%s", repo_path);
    printf("Intel firmware missing: %s\n", name);
    if (version) {
        char msg[600];
        snprintf(msg, sizeof(msg),
                 "This Intel Bluetooth adapter needs firmware that is not in the \"intel\" folder:\n\n  %s\n\n"
                 "Download it now from the Linux firmware collection (gitlab.com/kernel-firmware, under 1 MB)?\n\n"
                 "Without it the adapter cannot start from a cold boot.", name);
        if (MessageBoxA(NULL, msg, "LHDC Streamer: Intel firmware",
                        MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND | MB_TOPMOST) != IDYES) {
            printf("Not downloading.\n");
            return NULL;
        }
    }
    snprintf(part, sizeof(part), "%s.part", path);
    printf("  downloading %s\n", url);
    DeleteUrlCacheEntryA(url);
    if (URLDownloadToFileA(NULL, url, part, 0, NULL) != S_OK) {
        printf("  download failed.\n");
        DeleteFileA(part);
        return NULL;
    }
    buf = read_file(part, len);
    if (!buf || !(version ? intel_fw_valid(version, buf, *len) : intel_ddc_valid(buf, *len))) {
        printf("  the downloaded file is not valid Intel firmware; not using it.\n");
        free(buf);
        DeleteFileA(part);
        return NULL;
    }
    if (!MoveFileExA(part, path, MOVEFILE_REPLACE_EXISTING)) {
        printf("  could not save %s (error %lu).\n", name, GetLastError());
        DeleteFileA(part);
    }
    return buf;
}

static bool intel_prepare(const usb_radio_t *r, intel_transport_t *transport, bool probe_only) {
    intel_usb_t u = { transport, intel_send, intel_receive };
    intel_ver_t v;
    if (!intel_read_version(&u, &v)) {
        printf("Intel %04x:%04x: could not read Intel firmware version.\n", r->vid, r->pid);
        return false;
    }
    if (v.is_tlv) {
        printf("Intel %04x:%04x: CNVi_TOP %08x, CNVr_TOP %08x, CNVi_BT %08x, image 0x%02x.\n",
               r->vid, r->pid, (unsigned)v.cnvi_top, (unsigned)v.cnvr_top, (unsigned)v.cnvi_bt, v.img_type);
    } else {
        printf("Intel %04x:%04x: legacy platform 0x%02x, hw %u.%u, fw 0x%02x.%u.\n",
               r->vid, r->pid, v.hw_platform, v.hw_variant, v.hw_revision, v.fw_variant, v.fw_revision);
    }
    if (v.operational) {
        printf("Intel operational firmware is already running.\n");
        return true;
    }
    if (!v.bootloader) {
        printf("Intel %04x:%04x: unexpected firmware state.\n", r->vid, r->pid);
        return false;
    }

    if (probe_only) {
        printf("Intel controller is in the bootloader. Start the streamer to try loading firmware.\n");
        return false;
    }
    if (!transport->bulk_out || !intel_read_boot_params(&u, &v)) {
        printf("Intel: could not prepare the USB firmware transport.\n");
        return false;
    }

    char sfi_repo[128], ddc_repo[128];
    if (!intel_fw_paths(&v, sfi_repo, sizeof(sfi_repo), ddc_repo, sizeof(ddc_repo))) {
        printf("Intel %04x:%04x: no known firmware mapping for this revision.\n", r->vid, r->pid);
        return false;
    }
    printf("Intel cold-start bootloader detected; firmware file: %s\n", sfi_repo);
    size_t fw_len = 0;
    uint8_t *fw = intel_fetch_file(sfi_repo, &v, &fw_len);
    if (!fw) return false;

    bool ok = intel_load(&u, &v, fw, fw_len);
    free(fw);
    if (!ok) return false;

    if (ddc_repo[0]) {
        size_t ddc_len = 0;
        uint8_t *ddc = intel_fetch_file(ddc_repo, NULL, &ddc_len);
        if (ddc) {
            if (!intel_apply_ddc(&u, ddc, ddc_len))
                printf("Intel: could not apply the optional DDC configuration.\n");
            free(ddc);
        }
    }
    return true;
}

static bool open_intel(const usb_radio_t *r, bool probe_only) {
    radio_handle_t h;
    if (r->vid != 0x8087 || !r->winusb) return false;
    if (!radio_open(&h, r->path)) {
        printf("Could not open the Intel adapter (error %lu).\n", GetLastError());
        return false;
    }
    intel_transport_t transport = {0};
    bool ready = intel_transport_init(&transport, &h);
    if (!ready) printf("Intel: could not initialize USB event endpoints.\n");
    bool operational = ready && intel_prepare(r, &transport, probe_only);
    intel_transport_close(&transport);
    radio_close(&h);
    return operational;
}

bool usb_radio_probe_intel(const usb_radio_t *r) {
    return open_intel(r, true);
}

// ---------------------------------------------------------------- MediaTek firmware file
static void exe_dir(char *out, size_t len) {
    GetModuleFileNameA(NULL, out, (DWORD)len);
    char *slash = strrchr(out, '\\');
    if (slash) *slash = 0;
}

static uint8_t *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (n > 0 && n < 8 * 1024 * 1024) ? (uint8_t *)malloc((size_t)n) : NULL;
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); buf = NULL; }
    fclose(f);
    if (buf) *len = (size_t)n;
    return buf;
}

// The image for `repo_path`, from the "mediatek" folder, downloading it (after asking) if needed.
static uint8_t *mediatek_firmware(const char *repo_path, bool ask, size_t *len) {
    const char *name = strrchr(repo_path, '/') + 1;
    char dir[MAX_PATH], path[MAX_PATH + 128], part[MAX_PATH + 140], url[300];
    exe_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s\\mediatek", dir);
    CreateDirectoryA(path, NULL);
    snprintf(path, sizeof(path), "%s\\mediatek\\%s", dir, name);

    uint8_t *fw = read_file(path, len);
    if (fw && mtk_fw_valid(fw, *len, NULL)) return fw;
    free(fw);

    snprintf(url, sizeof(url), FIRMWARE_BASE "%s", repo_path);
    printf("MediaTek firmware missing: %s\n", name);
    if (ask) {
        char msg[600];
        snprintf(msg, sizeof(msg),
                 "This MediaTek Bluetooth adapter needs firmware that is not in the \"mediatek\" folder:\n\n  %s\n\n"
                 "Download it now from the Linux firmware collection (gitlab.com/kernel-firmware, under 1 MB)?\n\n"
                 "Without it the adapter will not work.", name);
        if (MessageBoxA(NULL, msg, "LHDC Streamer: adapter firmware",
                        MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND | MB_TOPMOST) != IDYES) {
            printf("Not downloading.\n");
            return NULL;
        }
    }
    snprintf(part, sizeof(part), "%s.part", path);
    printf("  downloading %s\n", url);
    DeleteUrlCacheEntryA(url);
    if (URLDownloadToFileA(NULL, url, part, 0, NULL) != S_OK) {
        printf("  download failed.\n");
        return NULL;
    }
    fw = read_file(part, len);
    if (!fw || !mtk_fw_valid(fw, *len, NULL)) {
        printf("  the downloaded file is not MediaTek firmware; not using it.\n");
        free(fw);
        DeleteFileA(part);
        return NULL;
    }
    MoveFileExA(part, path, MOVEFILE_REPLACE_EXISTING);
    return fw;
}

bool usb_radio_get_mediatek_firmware(uint32_t chip) {
    char repo[128];
    mtk_fw_path(repo, sizeof(repo), chip, chip == 0x7961 ? 1 : 0, 0);
    size_t len = 0;
    uint8_t *fw = mediatek_firmware(repo, false, &len);
    if (!fw) return false;
    uint32_t sections = 0;
    mtk_fw_valid(fw, len, &sections);
    printf("%s: %u bytes, built %.8s, %u section(s).\n", repo, (unsigned)len, (const char *)fw, (unsigned)sections);
    free(fw);
    return true;
}

// ---------------------------------------------------------------- preparation
// USB vendors that ship MediaTek modules (only these are asked the MediaTek question).
static bool may_be_mediatek(const usb_radio_t *r) {
    switch (r->vid) {
        case 0x0e8d: case 0x2c7c: case 0x0489: case 0x13d3: case 0x04ca: case 0x35f5: case 0x3574:
            return true;
        default:
            return contains_ci(r->name, "mediatek");
    }
}

bool usb_radio_prepare(usb_radio_t *r, uint16_t *realtek_chip) {
    *realtek_chip = 0;
    r->mtk_chip = 0;
    radio_handle_t h;
    if (!r->winusb || r->vid == 0x0a12) return true;     // CSR needs nothing
    if (r->vid == 0x8087) return open_intel(r, false);
    if (!radio_open(&h, r->path)) {
        printf("Could not open the adapter to prepare it (error %lu).\n", GetLastError());
        return true;
    }
    mtk_usb_t u = { &h, usb_ctrl_out, usb_ctrl_in, usb_delay };
    uint32_t chip, version, flavor;
    if (may_be_mediatek(r) && mtk_identify(&u, &chip, &version, &flavor)) {
        char repo[128];
        r->mtk_chip = (uint16_t)chip;
        mtk_fw_path(repo, sizeof(repo), chip, version, flavor);
        size_t len = 0;
        uint8_t *fw = mediatek_firmware(repo, true, &len);
        if (fw) {
            if (!mtk_load(&u, chip, fw, len))
                printf("MediaTek: firmware loader did not reply (firmware is likely already loaded; continuing).\n");
            free(fw);
        }
    } else {
        uint16_t hci_rev = 0, manufacturer = 0, lmp_sub = 0;
        if (read_local_version(&h, &hci_rev, &manufacturer, &lmp_sub)) {
            printf("Adapter chip: manufacturer %u, HCI revision 0x%04x, subversion 0x%04x.\n",
                   manufacturer, hci_rev, lmp_sub);
            // RTL8761CU (many "Bluetooth 5.4" sticks) uses its own firmware, not the 8761BU one
            if (lmp_sub == 0x8761 && hci_rev == 0x000e) *realtek_chip = 0xC761;
        }
    }
    radio_close(&h);
    return true;
}

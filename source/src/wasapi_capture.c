// WASAPI loopback capture -> stereo float ring buffer.
// Runs its own thread; the Bluetooth side pulls frames with wasapi_capture_read().

#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <functiondiscoverykeys_devpkey.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "wasapi_capture.h"

// Local GUID definitions (avoid depending on uuid libraries).
static const CLSID LS_CLSID_MMDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E,0x3D,0xC4,0x57,0x92,0x91,0x69,0x2E}};
static const IID   LS_IID_IMMDeviceEnumerator  = {0xA95664D2, 0x9614, 0x4F35, {0xA7,0x46,0xDE,0x8D,0xB6,0x36,0x17,0xE6}};
static const IID   LS_IID_IAudioClient         = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1,0x78,0xC2,0xF5,0x68,0xA7,0x03,0xB2}};
static const IID   LS_IID_IAudioCaptureClient  = {0xC8ADBD64, 0xE71E, 0x48A0, {0xA4,0xDE,0x18,0x5C,0x39,0x5C,0xD3,0x17}};
static const IID   LS_IID_IAudioRenderClient   = {0xF294ACFC, 0x3146, 0x4483, {0xA7,0xBF,0xAD,0xDC,0xA7,0xC2,0x60,0xE2}};
static const IID   LS_IID_ISimpleAudioVolume   = {0x87CE5498, 0x68D6, 0x44E5, {0x92,0x15,0x6D,0xA4,0x7E,0xF8,0x83,0xD8}};
static const IID   LS_IID_IAudioSessionControl = {0xF4B1A599, 0x7266, 0x4319, {0xA8,0xCA,0xE7,0x0A,0xCB,0x11,0xE8,0xCD}};
static const GUID  LS_SUBTYPE_IEEE_FLOAT       = {0x00000003, 0x0000, 0x0010, {0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71}};
static const GUID  LS_SUBTYPE_PCM              = {0x00000001, 0x0000, 0x0010, {0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71}};

// ring buffer: 2 seconds at 192 kHz stereo
#define RING_FRAMES (192000u * 2u)
static float ring[RING_FRAMES * 2];
static uint32_t ring_read, ring_write, ring_count;
static CRITICAL_SECTION ring_lock;

static HANDLE capture_thread;
static HANDLE ready_event;
static volatile LONG stop_requested;
static volatile LONG start_ok;
static volatile LONG capture_lost;

static char  requested_filter[256];
static uint32_t mix_rate;
static uint32_t wanted_rate = 48000;    // Windows converts to this, whatever the device is set to
static char  device_name[256];

// volume of the captured device: read and written only on the capture thread,
// published to other threads under ring_lock
static wasapi_volume_t vol_state;
static volatile LONG   vol_request_pending;
static float           vol_request_scalar = -1.0f;   // < 0: leave the level alone
static volatile LONG   mute_request;      // 0 none, 1 mute, 2 unmute
static float           peak_abs;          // highest |sample| since the last wasapi_peak_and_reset()

typedef enum { FMT_FLOAT32, FMT_INT16, FMT_INT24, FMT_INT32 } sample_fmt_t;

static void ring_push(const float *lr, uint32_t frames) {
    EnterCriticalSection(&ring_lock);
    for (uint32_t i = 0; i < frames; i++) {
        float a = lr[i * 2] < 0 ? -lr[i * 2] : lr[i * 2];
        float b = lr[i * 2 + 1] < 0 ? -lr[i * 2 + 1] : lr[i * 2 + 1];
        if (a > peak_abs) peak_abs = a;
        if (b > peak_abs) peak_abs = b;
        if (ring_count == RING_FRAMES) {          // overflow: drop oldest
            ring_read = (ring_read + 1) % RING_FRAMES;
            ring_count--;
        }
        ring[ring_write * 2]     = lr[i * 2];
        ring[ring_write * 2 + 1] = lr[i * 2 + 1];
        ring_write = (ring_write + 1) % RING_FRAMES;
        ring_count++;
    }
    LeaveCriticalSection(&ring_lock);
}

uint32_t wasapi_capture_available(void) {
    EnterCriticalSection(&ring_lock);
    uint32_t c = ring_count;
    LeaveCriticalSection(&ring_lock);
    return c;
}

uint32_t wasapi_capture_read(float *dst, uint32_t frames) {
    EnterCriticalSection(&ring_lock);
    uint32_t n = frames < ring_count ? frames : ring_count;
    for (uint32_t i = 0; i < n; i++) {
        dst[i * 2]     = ring[ring_read * 2];
        dst[i * 2 + 1] = ring[ring_read * 2 + 1];
        ring_read = (ring_read + 1) % RING_FRAMES;
    }
    ring_count -= n;
    LeaveCriticalSection(&ring_lock);
    return n;
}

uint32_t wasapi_capture_trim(uint32_t keep_frames) {
    EnterCriticalSection(&ring_lock);
    uint32_t dropped = 0;
    if (ring_count > keep_frames) {
        dropped = ring_count - keep_frames;
        ring_read = (ring_read + dropped) % RING_FRAMES;
        ring_count = keep_frames;
    }
    LeaveCriticalSection(&ring_lock);
    return dropped;
}

void wasapi_get_volume(wasapi_volume_t *out) {
    EnterCriticalSection(&ring_lock);
    *out = vol_state;
    LeaveCriticalSection(&ring_lock);
}

void wasapi_request_volume(float scalar) {
    if (scalar < 0.0f) scalar = 0.0f;
    if (scalar > 1.0f) scalar = 1.0f;
    EnterCriticalSection(&ring_lock);
    vol_request_scalar = scalar;
    LeaveCriticalSection(&ring_lock);
    InterlockedExchange(&vol_request_pending, 1);
}

void wasapi_request_mute(bool mute) {
    InterlockedExchange(&mute_request, mute ? 1 : 2);
    InterlockedExchange(&vol_request_pending, 1);
}

float wasapi_peak_and_reset(void) {
    EnterCriticalSection(&ring_lock);
    float p = peak_abs;
    peak_abs = 0.0f;
    LeaveCriticalSection(&ring_lock);
    return p;
}

// The buds' own volume slider.
// We open a silent playback stream on the captured device. Windows then lists this
// program in the Volume Mixer (and the taskbar volume flyout) with its own slider,
// remembers its position between runs, and never touches the device's own volume
// (which roomfix or other apps may use). The slider only scales our silent stream, so
// it changes nothing by itself: we read it and give it to the buds.
typedef struct {
    IAudioClient        *client;
    IAudioRenderClient  *render;
    ISimpleAudioVolume  *vol;
    UINT32               buffer_frames;
} slider_t;

static void slider_open(IMMDevice *dev, slider_t *s) {
    WAVEFORMATEX *wf = NULL;
    memset(s, 0, sizeof(*s));
    if (FAILED(IMMDevice_Activate(dev, &LS_IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&s->client))) goto fail;
    if (FAILED(IAudioClient_GetMixFormat(s->client, &wf))) goto fail;
    if (FAILED(IAudioClient_Initialize(s->client, AUDCLNT_SHAREMODE_SHARED, 0, 2000000, 0, wf, NULL))) goto fail;
    if (FAILED(IAudioClient_GetBufferSize(s->client, &s->buffer_frames))) goto fail;
    if (FAILED(IAudioClient_GetService(s->client, &LS_IID_IAudioRenderClient, (void **)&s->render))) goto fail;
    if (FAILED(IAudioClient_GetService(s->client, &LS_IID_ISimpleAudioVolume, (void **)&s->vol))) goto fail;
    IAudioSessionControl *ctl = NULL;
    if (SUCCEEDED(IAudioClient_GetService(s->client, &LS_IID_IAudioSessionControl, (void **)&ctl))) {
        IAudioSessionControl_SetDisplayName(ctl, L"LHDC buds", NULL);
        wchar_t exe[MAX_PATH + 8];
        if (GetModuleFileNameW(NULL, exe, MAX_PATH)) {
            wcscat(exe, L",0");
            IAudioSessionControl_SetIconPath(ctl, exe, NULL);
        }
        IAudioSessionControl_Release(ctl);
    }
    BYTE *data;
    if (SUCCEEDED(IAudioRenderClient_GetBuffer(s->render, s->buffer_frames, &data)))
        IAudioRenderClient_ReleaseBuffer(s->render, s->buffer_frames, AUDCLNT_BUFFERFLAGS_SILENT);
    if (FAILED(IAudioClient_Start(s->client))) goto fail;
    CoTaskMemFree(wf);
    return;
fail:
    if (wf) CoTaskMemFree(wf);
    if (s->vol) ISimpleAudioVolume_Release(s->vol);
    if (s->render) IAudioRenderClient_Release(s->render);
    if (s->client) IAudioClient_Release(s->client);
    memset(s, 0, sizeof(*s));
}

static void slider_feed(slider_t *s) {          // keep the stream alive with silence
    if (!s->render) return;
    UINT32 pad = 0;
    if (FAILED(IAudioClient_GetCurrentPadding(s->client, &pad))) return;
    UINT32 n = s->buffer_frames - pad;
    BYTE *data;
    if (n > 0 && SUCCEEDED(IAudioRenderClient_GetBuffer(s->render, n, &data)))
        IAudioRenderClient_ReleaseBuffer(s->render, n, AUDCLNT_BUFFERFLAGS_SILENT);
}

static void slider_close(slider_t *s) {
    if (s->client) IAudioClient_Stop(s->client);
    if (s->vol) ISimpleAudioVolume_Release(s->vol);
    if (s->render) IAudioRenderClient_Release(s->render);
    if (s->client) IAudioClient_Release(s->client);
    memset(s, 0, sizeof(*s));
}

// Capture thread: apply a pending volume request, then read the slider.
static void poll_volume(slider_t *s) {
    if (!s->vol) return;
    if (InterlockedExchange(&vol_request_pending, 0)) {
        EnterCriticalSection(&ring_lock);
        float want = vol_request_scalar; vol_request_scalar = -1.0f;
        LeaveCriticalSection(&ring_lock);
        if (want >= 0.0f) ISimpleAudioVolume_SetMasterVolume(s->vol, want, NULL);
        LONG m = InterlockedExchange(&mute_request, 0);
        if (m) ISimpleAudioVolume_SetMute(s->vol, m == 1, NULL);
    }
    wasapi_volume_t v = vol_state;
    BOOL mute = FALSE;
    if (FAILED(ISimpleAudioVolume_GetMasterVolume(s->vol, &v.scalar))) return;
    ISimpleAudioVolume_GetMute(s->vol, &mute);
    v.mute = mute != FALSE;
    v.valid = true;
    EnterCriticalSection(&ring_lock);
    vol_state = v;
    LeaveCriticalSection(&ring_lock);
}

static void wide_to_utf8(const wchar_t *w, char *out, int out_len) {
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, out, out_len, NULL, NULL)) {
        out[0] = 0;
    }
}

static bool get_device_name(IMMDevice *dev, char *out, int out_len) {
    IPropertyStore *props = NULL;
    PROPVARIANT pv;
    out[0] = 0;
    if (FAILED(IMMDevice_OpenPropertyStore(dev, STGM_READ, &props))) return false;
    PropVariantInit(&pv);
    if (SUCCEEDED(IPropertyStore_GetValue(props, &PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR) {
        wide_to_utf8(pv.pwszVal, out, out_len);
    }
    PropVariantClear(&pv);
    IPropertyStore_Release(props);
    return out[0] != 0;
}

static bool contains_nocase(const char *hay, const char *needle) {
    size_t hn = strlen(hay), nn = strlen(needle);
    if (nn == 0) return true;
    for (size_t i = 0; i + nn <= hn; i++) {
        if (_strnicmp(hay + i, needle, nn) == 0) return true;
    }
    return false;
}

void wasapi_list_devices(void) {
    IMMDeviceEnumerator *en = NULL;
    IMMDeviceCollection *col = NULL;
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool need_uninit = SUCCEEDED(hr);
    if (FAILED(CoCreateInstance(&LS_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &LS_IID_IMMDeviceEnumerator, (void **)&en))) {
        printf("Could not create audio device enumerator\n");
        goto done;
    }
    if (FAILED(IMMDeviceEnumerator_EnumAudioEndpoints(en, eRender, DEVICE_STATE_ACTIVE, &col))) goto done;
    UINT n = 0;
    IMMDeviceCollection_GetCount(col, &n);
    printf("Playback devices you can capture from:\n");
    for (UINT i = 0; i < n; i++) {
        IMMDevice *dev = NULL;
        char name[256];
        if (SUCCEEDED(IMMDeviceCollection_Item(col, i, &dev))) {
            get_device_name(dev, name, sizeof(name));
            printf("  [%u] %s\n", i, name);
            IMMDevice_Release(dev);
        }
    }
done:
    if (col) IMMDeviceCollection_Release(col);
    if (en) IMMDeviceEnumerator_Release(en);
    if (need_uninit) CoUninitialize();
}

static IMMDevice *find_device(IMMDeviceEnumerator *en, const char *filter) {
    IMMDevice *found = NULL;
    if (filter == NULL || filter[0] == 0) {
        if (FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &found))) return NULL;
        return found;
    }
    IMMDeviceCollection *col = NULL;
    if (FAILED(IMMDeviceEnumerator_EnumAudioEndpoints(en, eRender, DEVICE_STATE_ACTIVE, &col))) return NULL;
    UINT n = 0;
    IMMDeviceCollection_GetCount(col, &n);
    for (UINT i = 0; i < n && found == NULL; i++) {
        IMMDevice *dev = NULL;
        char name[256];
        if (FAILED(IMMDeviceCollection_Item(col, i, &dev))) continue;
        if (get_device_name(dev, name, sizeof(name)) && contains_nocase(name, filter)) {
            found = dev;
        } else {
            IMMDevice_Release(dev);
        }
    }
    IMMDeviceCollection_Release(col);
    return found;
}

static DWORD WINAPI capture_main(LPVOID arg) {
    (void)arg;
    IMMDeviceEnumerator *en = NULL;
    IMMDevice *dev = NULL;
    IAudioClient *client = NULL;
    IAudioCaptureClient *cap = NULL;
    slider_t slider = {0};
    WAVEFORMATEX *wf = NULL;
    float *conv = NULL;
    bool com_ok = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));

    if (FAILED(CoCreateInstance(&LS_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &LS_IID_IMMDeviceEnumerator, (void **)&en))) {
        printf("WASAPI: cannot create device enumerator\n");
        goto fail;
    }
    dev = find_device(en, requested_filter);
    if (dev == NULL) {
        printf("WASAPI: no playback device matching \"%s\"\n", requested_filter);
        goto fail;
    }
    get_device_name(dev, device_name, sizeof(device_name));
    if (FAILED(IMMDevice_Activate(dev, &LS_IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&client))) {
        printf("WASAPI: cannot activate audio client\n");
        goto fail;
    }
    slider_open(dev, &slider);
    poll_volume(&slider);
    if (FAILED(IAudioClient_GetMixFormat(client, &wf))) {
        printf("WASAPI: cannot get mix format\n");
        goto fail;
    }

    sample_fmt_t fmt;
    uint32_t container_bits = wf->wBitsPerSample;
    bool is_float = false, is_pcm = false;
    if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) is_float = true;
    else if (wf->wFormatTag == WAVE_FORMAT_PCM) is_pcm = true;
    else if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        WAVEFORMATEXTENSIBLE *wfe = (WAVEFORMATEXTENSIBLE *)wf;
        if (IsEqualGUID(&wfe->SubFormat, &LS_SUBTYPE_IEEE_FLOAT)) is_float = true;
        else if (IsEqualGUID(&wfe->SubFormat, &LS_SUBTYPE_PCM)) is_pcm = true;
    }
    if (is_float && container_bits == 32) fmt = FMT_FLOAT32;
    else if (is_pcm && container_bits == 16) fmt = FMT_INT16;
    else if (is_pcm && container_bits == 24) fmt = FMT_INT24;
    else if (is_pcm && container_bits == 32) fmt = FMT_INT32;
    else {
        printf("WASAPI: unsupported mix format (tag 0x%x, %u bits)\n", wf->wFormatTag, container_bits);
        goto fail;
    }
    uint32_t channels = wf->nChannels;
    DWORD convert = 0;
    if (wanted_rate && wf->nSamplesPerSec != wanted_rate) {
        wf->nSamplesPerSec = wanted_rate;
        wf->nAvgBytesPerSec = wanted_rate * wf->nBlockAlign;
        convert = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    }
    mix_rate = wf->nSamplesPerSec;

    // 200 ms shared-mode loopback buffer
    REFERENCE_TIME dur = 2000000;
    if (FAILED(IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | convert, dur, 0, wf, NULL))) {
        printf("WASAPI: cannot initialize loopback capture\n");
        goto fail;
    }
    if (FAILED(IAudioClient_GetService(client, &LS_IID_IAudioCaptureClient, (void **)&cap))) {
        printf("WASAPI: cannot get capture client\n");
        goto fail;
    }
    if (FAILED(IAudioClient_Start(client))) {
        printf("WASAPI: cannot start capture\n");
        goto fail;
    }

    conv = (float *)malloc(sizeof(float) * 2 * mix_rate); // up to 1 s per packet
    if (!conv) goto fail;

    InterlockedExchange(&start_ok, 1);
    SetEvent(ready_event);

    uint32_t loops = 0;
    while (!stop_requested) {
        Sleep(5);
        slider_feed(&slider);
        if (++loops % 10 == 0 || vol_request_pending) poll_volume(&slider);   // every ~50 ms
        UINT32 pkt = 0;
        HRESULT hr;
        while (SUCCEEDED(hr = IAudioCaptureClient_GetNextPacketSize(cap, &pkt)) && pkt > 0) {
            BYTE *data = NULL;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (FAILED(IAudioCaptureClient_GetBuffer(cap, &data, &frames, &flags, NULL, NULL))) break;
            if (frames > mix_rate) frames = mix_rate;
            for (UINT32 i = 0; i < frames; i++) {
                float s[2] = {0.0f, 0.0f};
                if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT)) {
                    for (uint32_t c = 0; c < 2; c++) {
                        uint32_t ch = (channels == 1) ? 0 : c;
                        size_t idx = (size_t)i * channels + ch;
                        switch (fmt) {
                            case FMT_FLOAT32: s[c] = ((const float *)data)[idx]; break;
                            case FMT_INT16:   s[c] = ((const int16_t *)data)[idx] / 32768.0f; break;
                            case FMT_INT32:   s[c] = (float)(((const int32_t *)data)[idx] / 2147483648.0); break;
                            case FMT_INT24: {
                                const uint8_t *p = (const uint8_t *)data + idx * 3;
                                int32_t v = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) >> 8;
                                s[c] = v / 8388608.0f;
                                break;
                            }
                            default: break;
                        }
                    }
                }
                conv[i * 2] = s[0];
                conv[i * 2 + 1] = s[1];
            }
            ring_push(conv, frames);
            IAudioCaptureClient_ReleaseBuffer(cap, frames);
        }
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED) InterlockedExchange(&capture_lost, 1);
    }
    IAudioClient_Stop(client);
    goto cleanup;

fail:
    InterlockedExchange(&start_ok, 0);
    SetEvent(ready_event);
cleanup:
    free(conv);
    if (wf) CoTaskMemFree(wf);
    if (cap) IAudioCaptureClient_Release(cap);
    slider_close(&slider);
    if (client) IAudioClient_Release(client);
    if (dev) IMMDevice_Release(dev);
    if (en) IMMDeviceEnumerator_Release(en);
    if (com_ok) CoUninitialize();
    return 0;
}

void wasapi_set_rate(uint32_t hz) { wanted_rate = hz; }

bool wasapi_capture_lost(void) { return capture_lost != 0; }

bool wasapi_capture_start(const char *device_filter, uint32_t *sample_rate, char *device_name_out, int device_name_len) {
    static bool lock_init;
    if (!lock_init) {
        InitializeCriticalSection(&ring_lock);
        lock_init = true;
    }
    ring_read = ring_write = ring_count = 0;
    stop_requested = 0;
    snprintf(requested_filter, sizeof(requested_filter), "%s", device_filter ? device_filter : "");
    ready_event = CreateEvent(NULL, TRUE, FALSE, NULL);
    capture_thread = CreateThread(NULL, 0, capture_main, NULL, 0, NULL);
    if (!capture_thread) return false;
    SetThreadPriority(capture_thread, THREAD_PRIORITY_TIME_CRITICAL);
    WaitForSingleObject(ready_event, 10000);
    CloseHandle(ready_event);
    if (!start_ok) {
        WaitForSingleObject(capture_thread, 2000);
        CloseHandle(capture_thread);
        capture_thread = NULL;
        return false;
    }
    *sample_rate = mix_rate;
    if (device_name_out) snprintf(device_name_out, device_name_len, "%s", device_name);
    return true;
}

void wasapi_capture_stop(void) {
    if (!capture_thread) return;
    InterlockedExchange(&stop_requested, 1);
    WaitForSingleObject(capture_thread, 2000);
    CloseHandle(capture_thread);
    capture_thread = NULL;
}

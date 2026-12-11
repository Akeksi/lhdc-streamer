// WASAPI loopback capture of a Windows playback device into a stereo float ring buffer.
#ifndef WASAPI_CAPTURE_H
#define WASAPI_CAPTURE_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Print all active playback devices (index and name).
void wasapi_list_devices(void);

// Start loopback capture. device_filter: NULL/"" = default playback device,
// otherwise a case-insensitive substring of the device name.
// Returns false on error. *sample_rate receives the device mix rate.
bool wasapi_capture_start(const char *device_filter, uint32_t *sample_rate, char *device_name_out, int device_name_len);

void wasapi_capture_stop(void);

// Number of stereo frames currently buffered.
uint32_t wasapi_capture_available(void);

// Read up to `frames` stereo frames (interleaved L,R float in [-1,1]).
// Returns frames actually read.
uint32_t wasapi_capture_read(float *dst, uint32_t frames);

// Drop buffered frames so that at most `keep_frames` remain. Returns frames dropped.
uint32_t wasapi_capture_trim(uint32_t keep_frames);

// The buds' volume: this program's own slider ("LHDC buds") in the Windows Volume Mixer.
// It does not change the captured device's volume.
typedef struct {
    bool  valid;
    float scalar;     // 0..1, the slider position
    bool  mute;
} wasapi_volume_t;

void wasapi_get_volume(wasapi_volume_t *out);

// Move the "LHDC buds" slider (applied within ~50 ms).
void wasapi_request_volume(float scalar);
void wasapi_request_mute(bool mute);

// True once the captured device went away or its format (e.g. sample rate) was changed.
bool wasapi_capture_lost(void);

// Sample rate to capture at (default 48000); set before wasapi_capture_start().
void wasapi_set_rate(uint32_t hz);

// Highest absolute sample value captured since the last call.
float wasapi_peak_and_reset(void);

#ifdef __cplusplus
}
#endif

#endif

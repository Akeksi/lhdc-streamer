// LHDC v5 A2DP vendor codec information: capabilities, configuration selection,
// and mapping to encoder parameters. Layout matches PipeWire's a2dp-codec-lhdc.c
// and the AOSP Bluetooth stack.
#ifndef LHDC_A2DP_H
#define LHDC_A2DP_H

#include <stdint.h>
#include <stdbool.h>

#define LHDC_VENDOR_ID              0x0000053Au   // Savitech
#define LHDC_V2_CODEC_ID            0x4C32u
#define LHDC_V3_CODEC_ID            0x4C33u      // also used by LHDC v4
#define LHDC_V5_CODEC_ID            0x4C35u
#define LHDC_LLAC_CODEC_ID          0x4C4Cu

#define LHDC_V5_INFO_LEN            11u           // vendor(4) codec(2) + 5 bytes

#define LHDC_V5_SAMPLING_FREQ_44100   0x20
#define LHDC_V5_SAMPLING_FREQ_48000   0x10
#define LHDC_V5_SAMPLING_FREQ_96000   0x04
#define LHDC_V5_SAMPLING_FREQ_192000  0x01
#define LHDC_V5_BIT_FMT_24            0x02
#define LHDC_V5_BIT_FMT_16            0x04
#define LHDC_V5_MIN_BITRATE_MASK      0xC0
#define LHDC_V5_MIN_BITRATE_64K       0x00
#define LHDC_V5_MIN_BITRATE_160K      0x40
#define LHDC_V5_MIN_BITRATE_256K      0x80
#define LHDC_V5_MIN_BITRATE_400K      0xC0
#define LHDC_V5_MAX_BITRATE_MASK      0x30
#define LHDC_V5_MAX_BITRATE_1000K     0x00
#define LHDC_V5_MAX_BITRATE_400K      0x10
#define LHDC_V5_MAX_BITRATE_500K      0x20
#define LHDC_V5_MAX_BITRATE_900K      0x30
#define LHDC_V5_VERSION_1             0x01
#define LHDC_V5_FRAME_LEN_5MS         0x10
#define LHDC_V5_FEATURE_LL            0x40

typedef struct {
    uint32_t sample_rate;        // Hz
    uint32_t bits_per_sample;    // 16 or 24
    uint32_t min_bitrate_index;  // LHDC_QUALITY_* index
    uint32_t max_bitrate_index;  // LHDC_QUALITY_* index
    bool     low_latency;        // LL feature -> 10 ms encode interval
} lhdc_v5_params_t;

// Fill our local endpoint capabilities (LHDC_V5_INFO_LEN bytes).
void lhdc_v5_fill_caps(uint8_t caps[LHDC_V5_INFO_LEN]);

// Parse vendor/codec id of a vendor ("non-A2DP") codec info block.
bool lhdc_parse_vendor(const uint8_t *info, uint16_t len, uint32_t *vendor_id, uint16_t *codec_id);

// Human-readable name for a vendor codec (e.g. "LHDC v5"), or NULL if unknown.
const char *lhdc_vendor_codec_name(uint32_t vendor_id, uint16_t codec_id);

// Pick a configuration from remote capabilities.
// capture_rate must be supported by the remote endpoint.
// Returns 0 on success, negative on failure (with reason in *why).
int lhdc_v5_select_config(const uint8_t *remote_caps, uint16_t len, uint32_t capture_rate,
                          uint8_t config_out[LHDC_V5_INFO_LEN], const char **why);

// EXPERIMENTAL: request this max bitrate (400/500/900/1000) whatever the headphones advertise.
// 0 = follow the headphones (default).
void lhdc_v5_set_max_bitrate_override(uint32_t kbps);

// Validate a configuration and derive encoder parameters.
int lhdc_v5_parse_config(const uint8_t *config, uint16_t len, lhdc_v5_params_t *out, const char **why);

// Describe a capability/config block in one line (for logs).
void lhdc_v5_describe(const uint8_t *info, uint16_t len, char *out, int out_len);

#endif

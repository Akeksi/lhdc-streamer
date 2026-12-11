#include "lhdc_a2dp.h"

#include <stdio.h>
#include <string.h>

#include "lhdcv5_enc.h"

static uint32_t rd32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd16le(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static void wr32le(uint8_t *p, uint32_t v) {
    p[0] = v & 0xff; p[1] = (v >> 8) & 0xff; p[2] = (v >> 16) & 0xff; p[3] = (v >> 24) & 0xff;
}
static void wr16le(uint8_t *p, uint16_t v) {
    p[0] = v & 0xff; p[1] = (v >> 8) & 0xff;
}

// byte offsets inside the info block
#define OFS_FREQ      6
#define OFS_BITRATE   7
#define OFS_FRAMEVER  8
#define OFS_FEATURES  9
#define OFS_RESERVED 10

#define LOCAL_FRAME_CONFIG   (LHDC_V5_FRAME_LEN_5MS | LHDC_V5_VERSION_1)
#define LOCAL_FORMAT_CONFIG  (LHDC_V5_BIT_FMT_16 | LHDC_V5_BIT_FMT_24)

typedef struct { uint8_t bits; uint32_t value; } map_t;

static const map_t freq_map[] = {
    { LHDC_V5_SAMPLING_FREQ_44100,  44100 },
    { LHDC_V5_SAMPLING_FREQ_48000,  48000 },
    { LHDC_V5_SAMPLING_FREQ_96000,  96000 },
    { LHDC_V5_SAMPLING_FREQ_192000, 192000 },
};
static const map_t min_map[] = {
    { LHDC_V5_MIN_BITRATE_64K, 64 }, { LHDC_V5_MIN_BITRATE_160K, 160 },
    { LHDC_V5_MIN_BITRATE_256K, 256 }, { LHDC_V5_MIN_BITRATE_400K, 400 },
};
static const map_t max_map[] = {
    { LHDC_V5_MAX_BITRATE_400K, 400 }, { LHDC_V5_MAX_BITRATE_500K, 500 },
    { LHDC_V5_MAX_BITRATE_900K, 900 }, { LHDC_V5_MAX_BITRATE_1000K, 1000 },
};
#define N(a) (sizeof(a) / sizeof((a)[0]))

void lhdc_v5_fill_caps(uint8_t caps[LHDC_V5_INFO_LEN]) {
    wr32le(caps, LHDC_VENDOR_ID);
    wr16le(caps + 4, LHDC_V5_CODEC_ID);
    caps[OFS_FREQ] = LHDC_V5_SAMPLING_FREQ_44100 | LHDC_V5_SAMPLING_FREQ_48000 |
                     LHDC_V5_SAMPLING_FREQ_96000 | LHDC_V5_SAMPLING_FREQ_192000;
    caps[OFS_BITRATE] = LHDC_V5_MIN_BITRATE_64K | LHDC_V5_MAX_BITRATE_1000K | LOCAL_FORMAT_CONFIG;
    caps[OFS_FRAMEVER] = LOCAL_FRAME_CONFIG;
    caps[OFS_FEATURES] = LHDC_V5_FEATURE_LL;
    caps[OFS_RESERVED] = 0;
}

bool lhdc_parse_vendor(const uint8_t *info, uint16_t len, uint32_t *vendor_id, uint16_t *codec_id) {
    if (info == NULL || len < 6) return false;
    *vendor_id = rd32le(info);
    *codec_id = rd16le(info + 4);
    return true;
}

const char *lhdc_vendor_codec_name(uint32_t vendor_id, uint16_t codec_id) {
    if (vendor_id == LHDC_VENDOR_ID) {
        switch (codec_id) {
            case LHDC_V2_CODEC_ID:   return "LHDC v2";
            case LHDC_V3_CODEC_ID:   return "LHDC v3/v4";
            case LHDC_V5_CODEC_ID:   return "LHDC v5";
            case LHDC_LLAC_CODEC_ID: return "LLAC";
            default:                 return "LHDC (unknown version)";
        }
    }
    if (vendor_id == 0x0000012Du && codec_id == 0x00AA) return "LDAC";
    if (vendor_id == 0x0000004Fu && codec_id == 0x0001) return "aptX";
    if (vendor_id == 0x000000D7u && codec_id == 0x0024) return "aptX HD";
    if (vendor_id == 0x000000D7u && codec_id == 0x00AD) return "aptX Adaptive";
    return NULL;
}

static const map_t *find_bits(const map_t *m, size_t n, uint8_t bits) {
    for (size_t i = 0; i < n; i++) if (m[i].bits == bits) return &m[i];
    return NULL;
}

// Same negotiation as PipeWire: intersect peer and local min/max.
static int select_bitrate(uint8_t peer, uint8_t *out) {
    const map_t *pmin = find_bits(min_map, N(min_map), peer & LHDC_V5_MIN_BITRATE_MASK);
    const map_t *pmax = find_bits(max_map, N(max_map), peer & LHDC_V5_MAX_BITRATE_MASK);
    if (!pmin || !pmax) return -1;
    uint32_t lo = pmin->value > 64 ? pmin->value : 64;
    uint32_t hi = pmax->value < 1000 ? pmax->value : 1000;
    if (lo > hi) return -1;
    const map_t *mn = NULL, *mx = NULL;
    for (size_t i = 0; i < N(min_map); i++) if (min_map[i].value >= lo) { mn = &min_map[i]; break; }
    for (size_t i = 0; i < N(max_map); i++) if (max_map[i].value <= hi) mx = &max_map[i];
    if (!mn || !mx || mn->value > mx->value) return -1;
    *out = mn->bits | mx->bits;
    return 0;
}

static uint32_t max_override_kbps;
void lhdc_v5_set_max_bitrate_override(uint32_t kbps) { max_override_kbps = kbps; }

int lhdc_v5_select_config(const uint8_t *remote, uint16_t len, uint32_t capture_rate,
                          uint8_t cfg[LHDC_V5_INFO_LEN], const char **why) {
    uint32_t vendor; uint16_t codec;
    *why = "ok";
    if (len < LHDC_V5_INFO_LEN || !lhdc_parse_vendor(remote, len, &vendor, &codec) ||
        vendor != LHDC_VENDOR_ID || codec != LHDC_V5_CODEC_ID) {
        *why = "not an LHDC v5 capability";
        return -1;
    }
    memcpy(cfg, remote, LHDC_V5_INFO_LEN);

    // PCM capture runs at one rate and feeds the encoder directly.
    uint8_t freqs = remote[OFS_FREQ];
    uint8_t chosen = 0;
    for (size_t i = 0; i < N(freq_map); i++)
        if ((freqs & freq_map[i].bits) && freq_map[i].value == capture_rate) chosen = freq_map[i].bits;
    if (!chosen) { *why = "headphones do not support the configured capture rate"; return -2; }
    cfg[OFS_FREQ] = chosen;

    // bit depth: prefer 24
    uint8_t depth;
    if (remote[OFS_BITRATE] & LHDC_V5_BIT_FMT_24) depth = LHDC_V5_BIT_FMT_24;
    else if (remote[OFS_BITRATE] & LHDC_V5_BIT_FMT_16) depth = LHDC_V5_BIT_FMT_16;
    else { *why = "no common bit depth"; return -3; }

    uint8_t br;
    if (select_bitrate(remote[OFS_BITRATE], &br) < 0) { *why = "no common bitrate range"; return -4; }
    if (max_override_kbps) {
        for (size_t i = 0; i < N(max_map); i++)
            if (max_map[i].value == max_override_kbps)
                br = (uint8_t)((br & LHDC_V5_MIN_BITRATE_MASK) | max_map[i].bits);
    }
    cfg[OFS_BITRATE] = br | depth;

    if ((remote[OFS_FRAMEVER] & LOCAL_FRAME_CONFIG) != LOCAL_FRAME_CONFIG) {
        *why = "headphones do not offer 5 ms frames / version 1";
        return -5;
    }
    cfg[OFS_FRAMEVER] = LOCAL_FRAME_CONFIG;
    cfg[OFS_FEATURES] = remote[OFS_FEATURES] & LHDC_V5_FEATURE_LL;
    cfg[OFS_RESERVED] = 0;
    return 0;
}

int lhdc_v5_parse_config(const uint8_t *c, uint16_t len, lhdc_v5_params_t *p, const char **why) {
    uint32_t vendor; uint16_t codec;
    *why = "ok";
    if (len < LHDC_V5_INFO_LEN || !lhdc_parse_vendor(c, len, &vendor, &codec) ||
        vendor != LHDC_VENDOR_ID || codec != LHDC_V5_CODEC_ID) {
        *why = "configuration is not LHDC v5";
        return -1;
    }
    const map_t *f = find_bits(freq_map, N(freq_map), c[OFS_FREQ]);
    if (!f) { *why = "invalid sample rate bits"; return -2; }
    p->sample_rate = f->value;

    uint8_t depth = c[OFS_BITRATE] & LOCAL_FORMAT_CONFIG;
    if (depth == LHDC_V5_BIT_FMT_24) p->bits_per_sample = 24;
    else if (depth == LHDC_V5_BIT_FMT_16) p->bits_per_sample = 16;
    else { *why = "invalid bit depth bits"; return -3; }

    if ((c[OFS_FRAMEVER] & LOCAL_FRAME_CONFIG) != LOCAL_FRAME_CONFIG) {
        *why = "frame length/version not supported";
        return -4;
    }

    switch (c[OFS_BITRATE] & LHDC_V5_MIN_BITRATE_MASK) {
        case LHDC_V5_MIN_BITRATE_64K:  p->min_bitrate_index = LHDC_QUALITY_LOW0; break;
        case LHDC_V5_MIN_BITRATE_160K: p->min_bitrate_index = LHDC_QUALITY_LOW1; break;
        // first encoder table index >= 256k (44.1 kHz: LOW3 = 240k, LOW4 = 320k)
        case LHDC_V5_MIN_BITRATE_256K: p->min_bitrate_index = p->sample_rate == 44100 ? LHDC_QUALITY_LOW4 : LHDC_QUALITY_LOW3; break;
        default:                       p->min_bitrate_index = LHDC_QUALITY_LOW; break;
    }
    switch (c[OFS_BITRATE] & LHDC_V5_MAX_BITRATE_MASK) {
        case LHDC_V5_MAX_BITRATE_400K: p->max_bitrate_index = LHDC_QUALITY_LOW; break;
        case LHDC_V5_MAX_BITRATE_500K: p->max_bitrate_index = LHDC_QUALITY_MID; break;
        case LHDC_V5_MAX_BITRATE_900K: p->max_bitrate_index = LHDC_QUALITY_HIGH; break;
        default:                       p->max_bitrate_index = LHDC_QUALITY_HIGH1; break;
    }
    if (p->min_bitrate_index > p->max_bitrate_index) { *why = "min bitrate above max bitrate"; return -5; }
    p->low_latency = (c[OFS_FEATURES] & LHDC_V5_FEATURE_LL) != 0;
    return 0;
}

void lhdc_v5_describe(const uint8_t *c, uint16_t len, char *out, int out_len) {
    if (len < LHDC_V5_INFO_LEN) { snprintf(out, out_len, "(short: %u bytes)", len); return; }
    char rates[64] = "";
    for (size_t i = 0; i < N(freq_map); i++) {
        if (c[OFS_FREQ] & freq_map[i].bits) {
            char t[16];
            snprintf(t, sizeof(t), "%s%.1fk", rates[0] ? "/" : "", freq_map[i].value / 1000.0);
            strncat(rates, t, sizeof(rates) - strlen(rates) - 1);
        }
    }
    const map_t *mn = find_bits(min_map, N(min_map), c[OFS_BITRATE] & LHDC_V5_MIN_BITRATE_MASK);
    const map_t *mx = find_bits(max_map, N(max_map), c[OFS_BITRATE] & LHDC_V5_MAX_BITRATE_MASK);
    snprintf(out, out_len, "rates %s, depth%s%s, bitrate %u-%u kbps, frame/ver 0x%02x, features 0x%02x%s",
             rates[0] ? rates : "none",
             (c[OFS_BITRATE] & LHDC_V5_BIT_FMT_16) ? " 16" : "",
             (c[OFS_BITRATE] & LHDC_V5_BIT_FMT_24) ? " 24" : "",
             mn ? mn->value : 0, mx ? mx->value : 0,
             c[OFS_FRAMEVER], c[OFS_FEATURES],
             (c[OFS_FEATURES] & LHDC_V5_FEATURE_LL) ? " (low-latency)" : "");
}

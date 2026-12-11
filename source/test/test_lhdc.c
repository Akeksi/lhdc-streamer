// Host test: codec negotiation logic + encoder output rate sanity.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lhdc_a2dp.h"
#include "lhdcv5_enc.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static void test_negotiation(void) {
    uint8_t caps[LHDC_V5_INFO_LEN], cfg[LHDC_V5_INFO_LEN];
    const char *why;
    lhdc_v5_params_t p;

    lhdc_v5_fill_caps(caps);
    // vendor 0x53a LE, codec 0x4c35 LE
    CHECK(caps[0] == 0x3a && caps[1] == 0x05 && caps[2] == 0 && caps[3] == 0, "vendor bytes");
    CHECK(caps[4] == 0x35 && caps[5] == 0x4c, "codec bytes");
    CHECK(caps[6] == 0x35 && caps[7] == 0x06 && caps[8] == 0x11 && caps[9] == 0x40, "cap bytes %02x %02x %02x %02x", caps[6], caps[7], caps[8], caps[9]);

    // typical headphones: 44.1/48/96, 16+24 bit, 64k..1000k, 5ms v1, LL
    uint8_t remote[LHDC_V5_INFO_LEN] = {0x3a,0x05,0,0,0x35,0x4c, 0x34, 0x06, 0x11, 0x40, 0};
    CHECK(lhdc_v5_select_config(remote, sizeof(remote), 48000, cfg, &why) == 0, "select: %s", why);
    CHECK(cfg[6] == LHDC_V5_SAMPLING_FREQ_48000, "48k chosen");
    CHECK((cfg[7] & 0x06) == LHDC_V5_BIT_FMT_24, "24-bit chosen");
    CHECK(lhdc_v5_parse_config(cfg, sizeof(cfg), &p, &why) == 0, "parse: %s", why);
    CHECK(p.sample_rate == 48000 && p.bits_per_sample == 24, "params rate/bits");
    CHECK(p.min_bitrate_index == LHDC_QUALITY_LOW0 && p.max_bitrate_index == LHDC_QUALITY_HIGH1, "bitrate range %u-%u", p.min_bitrate_index, p.max_bitrate_index);
    CHECK(p.low_latency, "LL kept");

    // capture at 96k -> choose 96k
    CHECK(lhdc_v5_select_config(remote, sizeof(remote), 96000, cfg, &why) == 0 && cfg[6] == LHDC_V5_SAMPLING_FREQ_96000, "96k chosen");
    // capture at 192k but not supported -> fall back to 48k
    CHECK(lhdc_v5_select_config(remote, sizeof(remote), 192000, cfg, &why) < 0, "reject unsupported capture rate");

    // headphone limited to 400k..900k
    remote[7] = LHDC_V5_MIN_BITRATE_400K | LHDC_V5_MAX_BITRATE_900K | LHDC_V5_BIT_FMT_16;
    CHECK(lhdc_v5_select_config(remote, sizeof(remote), 44100, cfg, &why) == 0, "select2: %s", why);
    CHECK(lhdc_v5_parse_config(cfg, sizeof(cfg), &p, &why) == 0, "parse2: %s", why);
    CHECK(p.sample_rate == 44100 && p.bits_per_sample == 16, "44.1k/16");
    CHECK(p.min_bitrate_index == LHDC_QUALITY_LOW && p.max_bitrate_index == LHDC_QUALITY_HIGH, "range2 %u-%u", p.min_bitrate_index, p.max_bitrate_index);

    // wrong codec rejected
    uint8_t v3[LHDC_V5_INFO_LEN] = {0x3a,0x05,0,0,0x33,0x4c, 0x34, 0x06, 0x11, 0x40, 0};
    CHECK(lhdc_v5_select_config(v3, sizeof(v3), 48000, cfg, &why) < 0, "v3 rejected");
    uint32_t vid; uint16_t cid;
    CHECK(lhdc_parse_vendor(v3, sizeof(v3), &vid, &cid) && !strcmp(lhdc_vendor_codec_name(vid, cid), "LHDC v3/v4"), "name v3");

    char d[200];
    lhdc_v5_describe(remote, sizeof(remote), d, sizeof(d));
    printf("describe: %s\n", d);
}

static void test_encoder(uint32_t rate, uint32_t bits, uint32_t quality, uint32_t expect_kbps) {
    lhdcv5_enc_t *e = lhdcv5_enc_new(LHDC_VERSION_1);
    uint32_t mtu = 1017 - 2; // typical 3-DH5 L2CAP MTU minus RTP+LHDC headers
    CHECK(e && lhdcv5_enc_init_encoder(e, rate, bits, quality, mtu, LHDC_ENC_INTERVAL_20MS) == 0, "init");
    CHECK(lhdcv5_enc_set_min_bitrate_index(e, LHDC_QUALITY_LOW0) == 0, "min");
    CHECK(lhdcv5_enc_set_max_bitrate_index(e, LHDC_QUALITY_HIGH1) == 0, "max");
    CHECK(lhdcv5_enc_set_bitrate_index(e, quality, true) == 0, "set");
    uint32_t block = 0;
    lhdcv5_enc_get_block_size(e, &block);
    size_t bps = bits / 8;
    uint8_t *pcm = malloc(block * 2 * bps);
    uint8_t out[LHDC_MTU_MAX];
    uint64_t total_bytes = 0, total_frames = 0;
    uint32_t packets = 0, max_pkt = 0;
    const int seconds = 4;
    uint64_t n = 0;
    for (uint32_t f = 0; f < (uint32_t)(seconds * rate / block); f++) {
        for (uint32_t i = 0; i < block; i++, n++) {
            double v = 0.4 * sin(2 * M_PI * 997.0 * n / rate) + 0.2 * sin(2 * M_PI * 6000.0 * n / rate);
            v += ((rand() / (double)RAND_MAX) - 0.5) * 0.05;
            for (int c = 0; c < 2; c++) {
                int32_t s = (int32_t)(v * (bps == 3 ? 8388607 : 32767));
                uint8_t *p = pcm + (i * 2 + c) * bps;
                p[0] = s & 0xff; p[1] = (s >> 8) & 0xff; if (bps == 3) p[2] = (s >> 16) & 0xff;
            }
        }
        uint32_t w = 0, fr = 0;
        CHECK(lhdcv5_enc_encode(e, pcm, block * 2 * bps, out, sizeof(out), &w, &fr) == 0, "encode");
        if (w) {
            packets++;
            total_bytes += w;
            total_frames += fr;
            if (w > max_pkt) max_pkt = w;
            CHECK(w <= mtu, "packet %u exceeds mtu %u", w, mtu);
            CHECK(fr > 0 && fr < 64, "frame count %u", fr);
        }
    }
    double kbps = total_bytes * 8.0 / 1000.0 / seconds;
    printf("rate %6u bits %u q%-2u: %u packets, %llu frames (%u per packet avg), max packet %u B, %.0f kbps (target ~%u)\n",
           rate, bits, quality, packets, (unsigned long long)total_frames,
           packets ? (unsigned)(total_frames / packets) : 0, max_pkt, kbps, expect_kbps);
    CHECK(kbps > expect_kbps * 0.8 && kbps < expect_kbps * 1.1, "bitrate off: %.0f vs %u", kbps, expect_kbps);
    CHECK(total_frames >= (uint64_t)(seconds * rate / block) - 64, "frames lost");
    free(pcm);
    lhdcv5_enc_free(e);
}

int main(void) {
    test_negotiation();
    test_encoder(48000, 24, LHDC_QUALITY_HIGH1, 1000);
    test_encoder(48000, 24, LHDC_QUALITY_HIGH, 900);
    test_encoder(48000, 16, LHDC_QUALITY_LOW, 400);
    test_encoder(44100, 24, LHDC_QUALITY_MID, 480);
    test_encoder(96000, 24, LHDC_QUALITY_HIGH1, 1000);
    printf(fails ? "\n%d FAILURES\n" : "\nALL TESTS PASSED\n", fails);
    return fails != 0;
}

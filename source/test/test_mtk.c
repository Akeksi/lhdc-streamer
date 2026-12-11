// MediaTek loader against a fake chip and a synthetic firmware image (no hardware).
// Build: gcc -Isrc test/test_mtk.c src/mtk_fw.c -o test_mtk && ./test_mtk
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "mtk_fw.h"

static uint8_t fw[96 + 3 * 64 + 600 + 250];
static uint8_t received[2000];
static int     nreceived, announces, chunks, func_on, uhw_writes, polls;
static uint8_t flags[16];
static uint8_t pending_op, pending_flag;

static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static bool ctrl_out(void *c, uint8_t type, uint8_t req, uint16_t value, uint16_t index, const uint8_t *d, uint16_t len) {
    (void)c;
    if (type == 0x5E) { assert(req == 2 && value == 0x7401 && index == 0x1890); uhw_writes++; return true; }
    assert(type == 0x20 && req == 0 && d[0] == 0x6F && d[1] == 0xFC);
    assert(d[2] == len - 3 && d[3] == 1);
    int dlen = (d[5] | d[6] << 8) - 1;
    assert(dlen == len - 8);
    pending_op = d[4];
    pending_flag = 0;
    if (d[4] == 0x06) { assert(d[7] == 0 && dlen == 1 && d[8] == 1); func_on++; }
    else if (d[7] == 0) {                       // section announcement
        assert(dlen == 53 && d[8] == 0);
        pending_flag = (++announces == 2) ? 2 : 0;   // the second one is "already there"
    } else {
        flags[chunks++] = d[7];
        memcpy(received + nreceived, d + 8, dlen);
        nreceived += dlen;
    }
    return true;
}

static int ctrl_in(void *c, uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint8_t *d, uint16_t len) {
    (void)c; (void)len;
    assert(type == 0xC0);
    if (req == 0x63) {                          // register read
        uint32_t reg = (uint32_t)value << 16 | index;
        put32(d, reg == 0x70010200u ? 0x7925 : reg == 0x80021004u ? 0x8a00 : 0);
        return 4;
    }
    assert(req == 1 && value == 48);
    if (polls++ % 2 == 0) return 0;             // "no answer yet" every other time
    uint8_t evt[7] = { 0xE4, 5, 2, pending_op, 1, 0, pending_flag };
    memcpy(d, evt, 7);
    return 7;
}

static void delay_ms(int ms) { (void)ms; }

int main(void) {
    memcpy(fw, "20260101000000a", 15);
    put32(fw + 32 + 12, 3);                     // three sections
    uint32_t data = 96 + 3 * 64;
    uint8_t *m = fw + 96;
    put32(m + 4, data);        put32(m + 16, 600);   // downloaded in 250 + 250 + 100
    put32(m + 64 + 4, 0);      put32(m + 64 + 16, 0);     // empty: skipped
    put32(m + 128 + 4, data + 600); put32(m + 128 + 16, 250);   // chip already has it
    for (int i = 0; i < 850; i++) fw[data + i] = (uint8_t)(i * 7);

    mtk_usb_t u = { NULL, ctrl_out, ctrl_in, delay_ms };
    uint32_t chip, ver, flavor, sections = 0;
    assert(mtk_identify(&u, &chip, &ver, &flavor) && chip == 0x7925);
    char path[128];
    mtk_fw_path(path, sizeof(path), chip, ver, flavor);
    assert(!strcmp(path, "mediatek/mt7925/BT_RAM_CODE_MT7925_1_1_hdr.bin"));
    mtk_fw_path(path, sizeof(path), 0x7961, 1, 0);
    assert(!strcmp(path, "mediatek/BT_RAM_CODE_MT7961_1_2_hdr.bin"));

    assert(mtk_fw_valid(fw, sizeof(fw), &sections) && sections == 3);
    assert(!mtk_fw_valid(fw, sizeof(fw) - 1, NULL));      // truncated
    assert(!mtk_fw_valid((const uint8_t *)"<!DOCTYPE html>", 15, NULL));

    assert(mtk_load(&u, chip, fw, sizeof(fw)));
    assert(announces == 2 && chunks == 3 && func_on == 1 && uhw_writes == 1);
    assert(flags[0] == 1 && flags[1] == 2 && flags[2] == 3);
    assert(nreceived == 600 && !memcmp(received, fw + data, 600));
    puts("test_mtk OK");
    return 0;
}

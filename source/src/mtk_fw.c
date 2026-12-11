// MediaTek Bluetooth firmware loader (see mtk_fw.h). Derived from Linux btmtk.c, ISC license:
// Copyright (C) 2021 MediaTek Inc.

#include <stdio.h>
#include <string.h>

#include "mtk_fw.h"

#define FW_HEADER_SIZE      32
#define FW_GD_SIZE          64
#define FW_SEC_MAP_SIZE     64
#define SEC_MAP_COMMON      12
#define SEC_MAP_NEED_SEND   52
#define CHUNK               250

#define WMT_PATCH_DWNLD     0x01
#define WMT_FUNC_CTRL       0x06

#define MTK_EP_RST_OPT      0x74011890u

// WMT answers to a download request, from the flag byte
#define PATCH_PROGRESS      1
#define PATCH_DONE          2

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// ---------------------------------------------------------------- registers
static bool reg_read(const mtk_usb_t *u, uint32_t reg, uint32_t *val) {
    uint8_t b[4];
    if (u->ctrl_in(u->ctx, 0xC0, 0x63, (uint16_t)(reg >> 16), (uint16_t)reg, b, 4) != 4) return false;
    *val = le32(b);
    return true;
}

static bool uhw_reg_write(const mtk_usb_t *u, uint32_t reg, uint32_t val) {
    uint8_t b[4] = { (uint8_t)val, (uint8_t)(val >> 8), (uint8_t)(val >> 16), (uint8_t)(val >> 24) };
    return u->ctrl_out(u->ctx, 0x5E, 0x02, (uint16_t)(reg >> 16), (uint16_t)reg, b, 4);
}

// ---------------------------------------------------------------- WMT command / event
// Command: HCI opcode 0xFC6F with {dir, op, dlen+1 (le16), flag, data}. The answer does not
// come on the event endpoint; it is polled with a vendor control request.
// Returns the event's flag byte, or -1.
static int wmt(const mtk_usb_t *u, uint8_t op, uint8_t flag, const uint8_t *data, uint16_t dlen) {
    uint8_t cmd[3 + 5 + CHUNK];
    if (dlen > CHUNK) return -1;
    cmd[0] = 0x6F;
    cmd[1] = 0xFC;
    cmd[2] = (uint8_t)(5 + dlen);
    cmd[3] = 1;
    cmd[4] = op;
    cmd[5] = (uint8_t)(dlen + 1);
    cmd[6] = (uint8_t)((dlen + 1) >> 8);
    cmd[7] = flag;
    if (dlen) memcpy(cmd + 8, data, dlen);
    if (!u->ctrl_out(u->ctx, 0x20, 0x00, 0, 0, cmd, (uint16_t)(8 + dlen))) return -1;

    uint8_t evt[64];
    for (int tries = 0; tries < 3000; tries++) {
        int n = u->ctrl_in(u->ctx, 0xC0, 0x01, 48, 0, evt, sizeof(evt));
        if (n < 0) return -1;
        if (n >= 7) {
            if (evt[3] != op) {
                printf("MediaTek: answer for command 0x%02x while waiting for 0x%02x\n", evt[3], op);
                return -1;
            }
            return evt[6];
        }
        u->delay_ms(1);
    }
    printf("MediaTek: command 0x%02x got no answer\n", op);
    return -1;
}

// ---------------------------------------------------------------- public
bool mtk_identify(const mtk_usb_t *u, uint32_t *chip, uint32_t *fw_version, uint32_t *flavor) {
    uint32_t id = 0, ver = 0, fl = 0;
    if (!reg_read(u, 0x70010200u, &id)) return false;
    id &= 0xFFFF;
    if (id != 0x7961 && id != 0x7922 && id != 0x7925 && id != 0x7902) return false;
    if (!reg_read(u, 0x80021004u, &ver) || !reg_read(u, 0x70010020u, &fl)) return false;
    *chip = id;
    *fw_version = ver;
    *flavor = (fl & 0x80) >> 7;
    return true;
}

void mtk_fw_path(char *out, size_t len, uint32_t chip, uint32_t fw_version, uint32_t flavor) {
    unsigned eco = (fw_version & 0xff) + 1;
    if (chip == 0x7925)
        snprintf(out, len, "mediatek/mt7925/BT_RAM_CODE_MT7925_1_%x_hdr.bin", eco);
    else if (chip == 0x7961 && flavor)
        snprintf(out, len, "mediatek/BT_RAM_CODE_MT7961_1a_%x_hdr.bin", eco);
    else
        snprintf(out, len, "mediatek/BT_RAM_CODE_MT%04x_1_%x_hdr.bin", (unsigned)(chip & 0xffff), eco);
}

bool mtk_fw_valid(const uint8_t *fw, size_t len, uint32_t *sections) {
    if (len < FW_HEADER_SIZE + FW_GD_SIZE) return false;
    if (fw[0] != '2' || fw[1] != '0') return false;          // build date "20..."
    uint32_t n = le32(fw + FW_HEADER_SIZE + 12);
    if (n == 0 || n > 64) return false;
    if (len < FW_HEADER_SIZE + FW_GD_SIZE + (size_t)FW_SEC_MAP_SIZE * n) return false;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *map = fw + FW_HEADER_SIZE + FW_GD_SIZE + FW_SEC_MAP_SIZE * i;
        uint32_t offset = le32(map + 4), size = le32(map + SEC_MAP_COMMON + 4);
        if (size && (offset > len || size > len - offset)) return false;
    }
    if (sections) *sections = n;
    return true;
}

bool mtk_load(const mtk_usb_t *u, uint32_t chip, const uint8_t *fw, size_t len) {
    uint32_t sections = 0;
    if (!mtk_fw_valid(fw, len, &sections)) {
        printf("MediaTek: the firmware file is damaged or not MediaTek firmware.\n");
        return false;
    }
    printf("MediaTek MT%04x: loading firmware, built %.8s, %u section(s)...\n",
           (unsigned)chip, (const char *)fw, (unsigned)sections);

    bool any_sent = false;
    for (uint32_t i = 0; i < sections; i++) {
        const uint8_t *map = fw + FW_HEADER_SIZE + FW_GD_SIZE + FW_SEC_MAP_SIZE * i;
        uint32_t offset = le32(map + 4), size = le32(map + SEC_MAP_COMMON + 4);
        if (!size) continue;

        // announce the section; the chip says whether it still needs it
        uint8_t head[1 + SEC_MAP_NEED_SEND];
        head[0] = 0;
        memcpy(head + 1, map + SEC_MAP_COMMON, SEC_MAP_NEED_SEND);
        int answer = PATCH_PROGRESS;
        for (int retry = 0; retry < 20 && answer == PATCH_PROGRESS; retry++) {
            answer = wmt(u, WMT_PATCH_DWNLD, 0, head, sizeof(head));
            if (answer == PATCH_PROGRESS) u->delay_ms(100);
        }
        if (answer == PATCH_DONE) continue;                 // already in the chip
        if (answer < 0 || answer == PATCH_PROGRESS) return false;

        any_sent = true;
        const uint8_t *p = fw + offset;
        bool first = true;
        while (size > 0) {
            uint16_t n = (uint16_t)(size > CHUNK ? CHUNK : size);
            uint8_t flag = first ? 1 : (size == n ? 3 : 2);  // start, end, continue
            first = false;
            if (wmt(u, WMT_PATCH_DWNLD, flag, p, n) < 0) return false;
            p += n;
            size -= n;
        }
    }
    u->delay_ms(120);

    if (!uhw_reg_write(u, MTK_EP_RST_OPT, 0x00010001u))
        printf("MediaTek: could not set the endpoint reset option (continuing).\n");
    if (!any_sent) {
        // Warm restart: firmware was already in RAM; cycle BT func off->on cleanly.
        const uint8_t off = 0;
        wmt(u, WMT_FUNC_CTRL, 0, &off, 1);
        u->delay_ms(100);
    }
    const uint8_t on = 1;
    if (wmt(u, WMT_FUNC_CTRL, 0, &on, 1) < 0) return false;
    printf("MediaTek firmware loaded, Bluetooth switched on.\n");
    return true;
}

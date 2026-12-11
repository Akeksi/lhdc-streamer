// Firmware loading for MediaTek Bluetooth (MT7921 / MT7922 / MT7925, also MT7902).
// Protocol after the Linux driver drivers/bluetooth/btmtk.c (ISC license,
// Copyright (C) 2021 MediaTek Inc.). Everything runs over USB control transfers, so
// it is done once, before BTstack opens the device.
#ifndef MTK_FW_H
#define MTK_FW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The USB operations the loader needs (a WinUSB handle in the app, a fake in the test).
typedef struct {
    void *ctx;
    bool (*ctrl_out)(void *ctx, uint8_t type, uint8_t request, uint16_t value, uint16_t index,
                     const uint8_t *data, uint16_t len);
    // returns the number of bytes received (0 = nothing yet), or -1 on error
    int  (*ctrl_in)(void *ctx, uint8_t type, uint8_t request, uint16_t value, uint16_t index,
                    uint8_t *data, uint16_t len);
    void (*delay_ms)(int ms);
} mtk_usb_t;

// Returns true if the device answers like a supported MediaTek chip.
bool mtk_identify(const mtk_usb_t *u, uint32_t *chip, uint32_t *fw_version, uint32_t *flavor);

// Path of the firmware file inside linux-firmware, e.g. "mediatek/mt7925/BT_RAM_CODE_MT7925_1_1_hdr.bin".
void mtk_fw_path(char *out, size_t len, uint32_t chip, uint32_t fw_version, uint32_t flavor);

// Sanity check of a firmware image; sections receives the section count.
bool mtk_fw_valid(const uint8_t *fw, size_t len, uint32_t *sections);

// Download the image into the chip and switch Bluetooth on. false = failed (reason printed).
bool mtk_load(const mtk_usb_t *u, uint32_t chip, const uint8_t *fw, size_t len);

#endif

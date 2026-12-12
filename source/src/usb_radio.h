// The PC's Bluetooth adapters: which exist, which one to use, and the preparation some
// need before BTstack can talk to them (MediaTek firmware, Realtek chip detection).
#ifndef USB_RADIO_H
#define USB_RADIO_H

#include <stdbool.h>
#include <stdint.h>

#define MAX_RADIOS 8

typedef struct {
    uint16_t vid, pid;
    uint16_t mtk_chip;      // confirmed by the chip ID register during preparation
    bool     winusb;        // on the WinUSB driver: this program can use it
    bool     composite;     // one function of a combined device (typical for built-in cards)
    char     name[96];
    char     instance[256]; // exact Windows device instance ID
    char     path[512];     // device interface path (WinUSB only)
} usb_radio_t;

// All present USB Bluetooth adapters, usable (WinUSB) ones first, plug-in dongles before built-in.
int  usb_radio_list(usb_radio_t *out, int max);

// Include WinUSB devices that have no usable device interface, for driver recovery.
int  usb_radio_list_for_setup(usb_radio_t *out, int max);

// Choose by "vvvv:pppp" (may be NULL/""), else the first usable one. -1 if none is usable.
int  usb_radio_pick(const usb_radio_t *list, int n, const char *wanted);

void usb_radio_print(const usb_radio_t *list, int n, int chosen);

// Load whatever the adapter needs before BTstack opens it. realtek_chip receives a chip id
// override for BTstack's Realtek loader (0 = none). Returns false if Intel firmware is not operational.
bool usb_radio_prepare(usb_radio_t *r, uint16_t *realtek_chip);

// Read Intel controller version and firmware state through WinUSB.
bool usb_radio_probe_intel(const usb_radio_t *r);

// --get-firmware for MediaTek chips: download and check the usual file, without hardware.
bool usb_radio_get_mediatek_firmware(uint32_t chip);

#endif

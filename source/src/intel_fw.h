// Intel Bluetooth firmware preparation over a host-supplied HCI transport.
#ifndef INTEL_FW_H
#define INTEL_FW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    void *ctx;
    // Bootloader Secure Send uses bulk OUT. Other commands use the control endpoint.
    bool (*send)(void *ctx, bool bulk, const uint8_t *command, uint16_t len);
    // Receive one HCI event, optionally on the bootloader's bulk IN endpoint as well.
    int (*receive)(void *ctx, bool bootloader, uint8_t *event, uint16_t capacity, uint32_t timeout_ms);
} intel_usb_t;

typedef struct {
    bool is_tlv;
    bool operational;
    bool bootloader;
    uint8_t hw_platform, hw_variant, hw_revision, fw_variant, fw_revision;
    uint32_t cnvi_top, cnvr_top, cnvi_bt;
    uint8_t img_type;
    uint8_t sbe_type;    // RSA: 0, ECDSA: 1
    uint8_t limited_cce; // zero if every fragment gets a Command Complete
    uint16_t dev_revision;
} intel_ver_t;

bool intel_parse_version(const uint8_t *event, int len, intel_ver_t *out);
bool intel_read_version(const intel_usb_t *usb, intel_ver_t *out);
bool intel_read_boot_params(const intel_usb_t *usb, intel_ver_t *version);
bool intel_fw_paths(const intel_ver_t *version, char *sfi, size_t sfi_len, char *ddc, size_t ddc_len);
bool intel_fw_valid(const intel_ver_t *version, const uint8_t *image, size_t len);
bool intel_load(const intel_usb_t *usb, const intel_ver_t *version, const uint8_t *image, size_t len);
bool intel_ddc_valid(const uint8_t *ddc, size_t len);
bool intel_apply_ddc(const intel_usb_t *usb, const uint8_t *ddc, size_t len);

#endif

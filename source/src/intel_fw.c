// Intel Bluetooth cold-start firmware loader.
// Protocol reference: Linux v6.14, drivers/bluetooth/btintel.c and btusb.c.
#include <stdio.h>
#include <string.h>

#include "intel_fw.h"

#define INTEL_RESET           0xfc01
#define INTEL_READ_VERSION    0xfc05
#define INTEL_SECURE_SEND     0xfc09
#define INTEL_BOOT_PARAMS     0xfc0d
#define INTEL_WRITE_BOOT      0xfc0e
#define INTEL_WRITE_DDC       0xfc8b
#define RSA_HEADER_LEN        644u
#define ECDSA_HEADER_LEN      320u

typedef struct {
    const intel_usb_t *usb;
    bool bootloader;
    bool verified;
} intel_session_t;

static uint16_t le16(const uint8_t *p) {
    return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)le16(p) | (uint32_t)le16(p + 2) << 16;
}

static bool complete(const uint8_t *event, int len, uint16_t opcode) {
    return len >= 6 && event[0] == 0x0e && len == event[1] + 2 && le16(event + 3) == opcode;
}

static int wait_event(intel_session_t *session, uint16_t opcode, uint8_t subevent,
                      uint8_t event[257], uint32_t timeout_ms) {
    for (int i = 0; i < 16; i++) {
        int len = session->usb->receive(session->usb->ctx, session->bootloader, event, 257, timeout_ms);
        if (len < 0) return -1;
        if (len < 2 || len != event[1] + 2) continue;
        if (session->bootloader && len == 7 && event[0] == 0xff && event[2] == 0x06) {
            if (event[3] || event[6]) return -1;
            session->verified = true;
            if (subevent == 0x06) return len;
        }
        if (subevent == 0x02 && len == 9 && event[0] == 0xff && event[2] == 0x02) return len;
        if (opcode && complete(event, len, opcode)) return len;
    }
    return -1;
}

static int request(intel_session_t *session, uint16_t opcode, const uint8_t *command,
                   uint16_t size, uint8_t reply[257]) {
    if (!session->usb->send(session->usb->ctx, opcode == INTEL_SECURE_SEND, command, size)) return -1;
    return wait_event(session, opcode, 0, reply, 2000);
}

bool intel_parse_version(const uint8_t *event, int len, intel_ver_t *out) {
    if (!event || !out || !complete(event, len, INTEL_READ_VERSION) || event[5]) return false;
    intel_ver_t v = {0};

    if (len == 15 && event[6] == 0x37) {
        v.hw_platform = event[6];
        v.hw_variant = event[7];
        v.hw_revision = event[8];
        v.fw_variant = event[9];
        v.fw_revision = event[10];
        v.operational = v.fw_variant == 0x23;
        v.bootloader = v.fw_variant == 0x06;
    } else {
        v.is_tlv = true;
        v.sbe_type = 0xff;
        for (int pos = 6; pos < len;) {
            if (len - pos < 2 || event[pos + 1] > len - pos - 2) return false;
            uint8_t type = event[pos], length = event[pos + 1];
            const uint8_t *value = event + pos + 2;
            if (type == 0x10 && length == 4) v.cnvi_top = le32(value);
            if (type == 0x11 && length == 4) v.cnvr_top = le32(value);
            if (type == 0x12 && length == 4) v.cnvi_bt = le32(value);
            if (type == 0x1c && length == 1) v.img_type = value[0];
            if (type == 0x2e && length == 1) v.limited_cce = value[0];
            if (type == 0x2f && length == 1) v.sbe_type = value[0];
            pos += 2 + length;
        }
        if (!v.img_type) return false;
        v.hw_platform = (uint8_t)(v.cnvi_bt >> 8);
        v.hw_variant = (v.cnvi_bt >> 16) & 0x3f;
        v.operational = v.img_type == 0x03;
        v.bootloader = v.img_type == 0x01;
    }
    *out = v;
    return true;
}

static bool read_version_format(intel_session_t *session, bool tlv, intel_ver_t *version) {
    const uint8_t cmd[] = { 0x05, 0xfc, tlv ? 0x01 : 0x00, 0xff };
    uint8_t event[257];
    int len = request(session, INTEL_READ_VERSION, cmd, tlv ? sizeof(cmd) : 3, event);
    return intel_parse_version(event, len, version);
}

static bool read_version(const intel_usb_t *usb, bool maybe_bootloader, intel_ver_t *version) {
    intel_session_t session = { usb, maybe_bootloader, false };
    return read_version_format(&session, true, version) || read_version_format(&session, false, version);
}

bool intel_read_version(const intel_usb_t *usb, intel_ver_t *version) {
    return read_version(usb, true, version);
}

bool intel_read_boot_params(const intel_usb_t *usb, intel_ver_t *version) {
    intel_session_t session = { usb, true, false };
    if (version->is_tlv && version->hw_variant >= 0x11 && version->hw_variant <= 0x14) {
        // These controllers can report TLV versions, but still choose firmware by legacy revision.
        intel_ver_t legacy;
        if (!read_version_format(&session, false, &legacy) || legacy.is_tlv ||
            !legacy.bootloader || legacy.hw_variant != version->hw_variant) return false;
        *version = legacy;
    }
    if (version->is_tlv) return true;

    const uint8_t cmd[] = { 0x0d, 0xfc, 0x00 };
    uint8_t event[257];
    if (request(&session, INTEL_BOOT_PARAMS, cmd, sizeof(cmd), event) != 28 || event[5]) return false;
    version->dev_revision = le16(event + 9);
    version->limited_cce = event[26];
    return true;
}

static size_t image_header_size(const intel_ver_t *v) {
    if (!v->bootloader || v->hw_platform != 0x37 || v->sbe_type > 1 || v->limited_cce) return 0;
    if (!v->is_tlv && (v->hw_variant == 0x0b || v->hw_variant == 0x0c ||
                       (v->hw_variant >= 0x11 && v->hw_variant <= 0x14)))
        return v->sbe_type == 0 ? RSA_HEADER_LEN : 0;
    // Later multi-stage bootloaders use a different image selection and handoff.
    if (v->is_tlv && v->hw_variant >= 0x17 && v->hw_variant <= 0x1d)
        return RSA_HEADER_LEN + ECDSA_HEADER_LEN;
    return 0;
}

static unsigned filename_id(uint32_t top) {
    unsigned type = top & 0xfff;
    unsigned stepping = (top >> 24) & 0xf;
    unsigned packed = type * 16 + stepping;
    return (packed >> 8) | ((packed & 0xff) << 8);
}

bool intel_fw_paths(const intel_ver_t *v, char *sfi, size_t sfi_len, char *ddc, size_t ddc_len) {
    if (!v || !sfi || !sfi_len || !image_header_size(v)) return false;
    char stem[48];
    if (v->is_tlv) {
        if (!v->cnvi_top || !v->cnvr_top) return false;
        snprintf(stem, sizeof(stem), "intel/ibt-%04x-%04x", filename_id(v->cnvi_top), filename_id(v->cnvr_top));
    } else if (v->hw_variant == 0x0b || v->hw_variant == 0x0c) {
        snprintf(stem, sizeof(stem), "intel/ibt-%u-%u", v->hw_variant, v->dev_revision);
    } else {
        snprintf(stem, sizeof(stem), "intel/ibt-%u-%u-%u", v->hw_variant, v->hw_revision, v->fw_revision);
    }
    size_t needed = strlen(stem) + sizeof(".sfi");
    if (needed > sfi_len || (ddc && needed > ddc_len)) return false;
    snprintf(sfi, sfi_len, "%s.sfi", stem);
    if (ddc) snprintf(ddc, ddc_len, "%s.ddc", stem);
    return true;
}

static bool inspect_image(const intel_ver_t *v, const uint8_t *image, size_t len,
                          size_t *header, uint32_t *boot_address) {
    *header = v ? image_header_size(v) : 0;
    if (!image || !*header || len <= *header || (len - *header) % 4) return false;
    if (le32(image + 8) != 0x00010000) return false;
    if (*header > RSA_HEADER_LEN &&
        (image[RSA_HEADER_LEN] != 0x06 || le32(image + RSA_HEADER_LEN + 8) != 0x00020000))
        return false;

    bool saw_boot_address = false;
    for (size_t pos = *header; pos < len;) {
        if (len - pos < 3 || image[pos + 2] > len - pos - 3) return false;
        if (le16(image + pos) == INTEL_WRITE_BOOT) {
            if (image[pos + 2] < 7 || saw_boot_address) return false;
            *boot_address = le32(image + pos + 3);
            saw_boot_address = true;
        }
        pos += 3 + image[pos + 2];
    }
    return saw_boot_address;
}

bool intel_fw_valid(const intel_ver_t *version, const uint8_t *image, size_t len) {
    size_t header;
    uint32_t boot_address;
    return inspect_image(version, image, len, &header, &boot_address);
}

static bool send_fragment(intel_session_t *session, uint8_t type, const uint8_t *data, size_t len) {
    uint8_t command[256] = { 0x09, 0xfc, 0, type }, reply[257];
    while (len) {
        size_t chunk = len > 252 ? 252 : len;
        command[2] = (uint8_t)(chunk + 1);
        memcpy(command + 4, data, chunk);
        if (request(session, INTEL_SECURE_SEND, command, (uint16_t)(chunk + 4), reply) < 6 || reply[5])
            return false;
        data += chunk;
        len -= chunk;
    }
    return true;
}

bool intel_load(const intel_usb_t *usb, const intel_ver_t *v, const uint8_t *image, size_t len) {
    size_t header;
    uint32_t address;
    if (!inspect_image(v, image, len, &header, &address)) return false;

    intel_session_t session = { usb, true, false };
    bool ecdsa = v->sbe_type == 1;
    const uint8_t *css = image + (ecdsa ? RSA_HEADER_LEN : 0);
    printf("Intel: uploading %s firmware (%zu bytes)...\n", ecdsa ? "ECDSA" : "RSA", len);
    if (!send_fragment(&session, 0x00, css, 128) ||
        !send_fragment(&session, 0x03, css + 128, ecdsa ? 96 : 256) ||
        !send_fragment(&session, 0x02, css + (ecdsa ? 224 : 388), ecdsa ? 96 : 256)) {
        printf("Intel: secure firmware header transfer failed.\n");
        return false;
    }

    size_t batch = header;
    for (size_t pos = header; pos < len;) {
        pos += 3 + image[pos + 2];
        if ((pos - batch) % 4) continue;
        if (!send_fragment(&session, 0x01, image + batch, pos - batch)) {
            printf("Intel: firmware data transfer failed at offset %zu.\n", batch);
            return false;
        }
        batch = pos;
    }

    uint8_t event[257];
    if (!session.verified && wait_event(&session, 0, 0x06, event, 5000) < 0) {
        printf("Intel: firmware verification did not succeed.\n");
        return false;
    }

    const uint8_t reset[] = { 0x01, 0xfc, 8, 0x00, 0x01, 0x00, 0x01,
                              (uint8_t)address, (uint8_t)(address >> 8),
                              (uint8_t)(address >> 16), (uint8_t)(address >> 24) };
    // This reset is acknowledged by the bootup event, not Command Complete.
    if (!usb->send(usb->ctx, false, reset, sizeof(reset)) ||
        wait_event(&session, 0, 0x02, event, 5000) < 0) {
        printf("Intel: controller did not signal firmware bootup.\n");
        return false;
    }
    intel_ver_t after;
    if (!read_version(usb, false, &after) || !after.operational) {
        printf("Intel: controller did not enter operational firmware.\n");
        return false;
    }
    printf("Intel firmware loaded and operational.\n");
    return true;
}

bool intel_ddc_valid(const uint8_t *ddc, size_t len) {
    if (!ddc || !len) return false;
    for (size_t pos = 0; pos < len;) {
        unsigned size = (unsigned)ddc[pos] + 1;
        if (size < 3 || size > 255 || size > len - pos) return false;
        pos += size;
    }
    return true;
}

bool intel_apply_ddc(const intel_usb_t *usb, const uint8_t *ddc, size_t len) {
    if (!intel_ddc_valid(ddc, len)) return false;
    intel_session_t session = { usb, false, false };
    uint8_t cmd[258] = { 0x8b, 0xfc }, reply[257];
    for (size_t pos = 0; pos < len;) {
        unsigned size = (unsigned)ddc[pos] + 1;
        cmd[2] = (uint8_t)size;
        memcpy(cmd + 3, ddc + pos, size);
        if (request(&session, INTEL_WRITE_DDC, cmd, (uint16_t)(size + 3), reply) < 6 || reply[5])
            return false;
        pos += size;
    }
    return true;
}

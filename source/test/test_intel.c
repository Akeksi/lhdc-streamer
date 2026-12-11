// Offline test of Intel firmware parsing and I/O sequencing.
// gcc -O2 -Isrc test/test_intel.c src/intel_fw.c -o test_intel.exe
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "intel_fw.h"

typedef struct {
    bool modern, operational, reject_verification, omit_verification;
    unsigned sbe_type, sends, ddc_writes, resets;
    size_t sent_payload, expected_payload;
    uint8_t event[2][257];
    int event_len[2], pending;
} fake_t;

static uint8_t *queue_event(fake_t *f, int code, int len) {
    assert(f->pending < 2);
    int slot = f->pending++;
    f->event_len[slot] = len;
    uint8_t *evt = f->event[slot];
    memset(evt, 0, len);
    evt[0] = (uint8_t)code;
    evt[1] = (uint8_t)(len - 2);
    return evt;
}

static uint8_t *queue_complete(fake_t *f, uint16_t opcode, int len) {
    uint8_t *reply = queue_event(f, 0x0e, len);
    reply[2] = 1;
    reply[3] = (uint8_t)opcode;
    reply[4] = (uint8_t)(opcode >> 8);
    return reply;
}

static bool fake_send(void *ctx, bool bulk, const uint8_t *cmd, uint16_t len) {
    fake_t *f = ctx;
    assert(!f->pending && len == (unsigned)cmd[2] + 3);
    uint16_t opcode = (uint16_t)(cmd[0] | cmd[1] << 8);
    assert(bulk == (opcode == 0xfc09));
    f->sends++;
    switch (opcode) {
        case 0xfc05:
            if (f->modern || cmd[2]) {
                const uint8_t body[] = {
                    0x10, 4, 0x10, 0x04, 0, 0,
                    0x11, 4, 0x10, 0x04, 0, 1,
                    0x12, 4, 0, 0x37, f->modern ? 0x17 : 0x13, 0,
                    0x1c, 1, f->operational ? 3 : 1,
                    0x2f, 1, (uint8_t)f->sbe_type,
                };
                memcpy(queue_complete(f, opcode, 6 + sizeof(body)) + 6, body, sizeof(body));
            } else {
                const uint8_t version[] = { 0x37, 0x13, 0, f->operational ? 0x23 : 0x06, 4, 0, 0, 0, 0 };
                memcpy(queue_complete(f, opcode, 15) + 6, version, sizeof(version));
            }
            break;
        case 0xfc0d: {
            uint8_t *reply = queue_complete(f, opcode, 28);
            reply[9] = 0x1c;
            reply[10] = 0x01;
            break;
        }
        case 0xfc09:
            assert(len <= 256);
            switch (cmd[3]) {
                case 0:
                    assert(len == 132 && cmd[4] == (f->sbe_type ? 0x06 : 0xaa));
                    break;
                case 3:
                    assert(cmd[4] == 0xbb);
                    break;
                case 2:
                    assert(cmd[4] == 0xcc);
                    break;
                case 1:
                    f->sent_payload += len - 4;
                    if (f->sent_payload == f->expected_payload && !f->omit_verification) {
                        // Verification can arrive on the other endpoint before the last command completes.
                        uint8_t *evt = queue_event(f, 0xff, 7);
                        evt[2] = 0x06;
                        evt[3] = (uint8_t)f->reject_verification;
                        evt[4] = 0x09;
                        evt[5] = 0xfc;
                    }
                    break;
                default:
                    assert(false);
            }
            queue_complete(f, opcode, 6);
            break;
        case 0xfc01:
            assert(len == 11 && cmd[3] == 0 && cmd[4] == 1 && cmd[5] == 0 && cmd[6] == 1);
            assert(memcmp(cmd + 7, "\x78\x56\x34\x12", 4) == 0);
            f->resets++;
            f->operational = true;
            queue_event(f, 0xff, 9)[2] = 0x02;
            break;
        case 0xfc8b:
            assert(cmd[2] == cmd[3] + 1);
            f->ddc_writes++;
            queue_complete(f, opcode, 6);
            break;
        default:
            assert(false);
    }
    return true;
}

static int fake_receive(void *ctx, bool bootloader, uint8_t *event, uint16_t capacity, uint32_t timeout_ms) {
    fake_t *f = ctx;
    (void)timeout_ms;
    if (!f->pending) return -1;
    int len = f->event_len[0];
    assert(capacity >= len);
    memcpy(event, f->event[0], len);
    if (event[0] == 0x0e && event[3] == 0x8b) assert(!bootloader);
    if (--f->pending) {
        f->event_len[0] = f->event_len[1];
        memcpy(f->event[0], f->event[1], f->event_len[0]);
    }
    return len;
}

static void test_load(bool modern, unsigned sbe_type) {
    enum { RSA = 644, DUAL = 964, PAYLOAD = 268 };
    uint8_t image[DUAL + PAYLOAD];
    fake_t fake = { .modern = modern, .sbe_type = sbe_type, .expected_payload = PAYLOAD };
    intel_usb_t usb = { &fake, fake_send, fake_receive };
    intel_ver_t version;
    assert(intel_read_version(&usb, &version) && version.bootloader);
    intel_ver_t invalid = version;
    invalid.hw_variant = 0x1e;
    char unsupported[64];
    assert(!intel_fw_paths(&invalid, unsupported, sizeof(unsupported), NULL, 0));
    assert(intel_read_boot_params(&usb, &version));
    assert(version.is_tlv == modern);
    char sfi[64], ddc[64];
    assert(intel_fw_paths(&version, sfi, sizeof(sfi), ddc, sizeof(ddc)));
    assert(strcmp(sfi, modern ? "intel/ibt-0041-0141.sfi" : "intel/ibt-19-0-4.sfi") == 0);
    assert(strcmp(ddc, modern ? "intel/ibt-0041-0141.ddc" : "intel/ibt-19-0-4.ddc") == 0);

    size_t header = modern ? DUAL : RSA;
    memset(image, 0xaa, sizeof(image));
    memcpy(image + 8, "\x00\x00\x01\x00", 4);
    memset(image + 128, 0xbb, 256);
    memset(image + 388, 0xcc, 256);
    if (modern) {
        image[RSA] = 6;
        memcpy(image + RSA + 8, "\x00\x00\x02\x00", 4);
        memset(image + RSA + 128, 0xbb, 96);
        memset(image + RSA + 224, 0xcc, 96);
    }
    const uint8_t boot_cmd[] = { 0x0e, 0xfc, 7, 0x78, 0x56, 0x34, 0x12, 0, 0, 0 };
    memcpy(image + header, boot_cmd, sizeof(boot_cmd));
    // A 258-byte HCI command straddles the 252-byte USB fragment boundary.
    memcpy(image + header + sizeof(boot_cmd), "\x10\xfc\xff", 3);
    size_t len = header + PAYLOAD;
    assert(intel_fw_valid(&version, image, len));
    assert(!intel_fw_valid(&version, image, len - 1));
    unsigned sends = fake.sends;
    assert(!intel_load(&usb, &version, image, len - 4));
    assert(fake.sends == sends);
    assert(intel_load(&usb, &version, image, len));
    assert(fake.resets == 1 && fake.sent_payload == PAYLOAD);

    const uint8_t ddc_data[] = { 3, 0x01, 0x02, 0x03, 2, 0xaa, 0xbb };
    assert(!intel_apply_ddc(&usb, ddc_data, sizeof(ddc_data) - 1) && !fake.ddc_writes);
    assert(intel_apply_ddc(&usb, ddc_data, sizeof(ddc_data)) && fake.ddc_writes == 2);

    fake.operational = false;
    fake.sent_payload = 0;
    fake.reject_verification = true;
    assert(!intel_load(&usb, &version, image, len) && fake.resets == 1);
    fake.pending = 0;
    fake.sent_payload = 0;
    fake.omit_verification = true;
    assert(!intel_load(&usb, &version, image, len) && fake.resets == 1);
}

int main(void) {
    const uint8_t truncated_version[] = { 0x0e, 6, 1, 0x05, 0xfc, 0, 0x1c, 1 };
    intel_ver_t version;
    assert(!intel_parse_version(truncated_version, sizeof(truncated_version), &version));
    test_load(false, 0);
    test_load(true, 0);
    test_load(true, 1);
    puts("test_intel: ALL PASSED");
    return 0;
}

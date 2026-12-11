// Control channel of OPPO / OnePlus / realme earbuds: battery, noise control (ANC),
// hi-res codec and game mode. Classic RFCOMM, vendor service UUID
// 0000079a-d102-11e1-9b23-00025b00a5a5. Protocol as implemented by Gadgetbridge
// (OppoHeadphonesSupport, AGPL; re-implemented here from its description, no code copied).
#ifndef OPPO_CTRL_H
#define OPPO_CTRL_H

#include <stdbool.h>
#include "bluetooth.h"

// Call once after rfcomm_init().
void oppo_init(void);

// The buds are connected (A2DP): open the control channel after a short delay.
void oppo_connect(const bd_addr_t addr);

// The buds disconnected.
void oppo_disconnected(void);

// Run a text command on the Bluetooth thread, e.g. "anc on", "anc off",
// "anc transparency", "anc 0x10", "battery", "hires on", "game off", "status".
// Writes a one-line answer into reply (may be NULL).
void oppo_command(const char *cmd, char *reply, int reply_len);

// One line with everything known (battery, ANC, ...).
void oppo_status_line(char *out, int out_len);

// Snapshot of what is known; -1 = unknown.
bool oppo_case_is_old(void);   // the case level is a remembered one, not current
void oppo_get_info(int batt[3], bool charging[3], int *anc, int *hires, int *game, bool *open);

#endif

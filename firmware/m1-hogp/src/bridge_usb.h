/* SPDX-License-Identifier: LicenseRef-Nordic-5-Clause */
#ifndef BRIDGE_USB_H
#define BRIDGE_USB_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* Call once, after Bluetooth initialization and settings_load(). */
int bridge_usb_init(void);
/* BT Remote ID2 keyboard8 / ID1 mouse4 -> USB without report IDs.
 * False means invalid, USB unavailable, release barrier, or bounded queue full.
 * Overflow never evicts an accepted report; an emergency neutral report is
 * scheduled on overflow so a rejected release cannot leave a stuck key/button.
 */
bool bridge_usb_forward(uint8_t report_id, const uint8_t *data, size_t len);
/* Six digits (including leading zeroes), 12 atomic reports; no Enter. */
int bridge_usb_passkey(unsigned int key);
/* Nonblocking: discard unsent input and prioritize neutral keyboard/mouse.
 * An already accepted USB transfer cannot be withdrawn. */
void bridge_usb_release(void);
#endif

/*
 * Copyright (c) 2018 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 *
 * Bounded BT Remote -> legacy Zephyr USB HID leaf. Based on the upstream
 * application's completion-driven serializer; no UART/vendor input path.
 */
#include "bridge_usb.h"
#include <errno.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/usb/usb_device.h>
#include <zephyr/usb/class/usb_hid.h>

#define QUEUE_CAP 32U
#define KEYBOARD 0U
#define MOUSE 1U
#define REPORT_PROTOCOL 1U

/* No Report ID items. Keyboard: modifiers, reserved, six usages; LED output.
 * Mouse: three buttons, signed relative X/Y/wheel (wheel omitted in Boot).
 */
static const uint8_t keyboard_desc[] = {
    0x05,0x01,0x09,0x06,0xa1,0x01,0x05,0x07,0x19,0xe0,0x29,0xe7,
    0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x08,0x81,0x02,
    0x75,0x08,0x95,0x01,0x81,0x03,
    0x05,0x08,0x19,0x01,0x29,0x05,0x75,0x01,0x95,0x05,0x91,0x02,
    0x75,0x03,0x95,0x01,0x91,0x03,
    0x05,0x07,0x19,0x00,0x29,0xdd,0x15,0x00,0x25,0xdd,
    0x75,0x08,0x95,0x06,0x81,0x00,0xc0
};
static const uint8_t mouse_desc[] = {
    0x05,0x01,0x09,0x02,0xa1,0x01,0x09,0x01,0xa1,0x00,
    0x05,0x09,0x19,0x01,0x29,0x03,0x15,0x00,0x25,0x01,
    0x75,0x01,0x95,0x03,0x81,0x02,0x75,0x05,0x95,0x01,0x81,0x03,
    0x05,0x01,0x09,0x30,0x09,0x31,0x09,0x38,0x15,0x80,0x25,0x7f,
    0x75,0x08,0x95,0x03,0x81,0x06,0xc0,0xc0
};

struct interface_state {
    const struct device *dev;
    uint8_t queue[QUEUE_CAP][8];
    unsigned int head, count;
    unsigned int generation;
    uint8_t protocol;
    uint8_t current[8];
    uint8_t control[8];
    uint8_t leds;
    bool flight;
    bool release_pending;
};
static struct interface_state interfaces[2];
static struct k_spinlock state_lock;
static bool configured, suspended, initialized;
static void transmit(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(tx_work, transmit);

/* Every state access is locked. Only this work item calls the USB driver, and
 * never while holding the spinlock (USB drivers can acquire kernel locks).
 * A generation tags the snapshot across that unlocked call: reset/release may
 * invalidate queued data without popping a new generation's neutral report.
 */
static void kick(void)
{
    (void)k_work_reschedule(&tx_work, K_NO_WAIT);
}

static unsigned int report_size(unsigned int index, uint8_t protocol)
{
    return index == KEYBOARD ? 8U : (protocol == REPORT_PROTOCOL ? 4U : 3U);
}

static int interface_index(const struct device *dev)
{
    for (unsigned int i = 0; i < 2; ++i) {
        if (interfaces[i].dev == dev) {
            return (int)i;
        }
    }
    return -1;
}

static void transmit(struct k_work *work)
{
    bool retry = false;
    (void)work;
    for (unsigned int i = 0; i < 2; ++i) {
        uint8_t report[8] = {0};
        unsigned int generation, size;
        bool neutral;
        struct interface_state *s = &interfaces[i];
        k_spinlock_key_t lock = k_spin_lock(&state_lock);
        if (!configured || suspended || s->flight ||
            (!s->count && !s->release_pending)) {
            k_spin_unlock(&state_lock, lock);
            continue;
        }
        neutral = s->count == 0;
        if (!neutral) {
            memcpy(report, s->queue[s->head], sizeof(report));
        }
        size = report_size(i, s->protocol);
        /* Bits above the three declared buttons are padding in either mode. */
        if (i == MOUSE) {
            report[0] &= 7U;
        }
        generation = s->generation;
        s->flight = true;
        k_spin_unlock(&state_lock, lock);

        /* NULL avoids treating an ambiguous short successful write as retryable:
         * retrying a successful relative movement would duplicate movement.
         * Legacy hid_int_ep_write copies the complete <=8-byte packet or fails.
         */
        int err = hid_int_ep_write(s->dev, report, size, NULL);

        lock = k_spin_lock(&state_lock);
        if (err) {
            s->flight = false;
        }
        if (!err && generation == s->generation) {
            memcpy(s->current, report, sizeof(report));
            if (i == MOUSE) {
                /* GET_REPORT must never replay relative motion. */
                memset(&s->current[1], 0, 7);
            }
            if (neutral) {
                s->release_pending = false;
            } else {
                s->head = (s->head + 1U) % QUEUE_CAP;
                --s->count;
            }
        }
        /* Also covers a completion callback delivered before write returned. */
        if (configured && !suspended && !s->flight &&
            (s->count || s->release_pending)) {
            retry = true;
        }
        k_spin_unlock(&state_lock, lock);
    }
    if (retry) {
        (void)k_work_reschedule(&tx_work, K_MSEC(2));
    }
}

static void in_ready(const struct device *dev)
{
    k_spinlock_key_t lock = k_spin_lock(&state_lock);
    int i = interface_index(dev);
    if (i >= 0) {
        interfaces[i].flight = false;
    }
    k_spin_unlock(&state_lock, lock);
    kick();
}

static void protocol_change(const struct device *dev, uint8_t protocol)
{
    k_spinlock_key_t lock = k_spin_lock(&state_lock);
    int i = interface_index(dev);
    if (i >= 0 && protocol <= REPORT_PROTOCOL) {
        interfaces[i].protocol = protocol;
    }
    k_spin_unlock(&state_lock, lock);
}

static int get_report(const struct device *dev, struct usb_setup_packet *setup,
                      int32_t *len, uint8_t **data)
{
    if (!setup || !len || !data || (setup->wValue & 0xffU)) {
        return -ENOTSUP;
    }
    k_spinlock_key_t lock = k_spin_lock(&state_lock);
    int i = interface_index(dev);
    unsigned int type = setup->wValue >> 8;
    if (i < 0 || (type != 1U && !(i == 0 && type == 2U))) {
        k_spin_unlock(&state_lock, lock);
        return -ENOTSUP;
    }
    struct interface_state *s = &interfaces[i];
    unsigned int size = type == 2U ? 1U : report_size((unsigned int)i, s->protocol);
    memcpy(s->control, s->current, sizeof(s->control));
    if (type == 2U) {
        s->control[0] = s->leds;
    }
    *len = (int32_t)(setup->wLength < size ? setup->wLength : size);
    *data = s->control;
    k_spin_unlock(&state_lock, lock);
    return 0;
}

static int set_report(const struct device *dev, struct usb_setup_packet *setup,
                      int32_t *len, uint8_t **data)
{
    if (!setup || !len || !data || !*data || setup->wValue != 0x0200U ||
        setup->wLength != 1U || *len != 1) {
        return -ENOTSUP;
    }
    k_spinlock_key_t lock = k_spin_lock(&state_lock);
    int i = interface_index(dev);
    if (i == KEYBOARD) {
        interfaces[KEYBOARD].leds = **data & 0x1fU;
    }
    k_spin_unlock(&state_lock, lock);
    return i == KEYBOARD ? 0 : -ENOTSUP;
}

static const struct hid_ops operations = {
    .get_report = get_report,
    .set_report = set_report,
    .protocol_change = protocol_change,
    .int_in_ready = in_ready,
};

/* Caller holds state_lock. Preserve in-flight ownership on BLE release; USB
 * reset/disconnect separately clears it because the controller cancels the EP.
 */
static void neutralize(struct interface_state *s)
{
    s->head = 0;
    s->count = 0;
    ++s->generation;
    s->release_pending = true;
    memset(s->current, 0, sizeof(s->current));
}

static void usb_status(enum usb_dc_status_code status, const uint8_t *param)
{
    (void)param;
    k_spinlock_key_t lock = k_spin_lock(&state_lock);
    switch (status) {
    case USB_DC_CONFIGURED:
        configured = true;
        suspended = false;
        break;
    case USB_DC_SUSPEND:
        suspended = true;
        break;
    case USB_DC_RESUME:
        suspended = false;
        break;
    case USB_DC_RESET:
    case USB_DC_DISCONNECTED:
    case USB_DC_ERROR:
        configured = false;
        suspended = false;
        for (unsigned int i = 0; i < 2; ++i) {
            neutralize(&interfaces[i]);
            interfaces[i].flight = false;
            interfaces[i].protocol = REPORT_PROTOCOL;
            interfaces[i].leds = 0;
        }
        break;
    default:
        break;
    }
    k_spin_unlock(&state_lock, lock);
    kick();
}

int bridge_usb_init(void)
{
    if (initialized) {
        return -EALREADY;
    }
    interfaces[KEYBOARD].dev = device_get_binding("HID_0");
    interfaces[MOUSE].dev = device_get_binding("HID_1");
    for (unsigned int i = 0; i < 2; ++i) {
        if (!interfaces[i].dev || !device_is_ready(interfaces[i].dev)) {
            return -ENODEV;
        }
    }
    for (unsigned int i = 0; i < 2; ++i) {
        struct interface_state *s = &interfaces[i];
        s->protocol = REPORT_PROTOCOL;
        s->release_pending = true;
        usb_hid_register_device(s->dev, i == KEYBOARD ? keyboard_desc : mouse_desc,
                                i == KEYBOARD ? sizeof(keyboard_desc) : sizeof(mouse_desc),
                                &operations);
        /* HID protocol codes 1=keyboard, 2=mouse; CONFIG_USB_HID_BOOT_PROTOCOL
         * supplies bInterfaceSubClass=Boot in the legacy class driver.
         */
        int err = usb_hid_set_proto_code(s->dev, (uint8_t)(i + 1U));
        if (err) {
            return err;
        }
        err = usb_hid_init(s->dev);
        if (err) {
            return err;
        }
    }
    int err = usb_enable(usb_status);
    if (!err) {
        initialized = true;
    }
    return err;
}

/* Caller holds state_lock and has reserved capacity. */
static void append(struct interface_state *s, const uint8_t *data, size_t len)
{
    unsigned int tail = (s->head + s->count) % QUEUE_CAP;
    memset(s->queue[tail], 0, 8);
    memcpy(s->queue[tail], data, len);
    ++s->count;
}

bool bridge_usb_forward(uint8_t report_id, const uint8_t *data, size_t len)
{
    unsigned int i;
    if (!data) {
        return false;
    }
    if (report_id == 2U && len == 8U) {
        i = KEYBOARD;
    } else if (report_id == 1U && len == 4U) {
        i = MOUSE;
    } else {
        return false;
    }
    k_spinlock_key_t lock = k_spin_lock(&state_lock);
    struct interface_state *s = &interfaces[i];
    bool accepted = configured && !suspended && !s->release_pending;
    if (accepted && s->count == QUEUE_CAP) {
        /* Don't evict a press/release or silently lose a rejected release.
         * Drain accepted FIFO, then force neutral before accepting new input.
         */
        s->release_pending = true;
        accepted = false;
    }
    if (accepted) {
        append(s, data, len);
    }
    k_spin_unlock(&state_lock, lock);
    kick();
    return accepted;
}

int bridge_usb_passkey(unsigned int key)
{
    if (key > 999999U) {
        return -EINVAL;
    }
    uint8_t reports[12][8] = {{0}};
    for (unsigned int digit = 6; digit > 0; --digit) {
        unsigned int value = key % 10U;
        key /= 10U;
        reports[(digit - 1U) * 2U][2] = value ? (uint8_t)(0x1dU + value) : 0x27U;
    }
    k_spinlock_key_t lock = k_spin_lock(&state_lock);
    struct interface_state *s = &interfaces[KEYBOARD];
    int err = 0;
    if (!configured || suspended) {
        err = -ENODEV;
    } else if (s->release_pending) {
        err = -EAGAIN;
    } else if (QUEUE_CAP - s->count < 12U) {
        err = -ENOSPC;
    } else {
        for (unsigned int i = 0; i < 12; ++i) {
            append(s, reports[i], 8);
        }
    }
    k_spin_unlock(&state_lock, lock);
    if (!err) {
        kick();
    }
    return err;
}

void bridge_usb_release(void)
{
    k_spinlock_key_t lock = k_spin_lock(&state_lock);
    for (unsigned int i = 0; i < 2; ++i) {
        neutralize(&interfaces[i]);
    }
    k_spin_unlock(&state_lock, lock);
    kick();
}

/*
 * Copyright (c) 2018 Nordic Semiconductor ASA
 * Based on hirosatosou/roba-ble-hid-bridge, a Nordic central_hids derivative.
 * XIAO Sense / fixed BT Remote profile port.
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/settings/settings.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/uuid.h>
#include <bluetooth/gatt_dm.h>
#include <bluetooth/scan.h>
#include <bluetooth/services/hogp.h>
#include "bridge_usb.h"
#include "security_policy.h"

static struct bt_hogp hogp;
static struct bt_conn *default_conn;
static struct k_spinlock conn_lock;
K_MUTEX_DEFINE(client_lock);
static atomic_t secured, discovering, received_reports, link_up, fault_code;
static atomic_t activity_at, session, passkey_value, passkey_session;
static bool passkey_queued;
static unsigned bond_waits;
static const struct gpio_dt_spec red = GPIO_DT_SPEC_GET(DT_NODELABEL(led0), gpios);
static const struct gpio_dt_spec green = GPIO_DT_SPEC_GET(DT_NODELABEL(led1), gpios);
static const struct gpio_dt_spec blue = GPIO_DT_SPEC_GET(DT_NODELABEL(led2), gpios);

static struct bt_conn *current_conn(void)
{
    k_spinlock_key_t key = k_spin_lock(&conn_lock);
    struct bt_conn *conn = default_conn ? bt_conn_ref(default_conn) : NULL;
    k_spin_unlock(&conn_lock, key);
    return conn;
}
static bool is_current(struct bt_conn *conn)
{
    k_spinlock_key_t key = k_spin_lock(&conn_lock);
    bool same = conn && conn == default_conn;
    k_spin_unlock(&conn_lock, key);
    return same;
}
static void fail(unsigned code)
{
    atomic_cas(&fault_code, 0, code);
    struct bt_conn *conn = current_conn();
    if (conn) {
        bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
        bt_conn_unref(conn);
    }
}

/* Blue=link; green blinks after security, solid after BOTH input reports;
 * red pulses on reports, or counts the first fault in each five-second frame. */
static void status_work_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(status_work, status_work_fn);
static void status_work_fn(struct k_work *work)
{
    uint32_t now = k_uptime_get_32(), phase = now % 5000U;
    unsigned code = atomic_get(&fault_code);
    bool error_on = code && phase < code * 300U && phase % 300U < 150U;
    bool activity = atomic_get(&activity_at) &&
        (uint32_t)(now - (uint32_t)atomic_get(&activity_at)) < 100U;
    gpio_pin_set_dt(&blue, atomic_get(&link_up) ? true : now % 1000U < 100U);
    gpio_pin_set_dt(&green, atomic_get(&received_reports) == 3 ? true :
                    (atomic_get(&secured) && now % 600U < 100U));
    gpio_pin_set_dt(&red, error_on || activity);
    k_work_reschedule(&status_work, K_MSEC(50));
}
static void scan_restart_work_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(scan_restart_work, scan_restart_work_fn);
static void scan_restart_work_fn(struct k_work *work)
{
    struct bt_conn *conn = current_conn();
    if (conn) { bt_conn_unref(conn); return; }
    int err = bt_scan_start(BT_SCAN_TYPE_SCAN_ACTIVE);
    if (err && err != -EALREADY) {
        atomic_cas(&fault_code, 0, 1);
        k_work_reschedule(&scan_restart_work, K_SECONDS(1));
    }
}
static void setup_timeout_fn(struct k_work *work)
{
    if (atomic_get(&received_reports) != 3 && atomic_get(&link_up)) fail(7);
}
static K_WORK_DELAYABLE_DEFINE(setup_timeout, setup_timeout_fn);

/* Display-only MITM-protected pairing: USB types six digits into iPad Notes.
 * User enters the random code on iPhone. No fixed PIN or auto-confirmation. */
static void passkey_work_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(passkey_work, passkey_work_fn);
static void passkey_work_fn(struct k_work *work)
{
    if (!atomic_get(&link_up) || atomic_get(&passkey_session) != atomic_get(&session)
        || passkey_queued) return;
    int err = bridge_usb_passkey((unsigned)atomic_get(&passkey_value));
    if (!err) passkey_queued = true;
    else if (err == -EAGAIN || err == -ENOSPC || err == -ENODEV)
        k_work_reschedule(&passkey_work, K_MSEC(200));
    else fail(2);
}
static void passkey_display(struct bt_conn *conn, unsigned int passkey)
{
    if (!is_current(conn)) { bt_conn_auth_cancel(conn); return; }
    atomic_set(&passkey_value, passkey);
    atomic_set(&passkey_session, atomic_get(&session));
    passkey_queued = false;
    k_work_reschedule(&passkey_work, K_NO_WAIT);
}
static void auth_cancel(struct bt_conn *conn)
{
    if (is_current(conn)) { k_work_cancel_delayable(&passkey_work); fail(2); }
}
static const struct bt_conn_auth_cb auth_callbacks = {
    .passkey_display = passkey_display, .cancel = auth_cancel,
};
struct bond_query { const bt_addr_le_t *addr; bool found; };
static void find_bond(const struct bt_bond_info *info, void *data)
{
    struct bond_query *query = data;
    if (bt_addr_le_eq(&info->addr, query->addr)) query->found = true;
}
static bool authenticated_bond(struct bt_conn *conn)
{
    struct bond_query query = { .addr = bt_conn_get_dst(conn), .found = false };
    bt_foreach_bond(BT_ID_DEFAULT, find_bond, &query);
    return bridge_security_ready(bt_conn_get_security(conn),
                                 bt_conn_enc_key_size(conn), query.found);
}
static void gatt_discover(struct bt_conn *conn);
static void security_work_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(security_work, security_work_fn);
static void security_work_fn(struct k_work *work)
{
    struct bt_conn *conn = current_conn();
    if (!conn) return;
    if (authenticated_bond(conn)) {
        atomic_set(&secured, 1);
        if (atomic_cas(&discovering, 0, 1)) gatt_discover(conn);
    } else if (bt_conn_get_security(conn) >= BT_SECURITY_L4 && bond_waits++ < 20) {
        /* Bond notification/settings can arrive just after encryption. */
        k_work_reschedule(&security_work, K_MSEC(100));
    } else fail(2);
    bt_conn_unref(conn);
}
static void pairing_complete(struct bt_conn *conn, bool bonded)
{
    if (!is_current(conn)) return;
    if (!bonded) { fail(2); return; }
    if (bt_conn_get_security(conn) >= BT_SECURITY_L4)
        k_work_reschedule(&security_work, K_NO_WAIT);
}
static void pairing_failed(struct bt_conn *conn, enum bt_security_err reason)
{
    if (is_current(conn)) fail(2);
}
static struct bt_conn_auth_info_cb auth_info_callbacks = {
    .pairing_complete = pairing_complete, .pairing_failed = pairing_failed,
};
static void security_changed(struct bt_conn *conn, bt_security_t level,
                             enum bt_security_err err)
{
    if (!is_current(conn)) return;
    if (err || level < BT_SECURITY_L4) {
        atomic_clear(&secured); fail(2); return;
    }
    k_work_reschedule(&security_work, K_NO_WAIT);
}

/* roBa/Nordic discovery retained. Enumerate primary services and compare the
 * returned UUID canonically, rather than depend on service-request UUID width.
 * No HID Remapper DIS-first discovery, UUID patch or report-type patch used. */
static void discovery_completed_cb(struct bt_gatt_dm *dm, void *context)
{
    struct bt_conn *conn = bt_gatt_dm_conn_get(dm);
    const struct bt_gatt_dm_attr *attr = bt_gatt_dm_service_get(dm);
    const struct bt_gatt_service_val *svc = bt_gatt_dm_attr_service_val(attr);
    if (!is_current(conn) || !atomic_get(&secured) || !authenticated_bond(conn)) {
        bt_gatt_dm_data_release(dm); return;
    }
    if (bt_uuid_cmp(svc->uuid, BT_UUID_HIDS)) {
        int err = bt_gatt_dm_data_release(dm);
        if (!err) err = bt_gatt_dm_continue(dm, NULL);
        if (err) fail(3);
        return;
    }
    k_mutex_lock(&client_lock, K_FOREVER);
    int err = bt_hogp_handles_assign(dm, &hogp);
    k_mutex_unlock(&client_lock);
    int release_err = bt_gatt_dm_data_release(dm);
    if (err || release_err) fail(4);
}
static void discovery_service_not_found_cb(struct bt_conn *conn, void *context)
{
    if (is_current(conn)) fail(3);
}
static void discovery_error_found_cb(struct bt_conn *conn, int err, void *context)
{
    if (is_current(conn)) fail(3);
}
static const struct bt_gatt_dm_cb discovery_callbacks = {
    .completed = discovery_completed_cb,
    .service_not_found = discovery_service_not_found_cb,
    .error_found = discovery_error_found_cb,
};
static void gatt_discover(struct bt_conn *conn)
{
    if (!is_current(conn) || !authenticated_bond(conn)) { fail(2); return; }
    if (bt_gatt_dm_start(conn, NULL, &discovery_callbacks, NULL)) fail(3);
}
static uint8_t hogp_notify_cb(struct bt_hogp *client, struct bt_hogp_rep_info *rep,
                              uint8_t err, const uint8_t *data)
{
    if (!is_current(bt_hogp_conn(client)) || !atomic_get(&secured))
        return BT_GATT_ITER_STOP;
    if (err || !data) { fail(6); return BT_GATT_ITER_STOP; }
    uint8_t id = bt_hogp_rep_id(rep);
    size_t len = bt_hogp_rep_size(rep);
    if (!bridge_report_valid(id, len)) { fail(6); return BT_GATT_ITER_STOP; }
    atomic_or(&received_reports, id == 1 ? 1 : 2);
    atomic_set(&activity_at, k_uptime_get_32());
    if (atomic_get(&received_reports) == 3) k_work_cancel_delayable(&setup_timeout);
    if (!bridge_usb_forward(id, data, len)) { fail(8); return BT_GATT_ITER_STOP; }
    return BT_GATT_ITER_CONTINUE;
}
static void hids_on_ready(struct k_work *work);
static K_WORK_DEFINE(hids_ready_work, hids_on_ready);
static void hogp_ready_cb(struct bt_hogp *client)
{
    if (is_current(bt_hogp_conn(client))) k_work_submit(&hids_ready_work);
}
static void hids_on_ready(struct k_work *work)
{
    struct bt_conn *conn = current_conn();
    if (!conn) return;
    k_mutex_lock(&client_lock, K_FOREVER);
    if (!is_current(conn) || !authenticated_bond(conn) || !bt_hogp_ready_check(&hogp)
        || bt_hogp_conn(&hogp) != conn) {
        k_mutex_unlock(&client_lock); bt_conn_unref(conn); fail(2); return;
    }
    struct bt_hogp_rep_info *rep = NULL;
    unsigned found = 0;
    bool error = false;
    while ((rep = bt_hogp_rep_next(&hogp, rep))) {
        uint8_t id = bt_hogp_rep_id(rep);
        if (bt_hogp_rep_type(rep) != BT_HIDS_REPORT_TYPE_INPUT || (id != 1 && id != 2))
            continue;
        unsigned bit = id == 1 ? 1 : 2;
        if ((found & bit) || bt_hogp_rep_subscribe(&hogp, rep, hogp_notify_cb)) {
            error = true; break;
        }
        found |= bit;
    }
    k_mutex_unlock(&client_lock);
    bt_conn_unref(conn);
    if (error || found != 3) fail(5);
    /* Queued CCC writes are not confirmed subscriptions. Both actual input
     * notifications must arrive before green is solid. */
}
static void hogp_prep_fail_cb(struct bt_hogp *client, int err)
{
    if (is_current(bt_hogp_conn(client))) fail(4);
}
static const struct bt_hogp_init_params hogp_init_params = {
    .ready_cb = hogp_ready_cb, .prep_error_cb = hogp_prep_fail_cb,
};
static void connected(struct bt_conn *conn, uint8_t conn_err)
{
    if (!is_current(conn)) { bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN); return; }
    if (conn_err) {
        k_spinlock_key_t key = k_spin_lock(&conn_lock);
        default_conn = NULL;
        k_spin_unlock(&conn_lock, key);
        bt_conn_unref(conn);
        k_work_reschedule(&scan_restart_work, K_SECONDS(1)); return;
    }
    atomic_set(&link_up, 1); atomic_inc(&session);
    atomic_clear(&secured); atomic_clear(&discovering); atomic_clear(&received_reports);
    bond_waits = 0; passkey_queued = false;
    k_work_reschedule(&setup_timeout, K_SECONDS(60));
    int err = bt_conn_set_security(conn, BT_SECURITY_L4);
    if (err) fail(2); /* Never discover after a failed security request. */
    else if (bt_conn_get_security(conn) >= BT_SECURITY_L4)
        k_work_reschedule(&security_work, K_NO_WAIT);
}
static void disconnected(struct bt_conn *conn, uint8_t reason)
{
    if (!is_current(conn)) return;
    k_spinlock_key_t key = k_spin_lock(&conn_lock);
    default_conn = NULL;
    k_spin_unlock(&conn_lock, key);
    atomic_inc(&session);
    atomic_clear(&link_up); atomic_clear(&secured);
    atomic_clear(&discovering); atomic_clear(&received_reports);
    k_work_cancel_delayable(&passkey_work);
    k_work_cancel_delayable(&security_work);
    k_work_cancel_delayable(&setup_timeout);
    k_mutex_lock(&client_lock, K_FOREVER);
    if (bt_hogp_assign_check(&hogp)) bt_hogp_release(&hogp);
    k_mutex_unlock(&client_lock);
    bridge_usb_release();
    bt_conn_unref(conn);
    k_work_reschedule(&scan_restart_work, K_SECONDS(1));
}
BT_CONN_CB_DEFINE(conn_callbacks) = {
    .connected = connected, .disconnected = disconnected, .security_changed = security_changed,
};
static void scan_filter_match(struct bt_scan_device_info *info,
                              struct bt_scan_filter_match *match, bool connectable)
{
    /* Nordic scan module connects; no roBa name/layout filter. */
}
static void scan_connecting_error(struct bt_scan_device_info *info)
{
    atomic_cas(&fault_code, 0, 1);
    k_work_reschedule(&scan_restart_work, K_SECONDS(1));
}
static void scan_connecting(struct bt_scan_device_info *info, struct bt_conn *conn)
{
    k_spinlock_key_t key = k_spin_lock(&conn_lock);
    if (!default_conn) default_conn = bt_conn_ref(conn);
    k_spin_unlock(&conn_lock, key);
}
BT_SCAN_CB_INIT(scan_cb, scan_filter_match, NULL, scan_connecting_error, scan_connecting);

int main(void)
{
    const struct gpio_dt_spec *leds[] = { &red, &green, &blue };
    for (size_t i = 0; i < ARRAY_SIZE(leds); ++i) {
        if (!gpio_is_ready_dt(leds[i]) || gpio_pin_configure_dt(leds[i], GPIO_OUTPUT_INACTIVE))
            return -ENODEV;
    }
    k_work_reschedule(&status_work, K_NO_WAIT);
    int err = bt_hogp_init(&hogp, &hogp_init_params);
    if (!err) err = bt_conn_auth_cb_register(&auth_callbacks);
    if (!err) err = bt_conn_auth_info_cb_register(&auth_info_callbacks);
    if (!err) err = bt_enable(NULL);
    if (!err) err = settings_load();
    if (!err) err = bridge_usb_init();
    if (err) { atomic_set(&fault_code, 8); return err; }
    /* New bonds require user-entered passkey and L4; never auto-confirm. */
    bt_set_bondable(true);
    struct bt_scan_init_param scan_init_param = {
        .connect_if_match = 1, .scan_param = NULL, .conn_param = BT_LE_CONN_PARAM_DEFAULT,
    };
    bt_scan_init(&scan_init_param);
    bt_scan_cb_register(&scan_cb);
    err = bt_scan_filter_add(BT_SCAN_FILTER_TYPE_UUID, BT_UUID_HIDS);
    if (!err) err = bt_scan_filter_enable(BT_SCAN_UUID_FILTER, false);
    if (err) { atomic_set(&fault_code, 1); return err; }
    k_work_reschedule(&scan_restart_work, K_MSEC(500));
    return 0;
}

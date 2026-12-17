# USB leaf native verification

Run from repository root:

```
python tests/usb/verify.py
```

Uses GCC (or `CC`), `-static -pthread`, strict C11 warnings as errors. Includes
`firmware/m1-hogp/src/bridge_usb.c` directly, with minimal native device/kernel
and endpoint shims. `hid_ops` and HID function declarations come from the exact
NCS 2.9.3 header `docs/usb_hid-sdk.h`, not a duplicate API. Runs five independent
executions, including a real concurrent producer thread. Any assertion, build
failure, nonzero exit or timeout fails the script. Success ends `USB_NATIVE_PASS`.
No binary is retained in the repository.

Checks actual report descriptors and conversion, per-interface Boot/Report
switching, GET_REPORT and keyboard LED SET_REPORT, invalid inputs, initialization
order, independent bounded queues, busy/error retries without relative-motion
duplication, early completion, atomic 12-report passkeys (leading zeroes; no Enter),
queue-full emergency neutral reports, release/reset during a driver call,
suspend/resume, reconnect queue flushing and concurrent BLE-like production.

## Integration contract (parent-owned configuration)

- Exactly two legacy HID instances, `HID_0` keyboard and `HID_1` mouse.
- Enable legacy USB HID Boot protocol (`CONFIG_USB_HID_BOOT_PROTOCOL=y`).
  `usb_hid_set_proto_code` selects interface protocol 1/2 before `usb_hid_init`.
  Both application protocol states start in Report mode and reset to Report.
- Interrupt IN endpoint maximum packet size at least 8 bytes; no CDC/UART/vendor
  interface. Enable USB explicitly, not at boot.
- Add `bridge_usb.c` to application build. Call `bridge_usb_init()` once after
  Bluetooth initialization and settings loading. Init propagates all errors.
- Source -> destination: BT Remote ID2/body8 -> USB keyboard/body8;
  ID1/body4 -> USB mouse/body4 in Report, body3 in Boot. USB has no report IDs.
- Forward returns false when USB is unavailable/suspended, a neutral barrier is
  pending, input is invalid, or its interface queue is full. Full queues retain
  all accepted reports and automatically send neutral after draining; rejected
  new input is not replayed. Mouse motion is never merged or retried on success.
- Passkey returns `-ENODEV`, `-EAGAIN` (neutral barrier), `-ENOSPC`, or `-EINVAL`
  without enqueuing a partial code. Parent must handle/report these errors.
- BLE disconnect calls nonblocking `bridge_usb_release()`. Unsent reports are
  canceled and neutral follows any in-flight transfer. Initial enumeration and
  USB reconnect also require neutral reports before accepting new input.

Native mocks do not prove USB enumeration, endpoint callback ordering on real
hardware, BIOS Boot support, or target firmware compilation. Those remain the
parent's NCS build and subsequent device tests. No hardware tests performed.

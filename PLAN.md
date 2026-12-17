# Plan: roBa base -> XIAO Sense -> BT Remote

Base: hirosatosou/roba-ble-hid-bridge@5bbc2ff3227ec662261db80054d820d312d5cd76. Fixed phone source specification jqssun/darwin-bt-remote@e64cae983b8816e7e2f067e79025ffc49faf7e2d (keyboard ID2, 8-byte body; relative mouse ID1, 4-byte body). No HID Remapper source used in build.

Acceptance: one GitHub Actions UF2, official xiao_ble/nrf52840/sense target, Nordic HOGP retained, security >= L4 plus known bond before discovery, keyboard/mouse subscribed, separate USB boot keyboard/mouse interfaces, no WebHID/jumper, LEDs identify milestones, UF2 excludes bootloader/settings. Real hardware subscription is a subsequent user test, not provable by CI.

Parent owns main.c, app config, board overlay/layout, build scripts, top gates and delivery. Independent USB leaf owns only bridge_usb.c/.h and usb tests; no shared writers.

USB leaf contract:
- int bridge_usb_init(void): register two existing Zephyr legacy USB HID instances, boot keyboard and boot mouse; call usb_enable after registering. Parent calls after bt_enable/settings_load.
- bool bridge_usb_forward(uint8_t report_id,const uint8_t *data,size_t len): accept BT Remote ID2 length8 and ID1 length4; no BLE IDs on USB wire. False on unsupported/invalid or enqueue failure.
- int bridge_usb_passkey(unsigned int key): atomically enqueue 12 keyboard reports (six numeric press/release pairs), no Enter, return error rather than partial code; require configured USB. First pairing occurs on iPad Notes.
- void bridge_usb_release(void): release keys/buttons on disconnect without blocking BT callback.
- USB mouse Report protocol body4 (buttons,x,y,wheel), Boot protocol body3; keyboard8 in both. Implement SET_PROTOCOL, GET_REPORT safely, two independent bounded queues, retry busy endpoints without duplicating relative reports or dropping keyboard release silently. No UART/CDC/WebHID/vendor commands.

Rollout: USB leaf + parent BLE/board -> native tests/review -> pin source in existing authorized Actions runner -> compile one image -> validate UF2 -> Taildrop navyipad. Existing workflow runner may live in prior fork but clones exact new-base fork and compiles only new-base sources; no Remapper code linked.

#ifndef TEST_USB_DEVICE_H
#define TEST_USB_DEVICE_H
enum usb_dc_status_code { USB_DC_ERROR, USB_DC_RESET, USB_DC_CONNECTED, USB_DC_CONFIGURED, USB_DC_DISCONNECTED, USB_DC_SUSPEND, USB_DC_RESUME, USB_DC_INTERFACE };
int usb_enable(void (*cb)(enum usb_dc_status_code, const unsigned char *));
#endif

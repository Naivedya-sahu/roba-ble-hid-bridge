#ifndef TEST_CH9_H
#define TEST_CH9_H
#include <stdint.h>
struct usb_setup_packet { uint8_t bmRequestType, bRequest; uint16_t wValue, wIndex, wLength; };
#endif

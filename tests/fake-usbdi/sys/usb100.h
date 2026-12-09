/* Minimal host stand-in for the QNX USB constants used by
 * diagnostics/usb-host-probe.c. Independent declarations for tests only. */
#ifndef SYNCPLAY_FAKE_USB100_H
#define SYNCPLAY_FAKE_USB100_H
#define USB_VERSION 0x0110
#define USB_DESC_DEVICE 0x01
#define USB_RECIPIENT_DEVICE (0 << 0)
#define USB_TYPE_VENDOR (2 << 5)
#define USB_DIRECTION_HOST (1 << 7)
#endif

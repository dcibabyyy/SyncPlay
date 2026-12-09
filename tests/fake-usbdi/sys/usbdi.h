/* Minimal host stand-in for the QNX USB client interface used by
 * diagnostics/usb-host-probe.c. Independent declarations for tests only;
 * the layouts are not the QNX ones. */
#ifndef SYNCPLAY_FAKE_USBDI_H
#define SYNCPLAY_FAKE_USBDI_H
#include <stddef.h>
#include <stdint.h>
#ifndef EOK
#define EOK 0
#endif
typedef uint8_t _Uint8t;
typedef uint16_t _Uint16t;
typedef uint32_t _Uint32t;
#define USBD_VERSION 0x0101
#define USBD_CONNECT_WAIT 60
#define USBD_CONNECT_WILDCARD 0xffffffffu
#define URB_DIR_IN 0x00000001u
#define URB_DIR_OUT 0x00000002u
#define URB_SHORT_XFER_OK 0x00000004u
#define USBD_URB_STATUS_MASK 0xFF000000u
#define USBD_STATUS_INPROG 0x00000000u
#define USBD_STATUS_CMP 0x01000000u
#define USBD_STATUS_CMP_ERR 0x02000000u
#define USBD_STATUS_TIMEOUT 0x04000000u
#define USBD_USB_STATUS_MASK 0x00FFFFFFu
#define USBD_STATUS_STALL 0x00000004u
struct usbd_connection;
struct usbd_desc_node;
struct usbd_device;
struct usbd_pipe;
struct usbd_urb;
typedef struct { _Uint8t bLength, bDescriptorType; _Uint16t bcdUSB; _Uint8t bDeviceClass,
    bDeviceSubClass, bDeviceProtocol, bMaxPacketSize0; _Uint16t idVendor, idProduct, bcdDevice;
    _Uint8t iManufacturer, iProduct, iSerialNumber, bNumConfigurations; } usbd_device_descriptor_t;
typedef struct { _Uint8t bLength, bDescriptorType; _Uint16t wTotalLength; _Uint8t bNumInterfaces,
    bConfigurationValue, iConfiguration, bmAttributes, MaxPower; } usbd_configuration_descriptor_t;
typedef struct { _Uint8t bLength, bDescriptorType, bInterfaceNumber, bAlternateSetting, bNumEndpoints,
    bInterfaceClass, bInterfaceSubClass, bInterfaceProtocol, iInterface; } usbd_interface_descriptor_t;
typedef struct { _Uint8t bLength, bDescriptorType, bEndpointAddress, bmAttributes; _Uint16t wMaxPacketSize;
    _Uint8t bInterval; } usbd_endpoint_descriptor_t;
typedef union { usbd_device_descriptor_t device; usbd_endpoint_descriptor_t endpoint; } usbd_descriptors_t;
typedef struct { _Uint32t vendor, device, dclass, subclass, protocol; } usbd_device_ident_t;
typedef struct { _Uint8t path, devno; _Uint16t generation; usbd_device_ident_t ident;
    _Uint32t config, iface, alternate; } usbd_device_instance_t;
typedef struct { _Uint32t nentries;
    void (*insertion)(struct usbd_connection *, usbd_device_instance_t *);
    void (*removal)(struct usbd_connection *, usbd_device_instance_t *);
    void (*event)(struct usbd_connection *, usbd_device_instance_t *, _Uint16t); } usbd_funcs_t;
#define _USBDI_NFUNCS 3
typedef struct { const char *path; _Uint16t vusb, vusbd; _Uint32t flags; int argc; char **argv;
    _Uint32t evtbufsz; usbd_device_ident_t *ident; usbd_funcs_t *funcs; _Uint16t connect_wait; _Uint8t evtprio; } usbd_connect_parm_t;
int usbd_connect(usbd_connect_parm_t *, struct usbd_connection **);
int usbd_disconnect(struct usbd_connection *);
int usbd_attach(struct usbd_connection *, usbd_device_instance_t *, size_t, struct usbd_device **);
int usbd_detach(struct usbd_device *);
int usbd_open_pipe(struct usbd_device *, usbd_descriptors_t *, struct usbd_pipe **);
int usbd_close_pipe(struct usbd_pipe *);
int usbd_abort_pipe(struct usbd_pipe *);
struct usbd_urb *usbd_alloc_urb(struct usbd_urb *);
struct usbd_urb *usbd_free_urb(struct usbd_urb *);
void *usbd_alloc(size_t);
void usbd_free(void *);
int usbd_setup_vendor(struct usbd_urb *, _Uint32t, _Uint16t, _Uint16t, _Uint16t, _Uint16t, void *, _Uint32t);
int usbd_io(struct usbd_urb *, struct usbd_pipe *, void (*)(struct usbd_urb *, struct usbd_pipe *, void *), void *, _Uint32t);
int usbd_urb_status(struct usbd_urb *, _Uint32t *, _Uint32t *);
usbd_descriptors_t *usbd_parse_descriptors(struct usbd_device *, struct usbd_desc_node *, _Uint8t, int, struct usbd_desc_node **);
usbd_device_descriptor_t *usbd_device_descriptor(struct usbd_device *, struct usbd_desc_node **);
usbd_configuration_descriptor_t *usbd_configuration_descriptor(struct usbd_device *, _Uint8t, struct usbd_desc_node **);
usbd_interface_descriptor_t *usbd_interface_descriptor(struct usbd_device *, _Uint8t, _Uint8t, _Uint8t, struct usbd_desc_node **);
int usbd_select_config(struct usbd_device *, _Uint8t);
usbd_endpoint_descriptor_t *usbd_endpoint_descriptor(struct usbd_device *, _Uint8t, _Uint8t, _Uint8t, _Uint8t, struct usbd_desc_node **);
int usbd_setup_bulk(struct usbd_urb *, _Uint32t, void *, _Uint32t);
int usbd_setup_interrupt(struct usbd_urb *, _Uint32t, void *, _Uint32t);
int usbd_select_interface(struct usbd_device *, _Uint8t, _Uint8t);
#endif

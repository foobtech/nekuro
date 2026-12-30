/* shared by the xHCI (usb.c) and EHCI (ehci.c) drivers */
#pragma once
#include "sys.h"
typedef struct Disk Disk;
struct Disk {
    int (*bulk)(Disk *, int in, void *data, int len);
    void *host;                     /* controller-specific */
    uint8_t *buf, *wrap;
};
void usb_read_disk(Disk *k, UsbDev *out);
/* class of the first interface and its bulk endpoints; returns 1 for a drive */
int usb_parse_config(const uint8_t *d, int total, int *class_code, int ep[2], int mps[2]);
int ehci_scan(const PciDev *d, UsbDev *list, int max);

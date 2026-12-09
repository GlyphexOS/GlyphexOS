/*
 * GlyphexOS - USB connection to a computer (drivers/usb/udc.c + msc.c):
 * the SD card's root partition as a USB mass storage device, like the stock
 * firmware's "Connect" dialog.
 *
 * Flow: VBUS appears -> the controller is started in device mode. If the
 * host enumerates us it is a computer (not a charger): with usb.ask = 1 the
 * user is asked (event "usb" what="ask"), otherwise the card is shared at
 * once. While shared the root file system is unmounted from GlyphexOS
 * (packages are paused, a "Connected to a computer" screen is shown) and
 * remounted when the computer ejects it or the cable is pulled.
 */
#ifndef GLYPHEX_USBMS_H
#define GLYPHEX_USBMS_H

#include <stdbool.h>

enum usb_conn {
    USBC_NONE,          /* no cable */
    USBC_POWER,         /* cable, no computer (charger) or not decided yet */
    USBC_HOST,          /* a computer enumerated us, card not shared (asking or declined) */
    USBC_SHARED,        /* the computer has the card */
};

void usbms_init(void);
enum usb_conn usbms_state(void);
const char *usbms_state_name(enum usb_conn s);
int  usbms_share(void);          /* give the card to the computer */
int  usbms_decline(void);        /* keep charging only */
void usbms_poll(void);           /* from the session loop: cable, host, eject */
void usbms_listen(void (*fn)(const char *what));   /* "ask", "shared", "ejected", "unplugged", "plugged" */

#endif

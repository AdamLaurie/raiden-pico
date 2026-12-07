/*
 * Custom USB descriptors for Raiden Pico.
 *
 * This is a near-verbatim copy of the Pico SDK's pico_stdio_usb default
 * descriptors (src/rp2_common/pico_stdio_usb/stdio_usb_descriptors.c, MIT,
 * (c) Raspberry Pi Trading / Damien P. George). We take it over because the
 * SDK's tud_descriptor_*_cb functions are NOT weak and offer no hook for a
 * per-board product string. CMake sets PICO_STDIO_USB_USE_DEFAULT_DESCRIPTORS=0
 * so the SDK copy compiles out and ours links instead.
 *
 * The ONLY functional change vs. the SDK is iProduct: instead of the fixed
 * "Pico" string, we emit "Raiden Pico (<alias>)" built from the persistent
 * settings store. iSerialNumber is still the chip unique ID (already distinct
 * per board), so the alias in iProduct lands in both `lsusb` and the
 * /dev/serial/by-id/ symlink — letting several bench targets be told apart and
 * selected by name. VID/PID, bcdUSB, the CDC config descriptor and the
 * reset-via-baud / picotool vendor reset interface are byte-identical to the
 * SDK so the existing flash + host tooling is unaffected.
 */

#include "pico/stdio_usb.h"
#include "pico/stdio_usb/reset_interface.h"
#include "pico/unique_id.h"
#include "tusb.h"

#include <stdio.h>
#include <string.h>
#include "board_config.h"
#include "version.h"

#ifndef USBD_VID
#define USBD_VID (0x2E8A) // Raspberry Pi
#endif

#ifndef USBD_PID
#if PICO_RP2040
#define USBD_PID (0x000a) // Raspberry Pi Pico SDK CDC for RP2040
#else
#define USBD_PID (0x0009) // Raspberry Pi Pico SDK CDC
#endif
#endif

// The "Raiden Pico" brand lives in the MANUFACTURER string (not the product), so
// the product string can be the bare alias. udev then derives
//   ID_VENDOR = "Raiden_Pico"  (from manufacturer)
//   ID_MODEL  = "<alias>"      (from product)
// giving a by-id name of usb-Raiden_Pico_<alias>_<serial>-if00 (brand + name) and
// letting a static udev rule make /dev/<alias> straight from ID_MODEL, with no
// string surgery. lsusb shows the "Raiden Pico" manufacturer on every board,
// aliased or not. VID/PID are unchanged (2e8a:0009), so host drivers / picotool
// are unaffected.
// Brand + firmware version (from version.h), so the version shows in lsusb and
// the by-id path as an update reminder. udev derives ID_VENDOR from this; the
// /dev/<alias> symlink is from the product string (alias) and stays stable.
#ifndef USBD_MANUFACTURER
#define USBD_MANUFACTURER RAIDEN_USB_MANUFACTURER
#endif

// Product string when NO alias is set. With an alias, the product IS the alias
// (built at runtime in tud_descriptor_string_cb()).
#ifndef USBD_PRODUCT
#define USBD_PRODUCT "Raiden Pico"
#endif

#define TUD_RPI_RESET_DESC_LEN  9
#if !PICO_STDIO_USB_ENABLE_RESET_VIA_VENDOR_INTERFACE
#define USBD_DESC_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN)
#else
#define USBD_DESC_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_RPI_RESET_DESC_LEN)
#endif
#if !PICO_STDIO_USB_DEVICE_SELF_POWERED
#define USBD_CONFIGURATION_DESCRIPTOR_ATTRIBUTE (0)
#define USBD_MAX_POWER_MA (250)
#else
#define USBD_CONFIGURATION_DESCRIPTOR_ATTRIBUTE TUSB_DESC_CONFIG_ATT_SELF_POWERED
#define USBD_MAX_POWER_MA (1)
#endif

#define USBD_ITF_CDC       (0) // needs 2 interfaces
#if !PICO_STDIO_USB_ENABLE_RESET_VIA_VENDOR_INTERFACE
#define USBD_ITF_MAX       (2)
#else
#define USBD_ITF_RPI_RESET (2)
#define USBD_ITF_MAX       (3)
#endif

#define USBD_CDC_EP_CMD (0x81)
#define USBD_CDC_EP_OUT (0x02)
#define USBD_CDC_EP_IN (0x82)
#define USBD_CDC_CMD_MAX_SIZE (8)
#define USBD_CDC_IN_OUT_MAX_SIZE (64)

#define USBD_STR_0 (0x00)
#define USBD_STR_MANUF (0x01)
#define USBD_STR_PRODUCT (0x02)
#define USBD_STR_SERIAL (0x03)
#define USBD_STR_CDC (0x04)
#define USBD_STR_RPI_RESET (0x05)

// Note: descriptors returned from callbacks must exist long enough for transfer to complete

static const tusb_desc_device_t usbd_desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
#if PICO_STDIO_USB_ENABLE_RESET_VIA_VENDOR_INTERFACE && PICO_STDIO_USB_RESET_INTERFACE_SUPPORT_MS_OS_20_DESCRIPTOR
    .bcdUSB = 0x0210,
#else
    .bcdUSB = 0x0200,
#endif
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = USBD_VID,
    .idProduct = USBD_PID,
    .bcdDevice = RAIDEN_FW_BCD,   // firmware version in BCD (lsusb -v: "bcdDevice")
    .iManufacturer = USBD_STR_MANUF,
    .iProduct = USBD_STR_PRODUCT,
    .iSerialNumber = USBD_STR_SERIAL,
    .bNumConfigurations = 1,
};

#define TUD_RPI_RESET_DESCRIPTOR(_itfnum, _stridx) \
  /* Interface */\
  9, TUSB_DESC_INTERFACE, _itfnum, 0, 0, TUSB_CLASS_VENDOR_SPECIFIC, RESET_INTERFACE_SUBCLASS, RESET_INTERFACE_PROTOCOL, _stridx,

static const uint8_t usbd_desc_cfg[USBD_DESC_LEN] = {
    TUD_CONFIG_DESCRIPTOR(1, USBD_ITF_MAX, USBD_STR_0, USBD_DESC_LEN,
        USBD_CONFIGURATION_DESCRIPTOR_ATTRIBUTE, USBD_MAX_POWER_MA),

    TUD_CDC_DESCRIPTOR(USBD_ITF_CDC, USBD_STR_CDC, USBD_CDC_EP_CMD,
        USBD_CDC_CMD_MAX_SIZE, USBD_CDC_EP_OUT, USBD_CDC_EP_IN, USBD_CDC_IN_OUT_MAX_SIZE),

#if PICO_STDIO_USB_ENABLE_RESET_VIA_VENDOR_INTERFACE
    TUD_RPI_RESET_DESCRIPTOR(USBD_ITF_RPI_RESET, USBD_STR_RPI_RESET)
#endif
};

static char usbd_serial_str[PICO_UNIQUE_BOARD_ID_SIZE_BYTES * 2 + 1];

// Product string, assembled once on first request from the persistent alias.
// "Raiden Pico" when no alias is set, "Raiden Pico (<alias>)" otherwise.
static char usbd_product_str[sizeof(USBD_PRODUCT) + 3 + BOARD_ALIAS_MAXLEN];

static const char *const usbd_desc_str[] = {
    [USBD_STR_MANUF] = USBD_MANUFACTURER,
    [USBD_STR_PRODUCT] = usbd_product_str,
    [USBD_STR_SERIAL] = usbd_serial_str,
    [USBD_STR_CDC] = "Board CDC",
#if PICO_STDIO_USB_ENABLE_RESET_VIA_VENDOR_INTERFACE
    [USBD_STR_RPI_RESET] = "Reset",
#endif
};

const uint8_t *tud_descriptor_device_cb(void) {
    return (const uint8_t *)&usbd_desc_device;
}

const uint8_t *tud_descriptor_configuration_cb(__unused uint8_t index) {
    return usbd_desc_cfg;
}

const uint16_t *tud_descriptor_string_cb(uint8_t index, __unused uint16_t langid) {
#ifndef USBD_DESC_STR_MAX
#define USBD_DESC_STR_MAX (40)
#elif USBD_DESC_STR_MAX > 127
#error USBD_DESC_STR_MAX too high (max is 127).
#elif USBD_DESC_STR_MAX < 17
#error USBD_DESC_STR_MAX too low (min is 17).
#endif
    static uint16_t desc_str[USBD_DESC_STR_MAX];

    // Assign the SN from the shared board serial (board_config_serial) so the
    // iSerial descriptor, the by-id port and the CLI all agree. The descriptor
    // table holds a compile-time pointer to usbd_serial_str, so copy into it
    // once rather than re-deriving the chip id here.
    if (!usbd_serial_str[0]) {
        snprintf(usbd_serial_str, sizeof(usbd_serial_str), "%s", board_config_serial());
    }

    // Build the product string once from the persistent alias: the bare alias
    // when set, else "unnamed". The "Raiden Pico" brand is carried by the
    // manufacturer string, so the product is just the name — keeping the by-id
    // port and /dev/<alias> symlink clean (e.g. usb-Raiden_Pico_bench-f4_...).
    // An un-aliased board reads "Raiden Pico unnamed" in lsusb (no redundant
    // doubling) and its udev ID_MODEL is "unnamed" (a real string, not the PID
    // fallback an empty product would trigger).
    static bool product_built = false;
    if (!product_built) {
        const char *alias = board_config_alias();
        snprintf(usbd_product_str, sizeof(usbd_product_str), "%s",
                 (alias && alias[0]) ? alias : "unnamed");
        product_built = true;
    }

    uint8_t len;
    if (index == 0) {
        desc_str[1] = 0x0409; // supported language is English
        len = 1;
    } else {
        if (index >= sizeof(usbd_desc_str) / sizeof(usbd_desc_str[0])) {
            return NULL;
        }
        const char *str = usbd_desc_str[index];
        for (len = 0; len < USBD_DESC_STR_MAX - 1 && str[len]; ++len) {
            desc_str[1 + len] = str[len];
        }
    }

    // first byte is length (including header), second byte is string type
    desc_str[0] = (uint16_t) ((TUSB_DESC_STRING << 8) | (2 * len + 2));

    return desc_str;
}

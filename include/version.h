#ifndef RAIDEN_VERSION_H
#define RAIDEN_VERSION_H

// ============================================================================
// Single source of truth for the firmware version.
//
// On a release bump, edit BOTH macros here (and add the CHANGELOG entry):
//   RAIDEN_FW_VERSION — the "vX.Y" string. Surfaced by the VERSION command
//                       (command_parser_version()), the boot banner, STATUS,
//                       and the USB *manufacturer* string — so the version shows
//                       in `lsusb` and in the /dev/serial/by-id path too.
//   RAIDEN_FW_BCD     — the SAME version encoded as USB bcdDevice (0xMMNN, BCD:
//                       high byte = major, low byte = minor). Shown by
//                       `lsusb -v` as "bcdDevice M.NN". e.g. v0.30 -> 0x0030.
//
// Keep the two in step: RAIDEN_FW_BCD must encode the same number as
// RAIDEN_FW_VERSION. (See the version-bump skill.)
// ============================================================================
#define RAIDEN_FW_VERSION "v0.30"
#define RAIDEN_FW_BCD     0x0030

// The USB manufacturer string = brand + version. udev derives ID_VENDOR from it,
// so BOTH `lsusb` and the by-id path carry the version as an at-a-glance "is this
// board up to date?" reminder. The /dev/<alias> symlink comes from the PRODUCT
// string (the alias), so it stays stable across version bumps.
#define RAIDEN_USB_MANUFACTURER "Raiden Pico " RAIDEN_FW_VERSION

#endif // RAIDEN_VERSION_H

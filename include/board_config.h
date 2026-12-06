#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"   // psu_source_t

// ---------------------------------------------------------------------------
// Persistent board settings store (the settings-store that closes
// project_todo_settings_persistence).
//
// One 4 KiB sector at the very top of flash holds a versioned, CRC-checked
// record: the USB alias (so multiple bench Picos enumerate under distinct,
// human-readable /dev/serial/by-id names), the crowbar bench declaration, and
// the default glitch parameters. The record survives reboot and power-cycle.
// NOTE: a BOOTSEL UF2-drive reflash erases the whole device, top sector included
// (verified on the bench), so the stored record itself does NOT survive one.
// `make flash` works around this: scripts/flash.sh reads the alias before it
// reboots the board, flashes, then reconnects to the same board by chip serial
// and re-applies the alias with SET NAME — so the alias is preserved across a
// normal `make flash`. Only a hand-copied UF2 / BOOTSEL-button flash needs a
// manual `SET NAME` afterward.
//
// Boot order matters. board_config_init() MUST run FIRST in main(), before:
//   - stdio_init_all()  — the USB iProduct string is built from the alias at
//                         enumeration time, which happens inside stdio bringup;
//   - glitch_init()     — seeds glitch_config_t from the stored defaults;
//   - target_init()     — restores the crowbar declaration.
// ---------------------------------------------------------------------------

#define BOARD_ALIAS_MAXLEN 31   // chars excluding NUL; keeps the by-id symlink tidy

typedef struct {
    // --- Header (not user-visible) ---
    uint32_t magic;      // BOARD_CONFIG_MAGIC when valid
    uint16_t version;    // BOARD_CONFIG_VERSION
    uint16_t size;       // sizeof(board_config_t); forward-compat guard

    // --- Identity ---
    char alias[BOARD_ALIAS_MAXLEN + 1];   // USB iProduct suffix; "" = unset

    // --- Default glitch parameters (seed glitch_config_t at boot) ---
    uint32_t glitch_pause;
    uint32_t glitch_width;
    uint32_t glitch_gap;
    uint32_t glitch_vmin_mv;
    uint32_t glitch_count;

    // --- Crowbar bench declaration ---
    uint8_t  crowbar_flagged;      // bool: a crowbar MOSFET is wired on GP12
    uint8_t  crowbar_psu_source;   // psu_source_t
    uint8_t  crowbar_active_high;  // bool: crowbar gate (GP12) polarity
    uint8_t  _reserved[1];         // keep crc32 4-byte aligned

    // --- Integrity (MUST be the last field) ---
    uint32_t crc32;      // CRC-32 over every preceding byte
} board_config_t;

// Load the persisted record into the RAM cache. If flash is blank, the magic
// mismatches, the size/version is wrong, or the CRC fails, the cache is filled
// with factory defaults instead — nothing is written back until an explicit
// save. Call once, first thing in main().
void board_config_init(void);

// RAM cache (never NULL once board_config_init() has run).
board_config_t *board_config(void);

// Persist the current RAM cache to flash (erase sector + program one page),
// recomputing size/version/crc first. Returns false and writes NOTHING if
// `armed` is true: a flash erase stalls XIP for ~ms and must never race the
// armed glitch engine. Also returns false if the flash read-back verify fails.
bool board_config_save(bool armed);

// Fill *cfg with factory defaults. Does not touch flash or the RAM cache.
// The glitch defaults here MUST match glitch_init()'s hard-coded defaults so a
// board with no saved record behaves identically to before this store existed.
void board_config_defaults(board_config_t *cfg);

// Convenience: the current alias ("" when unset).
const char *board_config_alias(void);

// The board's USB serial: the chip unique ID as an uppercase hex string, e.g.
// "43D483AE8EAE471A". This is exactly the SERIAL half of the by-id port name
// (usb-Raiden_Pico_<alias>_<serial>-if00) and the iSerial descriptor. Returns a
// pointer to a cached static (filled lazily on first call); never NULL.
const char *board_config_serial(void);

// Validate and set the alias in the RAM cache (does NOT persist — follow with
// board_config_save()). Returns false and leaves the cache untouched if `s` is
// longer than BOARD_ALIAS_MAXLEN or contains any byte outside [A-Za-z0-9._-].
// The empty string is valid and clears the alias.
bool board_config_set_alias(const char *s);

#endif // BOARD_CONFIG_H

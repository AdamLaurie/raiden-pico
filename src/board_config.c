#include "board_config.h"

#include <string.h>

#include "pico/stdlib.h"
#include "pico/unique_id.h"
#include "hardware/flash.h"
#include "hardware/sync.h"

// ---------------------------------------------------------------------------
// Flash layout
//
// The record lives in the LAST sector of flash. PICO_FLASH_SIZE_BYTES comes
// from the board header (4 MiB on the Pico 2 / RP2350). The firmware image is
// far smaller and is linked from the bottom, so the top sector is clear of it
// and the settings survive reboot/power-cycle. NOTE: a BOOTSEL UF2-drive reflash
// erases the ENTIRE device, so it clears this sector too — the stored record
// does NOT survive one. (scripts/flash.sh works around this for the alias: it
// reads the name before rebooting, then re-applies it with SET NAME after the
// flash, so `make flash` preserves the alias. A hand-copied UF2 does not.)
// ---------------------------------------------------------------------------
#define BOARD_CONFIG_FLASH_OFFSET (PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE)
#define BOARD_CONFIG_FLASH_ADDR   ((const uint8_t *)(XIP_BASE + BOARD_CONFIG_FLASH_OFFSET))

#define BOARD_CONFIG_MAGIC   0x4E444941u  // 'A','I','D','N' little-endian ("RAIDeN"-ish)
#define BOARD_CONFIG_VERSION 2u  // v2: added crowbar_active_high (gate polarity)

// The record must fit in a single flash page (256 B) so a save is one erase +
// one program. If it ever grows past a page, the program loop below must be
// widened — fail the build loudly rather than silently truncate.
_Static_assert(sizeof(board_config_t) <= FLASH_PAGE_SIZE,
               "board_config_t must fit in one flash page");

static board_config_t g_cache;

// --- CRC-32 (IEEE 802.3, reflected, poly 0xEDB88320) ------------------------
static uint32_t crc32_bytes(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

// CRC over every byte of the record except the trailing crc32 field itself.
static uint32_t config_crc(const board_config_t *cfg) {
    return crc32_bytes(cfg, offsetof(board_config_t, crc32));
}

void board_config_defaults(board_config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->magic   = BOARD_CONFIG_MAGIC;
    cfg->version = BOARD_CONFIG_VERSION;
    cfg->size    = (uint16_t)sizeof(board_config_t);

    cfg->alias[0] = '\0';   // unset

    // MUST mirror glitch_init()'s hard-coded defaults.
    cfg->glitch_pause   = 0;
    cfg->glitch_width   = 100;
    cfg->glitch_gap     = 100;
    cfg->glitch_vmin_mv = 0;
    cfg->glitch_count   = 1;

    // MUST mirror target_uart.c's crowbar defaults (session default = EXTERNAL,
    // not flagged, gate active-HIGH).
    cfg->crowbar_flagged     = 0;
    cfg->crowbar_psu_source  = (uint8_t)PSU_SRC_EXTERNAL;
    cfg->crowbar_active_high = 1;

    cfg->crc32 = config_crc(cfg);
}

void board_config_init(void) {
    const board_config_t *fc = (const board_config_t *)BOARD_CONFIG_FLASH_ADDR;

    // Copy out of XIP first so a later flash erase can't pull the ground out
    // from under us, then validate the copy.
    board_config_t tmp;
    memcpy(&tmp, fc, sizeof(tmp));

    bool valid = (tmp.magic == BOARD_CONFIG_MAGIC) &&
                 (tmp.version == BOARD_CONFIG_VERSION) &&
                 (tmp.size == sizeof(board_config_t)) &&
                 (config_crc(&tmp) == tmp.crc32);

    if (valid) {
        g_cache = tmp;
        // Guarantee a NUL terminator even if flash is somehow garbled past CRC.
        g_cache.alias[BOARD_ALIAS_MAXLEN] = '\0';
    } else {
        board_config_defaults(&g_cache);
    }
}

board_config_t *board_config(void) {
    return &g_cache;
}

bool board_config_save(bool armed) {
    // A flash erase stalls XIP for several ms with interrupts off. Never do
    // that while the glitch engine is armed and waiting on a trigger.
    if (armed) {
        return false;
    }

    // Refresh the self-describing header + integrity fields.
    g_cache.magic   = BOARD_CONFIG_MAGIC;
    g_cache.version = BOARD_CONFIG_VERSION;
    g_cache.size    = (uint16_t)sizeof(board_config_t);
    g_cache.crc32   = config_crc(&g_cache);

    // flash_range_program writes whole pages; pad a 0xFF page and drop the
    // record at its head.
    uint8_t page[FLASH_PAGE_SIZE];
    memset(page, 0xFF, sizeof(page));
    memcpy(page, &g_cache, sizeof(g_cache));

    uint32_t ints = save_and_disable_interrupts();
    flash_range_erase(BOARD_CONFIG_FLASH_OFFSET, FLASH_SECTOR_SIZE);
    flash_range_program(BOARD_CONFIG_FLASH_OFFSET, page, FLASH_PAGE_SIZE);
    restore_interrupts(ints);

    // Verify the committed bytes by reading back through XIP.
    const board_config_t *fc = (const board_config_t *)BOARD_CONFIG_FLASH_ADDR;
    return memcmp(fc, &g_cache, sizeof(g_cache)) == 0;
}

const char *board_config_alias(void) {
    return g_cache.alias;
}

const char *board_config_serial(void) {
    // The chip unique ID is immutable, so derive the hex string once and cache
    // it. Same representation pico_get_unique_board_id_string gives the USB
    // iSerial descriptor, so this matches the by-id port verbatim.
    static char serial[PICO_UNIQUE_BOARD_ID_SIZE_BYTES * 2 + 1];
    if (!serial[0]) {
        pico_get_unique_board_id_string(serial, sizeof(serial));
    }
    return serial;
}

static bool alias_char_ok(char c) {
    return (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') ||
           c == '.' || c == '_' || c == '-';
}

bool board_config_set_alias(const char *s) {
    if (s == NULL) {
        return false;
    }
    size_t n = strlen(s);
    if (n > BOARD_ALIAS_MAXLEN) {
        return false;
    }
    for (size_t i = 0; i < n; ++i) {
        if (!alias_char_ok(s[i])) {
            return false;
        }
    }
    memcpy(g_cache.alias, s, n);
    g_cache.alias[n] = '\0';
    return true;
}

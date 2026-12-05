/*
 * STM32 target family definitions
 *
 * Per-family register maps for flash controller, option bytes, RDP, etc.
 * Used by SWD high-level operations to support multiple STM32 families.
 */

#include "config.h"
#include <stddef.h>

static const stm32_target_info_t stm32f1_info = {
    .name           = "STM32F1",
    .flash_base     = 0x40022000,
    .flash_keyr     = 0x40022004,
    .flash_optkeyr  = 0x40022008,
    .flash_sr       = 0x4002200C,
    .flash_cr       = 0x40022010,
    .flash_optr     = 0x4002201C,   // FLASH_OBR (shadow)
    .opt_base       = 0x1FFFF800,
    .flash_key1     = 0x45670123,
    .flash_key2     = 0xCDEF89AB,
    .opt_key1       = 0x45670123,   // Same as flash keys on F1
    .opt_key2       = 0xCDEF89AB,
    .rdp_level0     = 0xA5,
    .rdp_level1     = 0x00,
    .rdp_level2     = 0xCC,
    .flash_size     = 128 * 1024,
    .page_size      = 1024,
    .sram_base      = 0x20000000,
    .sram_size      = 20 * 1024,
    .bootrom_base   = 0x1FFFF000,
    .bootrom_size   = 2 * 1024,
};

static const stm32_target_info_t stm32f3_info = {
    .name           = "STM32F3",
    .flash_base     = 0x40022000,
    .flash_keyr     = 0x40022004,
    .flash_optkeyr  = 0x40022008,
    .flash_sr       = 0x4002200C,
    .flash_cr       = 0x40022010,
    .flash_optr     = 0x4002201C,   // FLASH_OBR (shadow)
    .opt_base       = 0x1FFFF800,
    .flash_key1     = 0x45670123,
    .flash_key2     = 0xCDEF89AB,
    .opt_key1       = 0x45670123,
    .opt_key2       = 0xCDEF89AB,
    .rdp_level0     = 0xAA,
    .rdp_level1     = 0xBB,
    .rdp_level2     = 0xCC,
    .flash_size     = 64 * 1024,
    .page_size      = 2048,
    .sram_base      = 0x20000000,
    .sram_size      = 12 * 1024,
    .bootrom_base   = 0x1FFFD800,
    .bootrom_size   = 4 * 1024,
};

static const stm32_target_info_t stm32f4_info = {
    .name           = "STM32F4",
    .flash_base     = 0x40023C00,
    .flash_keyr     = 0x40023C04,
    .flash_optkeyr  = 0x40023C08,
    .flash_sr       = 0x40023C0C,
    .flash_cr       = 0x40023C10,
    .flash_optr     = 0x40023C14,   // FLASH_OPTCR
    .opt_base       = 0x40023C14,   // F4 uses OPTCR register directly
    .flash_key1     = 0x45670123,
    .flash_key2     = 0xCDEF89AB,
    .opt_key1       = 0x08192A3B,
    .opt_key2       = 0x4C5D6E7F,
    .rdp_level0     = 0xAA,
    .rdp_level1     = 0xBB,
    .rdp_level2     = 0xCC,
    .flash_size     = 512 * 1024,
    .page_size      = 16384,        // Sector 0-3 = 16KB
    .sram_base      = 0x20000000,
    .sram_size      = 96 * 1024,
    .bootrom_base   = 0x1FFF0000,
    .bootrom_size   = 30 * 1024,
};

static const stm32_target_info_t stm32l4_info = {
    .name           = "STM32L4",
    .flash_base     = 0x40022000,
    .flash_keyr     = 0x40022008,
    .flash_optkeyr  = 0x4002200C,
    .flash_sr       = 0x40022010,
    .flash_cr       = 0x40022014,
    .flash_optr     = 0x40022020,   // FLASH_OPTR (shadow)
    .opt_base       = 0x1FFF7800,
    .flash_key1     = 0x45670123,
    .flash_key2     = 0xCDEF89AB,
    .opt_key1       = 0x08192A3B,
    .opt_key2       = 0x4C5D6E7F,
    .rdp_level0     = 0xAA,
    .rdp_level1     = 0xBB,
    .rdp_level2     = 0xCC,
    .flash_size     = 256 * 1024,
    .page_size      = 2048,
    .sram_base      = 0x20000000,
    .sram_size      = 160 * 1024,
    .bootrom_base   = 0x1FFF0000,
    .bootrom_size   = 28 * 1024,
};

const stm32_target_info_t *stm32_get_target_info(target_type_t type) {
    switch (type) {
        case TARGET_STM32F1: return &stm32f1_info;
        case TARGET_STM32F3: return &stm32f3_info;
        case TARGET_STM32F4: return &stm32f4_info;
        case TARGET_STM32L4: return &stm32l4_info;
        default: return NULL;
    }
}

// ---------------------------------------------------------------------------
// STM32 device identification from the DBGMCU_IDCODE DEV_ID field (bits[11:0]).
// Centralised so every call site (SWD ID printout, SWD auto-detect, bootloader
// auto-detect) stays in sync — one table to extend instead of several switches
// that silently drift (e.g. F411/0x431 was missing from all of them).

// Human-readable part name for a DEV_ID; "Unknown" if unrecognised.
const char *stm32_chip_name_from_dev_id(uint16_t dev_id) {
    switch (dev_id) {
    // --- STM32F0 ---
    case 0x440: return "STM32F030x8/F05x";
    case 0x444: return "STM32F03x";
    case 0x445: return "STM32F04x/F070x6";
    case 0x448: return "STM32F07x";
    case 0x442: return "STM32F09x/F030xC";
    // --- STM32F1 ---
    case 0x410: return "STM32F1 Medium-density";
    case 0x412: return "STM32F1 Low-density";
    case 0x414: return "STM32F1 High-density";
    case 0x418: return "STM32F105/F107 (Connectivity)";
    case 0x420: return "STM32F100 Low/Medium (Value)";
    case 0x428: return "STM32F100 High-density (Value)";
    case 0x430: return "STM32F1 XL-density";
    // --- STM32F2 ---
    case 0x411: return "STM32F2xx";
    // --- STM32F3 ---
    case 0x422: return "STM32F302/F303xB/C, F358";
    case 0x432: return "STM32F373/F378";
    case 0x438: return "STM32F303x4/6/8, F334, F328";
    case 0x439: return "STM32F301/F302x4/6/8, F318";
    case 0x446: return "STM32F302/F303xD/E, F398";
    // --- STM32F4 ---
    case 0x413: return "STM32F405/F407/F415/F417";
    case 0x419: return "STM32F42x/F43x";
    case 0x421: return "STM32F446";
    case 0x423: return "STM32F401xB/C";
    case 0x431: return "STM32F411xC/E";
    case 0x433: return "STM32F401xD/E";
    case 0x434: return "STM32F469/F479";
    case 0x441: return "STM32F412";
    case 0x458: return "STM32F410";
    case 0x463: return "STM32F413/F423";
    // --- STM32F7 ---
    case 0x449: return "STM32F74x/F75x";
    case 0x451: return "STM32F76x/F77x";
    case 0x452: return "STM32F72x/F73x";
    // --- STM32L0 ---
    case 0x457: return "STM32L01x/L02x";
    case 0x425: return "STM32L031/L041";
    case 0x417: return "STM32L05x/L06x";
    case 0x447: return "STM32L07x/L08x";
    // --- STM32L1 ---
    case 0x416: return "STM32L1 Cat.1";
    case 0x429: return "STM32L1 Cat.2";
    case 0x427: return "STM32L1 Cat.3";
    case 0x436: return "STM32L1 Cat.4/Cat.3+";
    case 0x437: return "STM32L1 Cat.5/6";
    // --- STM32L4 / L4+ ---
    case 0x415: return "STM32L47x/L48x";
    case 0x435: return "STM32L43x/L44x";
    case 0x462: return "STM32L45x/L46x";
    case 0x464: return "STM32L41x/L42x";
    case 0x461: return "STM32L496/L4A6";
    case 0x470: return "STM32L4Rx/L4Sx";
    case 0x471: return "STM32L4P5/L4Q5";
    // --- STM32L5 ---
    case 0x472: return "STM32L55x/L56x";
    // --- STM32G0 ---
    case 0x456: return "STM32G05x/G061";
    case 0x460: return "STM32G07x/G08x";
    case 0x466: return "STM32G03x/G04x";
    case 0x467: return "STM32G0Bx/G0Cx";
    // --- STM32G4 ---
    case 0x468: return "STM32G431/G441 (Cat.2)";
    case 0x469: return "STM32G47x/G48x (Cat.3)";
    case 0x479: return "STM32G491/G4A1 (Cat.4)";
    // --- STM32H7 ---
    case 0x450: return "STM32H74x/H75x";
    case 0x480: return "STM32H7A3/H7B3";
    case 0x483: return "STM32H72x/H73x";
    // --- STM32WB / WL ---
    case 0x495: return "STM32WB55/WB35";
    case 0x494: return "STM32WB1x";
    case 0x497: return "STM32WLE5/WL55";
    default:    return "Unknown";
    }
}

// Map a DEV_ID to a family this firmware can actually drive (F1/F3/F4/L4 flash
// maps). Returns TARGET_NONE for recognised-but-unported (F0/F2/F7/G0/G4/H7/
// L0/L1/L5/WB/WL) or unknown parts — caller falls back to manual SET TARGET.
target_type_t stm32_family_from_dev_id(uint16_t dev_id) {
    switch (dev_id) {
    // STM32F1 (Cortex-M3)
    case 0x410: case 0x412: case 0x414: case 0x418:
    case 0x420: case 0x428: case 0x430:
        return TARGET_STM32F1;
    // STM32F3 (Cortex-M4)
    case 0x422: case 0x432: case 0x438: case 0x439: case 0x446:
        return TARGET_STM32F3;
    // STM32F4 (Cortex-M4)
    case 0x413: case 0x419: case 0x421: case 0x423: case 0x431:
    case 0x433: case 0x434: case 0x441: case 0x458: case 0x463:
        return TARGET_STM32F4;
    // STM32L4 / L4+ (Cortex-M4)
    case 0x415: case 0x435: case 0x461: case 0x462: case 0x464:
    case 0x470: case 0x471:
        return TARGET_STM32L4;
    default:
        return TARGET_NONE;
    }
}

#include "command_parser.h"
#include "version.h"
#include "uart_mux.h"
#include "uart_cli.h"
#include "glitch.h"
#include "target_uart.h"
#include "i2c_bootloader.h"
#include "lpc_target.h"
#include "nrf_target.h"
#include "grbl.h"
#include "swd.h"
#include "jtag.h"
#include "board_config.h"
#include "pico/stdlib.h"
#include "hardware/watchdog.h"
#include "hardware/pio.h"
#include "hardware/clocks.h"
#include "pico/bootrom.h"
#include "hardware/regs/sysinfo.h"
#include "hardware/structs/sysinfo.h"
#include "hardware/adc.h"
#include "hardware/gpio.h"
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>

#define MAX_CMD_LENGTH 600
#define MAX_ERROR_LENGTH 256

// Command parsing buffer
static char parse_buffer[MAX_CMD_LENGTH];
static char *part_buffers[MAX_CMD_PARTS];
static char *raw_part_buffers[MAX_CMD_PARTS];   // original-case copies

// API mode state
static bool api_mode = false;

// Safe hex/int parsing with overflow detection
// Returns true on success, false on overflow or empty input
static bool parse_u32(const char *str, int base, uint32_t *out) {
    if (!str || !*str) return false;
    if (*str == '-') return false;   // strtoul accepts "-1" and wraps it to 0xFFFFFFFF
    char *end;
    unsigned long val = strtoul(str, &end, base);
    if (end == str || *end != '\0') return false;  // no digits or trailing junk
    if (val > 0xFFFFFFFFUL) return false;           // overflow on 64-bit
    // On 32-bit, strtoul wraps — detect by checking digit count for base 16
    if (base == 16 || base == 0) {
        const char *hex = str;
        if (hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) hex += 2;
        size_t ndigits = strlen(hex);
        if (base == 0 && hex != str) ndigits = strlen(hex); // 0x prefix already stripped
        if (ndigits > 8) return false;  // more than 8 hex digits = overflow
    }
    *out = (uint32_t)val;
    return true;
}
static bool command_failed = false;
static char last_error[MAX_ERROR_LENGTH] = {0};

// Helper function to send multi-line response with proper line endings
static void send_multiline_response(const char* response) {
    const char *p = response;
    while (*p) {
        if (*p == '\n') {
            uart_cli_send("\r\n");
        } else if (*p != '\r') {  // Skip \r if present
            char c[2] = {*p, '\0'};
            uart_cli_send(c);
        }
        p++;
    }
}

// Single source of truth for the firmware version string (printed by the VERSION
// command and by the boot banner in main.c). The version-bump discipline updates
// the literal here.
const char *command_parser_version(void) {
    return "Raiden Pico Glitcher " RAIDEN_FW_VERSION;
}

// Push the persisted board_config() record into the live subsystems (glitch
// engine + crowbar bench declaration). Used at boot to seed from the store and
// by CONFIG RESTORE to reload without a reboot. The alias is identity and only
// takes USB effect at enumeration, so it is NOT applied live here.
static void config_apply_to_live(const board_config_t *c) {
    glitch_set_pause(c->glitch_pause);
    glitch_set_width(c->glitch_width);
    glitch_set_gap(c->glitch_gap);
    glitch_set_vmin(c->glitch_vmin_mv);
    glitch_set_count(c->glitch_count);
    // on=true forces EXTERNAL power mode + idles the gate (safe crowbar bench);
    // on=false is a no-op beyond clearing the flag, so a board with no saved
    // crowbar keeps its default mode.
    target_set_crowbar_flag((bool)c->crowbar_flagged,
                            (bool)c->crowbar_active_high,
                            (psu_source_t)c->crowbar_psu_source);
}

// Snapshot the live glitch + crowbar state into the board_config() cache. The
// alias already lives in the cache (via SET NAME), so it is left untouched.
// Follow with board_config_save() to persist.
static void config_snapshot_live(board_config_t *c) {
    glitch_config_t *g = glitch_get_config();
    c->glitch_pause   = g->pause_cycles;
    c->glitch_width   = g->width_cycles;
    c->glitch_gap     = g->gap_cycles;
    c->glitch_vmin_mv = g->vmin_mv;
    c->glitch_count   = g->count;
    c->crowbar_flagged     = target_crowbar_flagged() ? 1 : 0;
    c->crowbar_psu_source  = (uint8_t)target_crowbar_psu_source();
    c->crowbar_active_high = target_crowbar_gate_active_high() ? 1 : 0;
}

// Seed the live subsystems from the persisted store. Called once at boot, after
// glitch_init()/target_init() (which set their own hard-coded defaults first).
void command_parser_apply_saved_config(void) {
    config_apply_to_live(board_config());
}

void command_parser_init(void) {
    // Allocate buffers for command parts (600 bytes to allow 256-byte hex payloads)
    for (int i = 0; i < MAX_CMD_PARTS; i++) {
        part_buffers[i] = malloc(600);
        raw_part_buffers[i] = malloc(600);
    }
}

bool command_parser_parse(const char *cmd, cmd_parts_t *parts) {
    if (!cmd || !parts) {
        return false;
    }

    // Copy command to parse buffer
    strncpy(parse_buffer, cmd, MAX_CMD_LENGTH - 1);
    parse_buffer[MAX_CMD_LENGTH - 1] = '\0';

    // Initialize parts
    parts->count = 0;

    // Tokenize by spaces
    char *token = strtok(parse_buffer, " \t");
    while (token != NULL && parts->count < MAX_CMD_PARTS) {
        // Keep an original-case copy first (for case-sensitive arguments like
        // the SET NAME alias), then uppercase the dispatch token.
        strncpy(raw_part_buffers[parts->count], token, 599);
        raw_part_buffers[parts->count][599] = '\0';
        parts->raw_parts[parts->count] = raw_part_buffers[parts->count];

        // Convert to uppercase
        for (char *p = token; *p; p++) {
            *p = toupper(*p);
        }

        // Store in part buffer (599 chars max to leave room for null)
        strncpy(part_buffers[parts->count], token, 599);
        part_buffers[parts->count][599] = '\0';
        parts->parts[parts->count] = part_buffers[parts->count];
        parts->count++;

        token = strtok(NULL, " \t");
    }

    return parts->count > 0;
}

const char* command_parser_match(const char *abbrev, const char **candidates, uint8_t count) {
    if (!abbrev || !candidates) {
        return NULL;
    }

    const char *match = NULL;
    uint8_t match_count = 0;
    size_t abbrev_len = strlen(abbrev);

    // Check for exact match first
    for (uint8_t i = 0; i < count; i++) {
        if (strcmp(abbrev, candidates[i]) == 0) {
            return candidates[i];
        }
    }

    // Find all candidates that start with abbrev
    for (uint8_t i = 0; i < count; i++) {
        if (strncmp(abbrev, candidates[i], abbrev_len) == 0) {
            match = candidates[i];
            match_count++;
        }
    }

    // Return match only if unambiguous
    if (match_count == 1) {
        return match;
    } else if (match_count > 1) {
        return NULL;  // Ambiguous
    } else {
        return abbrev;  // No match, return original
    }
}

// API-aware error reporting
static void api_error(const char *msg) {
    command_failed = true;
    strncpy(last_error, msg, MAX_ERROR_LENGTH - 1);
    last_error[MAX_ERROR_LENGTH - 1] = '\0';
    if (!api_mode) {
        uart_cli_send(msg);
    }
}

static void api_error_printf(const char *format, ...) {
    command_failed = true;
    va_list args;
    va_start(args, format);
    vsnprintf(last_error, MAX_ERROR_LENGTH, format, args);
    va_end(args);
    if (!api_mode) {
        uart_cli_send(last_error);
    }
}

// Print a ChipSHOUTER reply under `label`, and surface a rejection so a bad
// command string can't masquerade as success (e.g. the old "get faults_current"
// / "help" bugs). Returns true on no-response or a rejected command.
static bool cs_print_response(const char *label, const char *response) {
    if (!response) {
        api_error("ERROR: No response from ChipSHOUTER (check UART0 wiring / power)\r\n");
        return true;
    }
    uart_cli_printf("ChipSHOUTER %s:\r\n", label);
    send_multiline_response(response);
    uart_cli_send("\r\n");
    if (strstr(response, "Command Not Found")) {
        api_error("ERROR: ChipSHOUTER rejected the command (firmware sent an unknown command string)\r\n");
        return true;
    }
    return false;
}

// Helper function to match and replace a part
static bool match_and_replace(char **part, const char **candidates, uint8_t count, const char *context) {
    const char *matched = command_parser_match(*part, candidates, count);
    if (matched == NULL) {
        api_error_printf("ERROR: Ambiguous %s '%s' - be more specific\r\n", context, *part);
        return false;
    }
    // command_parser_match() returns the original string (same pointer) when it
    // matches no candidate — a lenient passthrough that would let a mistyped
    // sub-command (e.g. "TARGET POWER WIBBLE") slip through as if valid. A keyword
    // gate must reject the unknown token, not silently accept it, so callers don't
    // fall through to a wrong/no-op branch.
    if (matched == *part) {
        api_error_printf("ERROR: Unknown %s '%s'\r\n", context, *part);
        return false;
    }
    *part = (char*)matched;
    return true;
}

// Auto-detect STM32 family from DEV_ID via SWD
// Requires SWD already connected. Sets TARGET if successful.
static bool swd_auto_detect_target(void) {
    extern void target_set_type(target_type_t type);
    uint32_t cpuid, dbg_id;
    if (swd_detect(&cpuid, &dbg_id)) {
        uint16_t dev_id = dbg_id & 0xFFF;
        target_type_t tt = stm32_family_from_dev_id(dev_id);
        if (tt != TARGET_NONE) {
            target_set_type(tt);
            return true;
        }
    }
    // Not an STM32 (DBGMCU read fails or returns junk on nRF, where the AHB-AP is
    // blocked while locked). The nRF52 Debug Port ID is readable regardless.
    if (swd_identify() == NRF_DPIDR) {
        target_set_type(TARGET_NRF52840);
        return true;
    }
    return false;
}

// Resolve an STM32-only SWD command (RDP / OPT / FLASH) to its target info,
// auto-detecting if needed. Returns NULL after printing the right error — an
// nRF-specific redirect for an nRF target, else the generic "set TARGET" error —
// so the caller never dereferences stm32_get_target_info() for a non-STM32 part.
static const stm32_target_info_t *swd_require_stm32(const char *cmd) {
    extern target_type_t target_get_type(void);
    target_type_t tt = target_get_type();
    if (tt != TARGET_NRF52840 && !target_is_stm32(tt)) {
        if (swd_auto_detect_target()) tt = target_get_type();
    }
    if (tt == TARGET_NRF52840) {
        api_error_printf("ERROR: SWD %s is STM32-only; nRF52840 uses APPROTECT, not RDP/option bytes. "
                         "Lock state: TARGET GLITCH STATUS | mass-erase: TARGET GLITCH ERASE\r\n", cmd);
        return NULL;
    }
    if (!target_is_stm32(tt)) {
        api_error("ERROR: Could not auto-detect target. Set TARGET manually.\r\n");
        return NULL;
    }
    return stm32_get_target_info(tt);
}

// Check if name is a memory region alias (FLASH/SRAM/BOOTROM).
// Does NOT resolve — just checks the string.
static bool is_mem_alias(const char *name) {
    return strcmp(name, "FLASH") == 0 ||
           strcmp(name, "SRAM") == 0 ||
           strcmp(name, "BOOTROM") == 0;
}

// Resolve FLASH/SRAM/BOOTROM alias to base address and size.
// Auto-detects target if needed. Caller must ensure SWD is connected.
// Returns true on success. Caller should have checked is_mem_alias() first.
// size_out may be NULL if not needed.
static bool resolve_mem_alias(const char *name, uint32_t *addr, uint32_t *size_out) {
    extern target_type_t target_get_type(void);
    target_type_t tt = target_get_type();
    if (tt != TARGET_NRF52840 && !target_is_stm32(tt)) {
        if (!swd_auto_detect_target()) {
            uart_cli_send("ERROR: Could not auto-detect target. Set TARGET manually.\r\n");
            return false;
        }
        tt = target_get_type();
    }
    if (tt == TARGET_NRF52840) {
        // nRF52840: 1 MB flash @ 0x0, 256 KB RAM @ 0x20000000. No STM32-style system
        // bootloader ROM alias — FICR/UICR live at 0x10000000 (read them by address).
        if (strcmp(name, "FLASH") == 0) {
            *addr = 0x00000000u; if (size_out) *size_out = 0x100000u;
        } else if (strcmp(name, "SRAM") == 0) {
            *addr = 0x20000000u; if (size_out) *size_out = 0x40000u;
        } else {
            uart_cli_send("ERROR: nRF52840 has no BOOTROM alias — FICR @ 0x10000000, "
                          "UICR @ 0x10001000 (read by address: SWD READ 0x10000000 <n>)\r\n");
            return false;
        }
        return true;
    }
    const stm32_target_info_t *info = stm32_get_target_info(tt);
    if (strcmp(name, "FLASH") == 0) {
        *addr = 0x08000000;
        if (size_out) *size_out = info->flash_size;
    } else if (strcmp(name, "SRAM") == 0) {
        *addr = info->sram_base;
        if (size_out) *size_out = info->sram_size;
    } else {
        *addr = info->bootrom_base;
        if (size_out) *size_out = info->bootrom_size;
    }
    return true;
}

// Shared bootloader sync sequence used by BOTH the explicit `TARGET SYNC` command
// and the auto-sync inside `TARGET BL *`, so the two can never diverge again.
// (Previously the auto-sync was a near-duplicate that OMITTED target_power_ensure_on(),
// so `TARGET BL GV` would NACK where an explicit `TARGET SYNC` succeeded.)
// Caller must have already validated target type != TARGET_NONE. Returns true on sync.
static bool target_bl_sync_sequence(uint32_t baud, uint32_t crystal_khz,
                                    uint32_t reset_delay_ms, uint32_t retries) {
    // Release the SWD debug port so the target can reset into the bootloader.
    extern void swd_deinit(void);
    extern bool swd_is_connected(void);
    extern bool swd_clear_debug(void);
    bool was_swd = swd_is_connected();
    // If SWD was active, clear the Cortex-M debug state OVER SWD (resume + disable
    // halting-debug) before releasing the port. nRST alone doesn't clear a debug
    // halt, and the old power-cycle approach is a no-op on an externally-powered
    // target (the Pico can't drop its rail) — swd_clear_debug() works regardless.
    if (was_swd) {
        swd_clear_debug();
    }
    swd_deinit();
    if (was_swd) {
        // Let the just-released SWD lines (SWCLK/SWDIO = target PA14/PA13) and the
        // resumed core settle before we reset into the bootloader.
        sleep_ms(100);
    }

    // Ensure the target is powered before reset/bootloader entry (covers the
    // power-off boot default). THIS is the step the old auto-sync was missing.
    target_power_ensure_on();

    // STM32: BOOT0 HIGH before reset (bootloader mode).
    if (target_is_stm32(target_get_type())) {
        gpio_init(PIN_BOOT0);
        gpio_set_dir(PIN_BOOT0, GPIO_OUT);
        gpio_put(PIN_BOOT0, 1);
        uart_cli_send("OK: BOOT0 = HIGH\r\n");
    }

    if (retries < 1) retries = 1;
    for (uint32_t retry = 0; retry < retries; retry++) {
        if (retry > 0)
            uart_cli_printf("Retry %u/%u...\r\n", retry, retries);
        uart_cli_send("Resetting target...\r\n");
        target_reset_execute();
        uart_cli_printf("Waiting %u ms for target to boot...\r\n", reset_delay_ms);
        sleep_ms(reset_delay_ms);
        uart_cli_send("Entering bootloader mode...\r\n");
        if (target_enter_bootloader(baud, crystal_khz))
            return true;
        if (retry < retries - 1) {
            uart_cli_send("Sync failed, retrying...\r\n");
            sleep_ms(100);
        }
    }
    return false;
}

// --- CoreSight ROM-table walk (ADIv6), used by JTAG PROBE ------------------
// Each CoreSight component occupies a 4 KB block ending in ID registers.
#define CS_PIDR0      0xFE0u
#define CS_PIDR1      0xFE4u
#define CS_CIDR0      0xFF0u
#define CS_CIDR1      0xFF4u
#define CS_CIDR3      0xFFCu
#define CS_DEVARCH    0xFBCu
#define CS_DEVTYPE    0xFCCu
#define CS_MEMAP_CSW  0xD00u
#define CS_MEMAP_BASE 0xDF8u
#define CS_ARCHID_ROM   0x0AF7u   // CoreSight ROM table (class 9)
#define CS_ARCHID_MEMAP 0x0A17u   // CoreSight MEM-AP

// DEVTYPE (major[3:0] | sub[7:4]) names the component's function — this is the
// reliable way to spot the CPU debug block (0x15) regardless of part number.
static const char *cs_devtype_name(uint32_t devtype) {
    switch (devtype & 0xFFu) {
        case 0x11: return "trace sink: port (TPIU)";
        case 0x12: return "trace sink: buffer (ETB)";
        case 0x13: return "trace source: core (ETM/PTM)";
        case 0x14: return "debug control: cross-trigger (CTI)";
        case 0x15: return "CPU debug (processor debug logic)";
        case 0x16: return "trace sink: router";
        case 0x21: return "trace link: funnel/router";
        case 0x24: return "debug control: trigger matrix";
        case 0x45: return "debug: performance monitor (PMU)";
        default:   return NULL;
    }
}

// Well-known ARM CoreSight part numbers (designer assumed ARM).
static const char *cs_part_name(uint32_t part) {
    switch (part) {
        case 0x906: return "CoreSight CTI";
        case 0x907: return "CoreSight ETB";
        case 0x908: return "CoreSight trace funnel";
        case 0x912: return "CoreSight TPIU";
        case 0x913: return "CoreSight ITM";
        case 0x914: return "CoreSight SWO";
        case 0x950: return "CoreSight PTM";
        case 0x9A0: return "CoreSight PMU";
        case 0x9A1: return "CoreSight TPIU-lite";
        default:    return NULL;
    }
}

// Read a component register in one of two address spaces: the DP's APACC space
// (mem_ap == 0, read AP register base+reg) or the memory behind a MEM-AP
// (mem_ap != 0, read memory address base+reg via TAR/DRW).
static bool cs_rd(uint32_t mem_ap, uint32_t base, uint32_t reg, uint32_t *out) {
    if (mem_ap) return jtag_adiv6_mem_read(mem_ap, base + reg, out);
    return jtag_adiv6_ap_read(base, reg, out);
}

// Confirm a CoreSight component is present at `base` (CIDR preamble 0x0D..0xB1)
// and read its class, part number, DEVTYPE and DEVARCH.
static bool cs_read_component(uint32_t mem_ap, uint32_t base, uint32_t *cls,
                              uint32_t *part, uint32_t *devtype, uint32_t *devarch) {
    uint32_t c0 = 0, c1 = 0, c3 = 0, p0 = 0, p1 = 0;
    if (!cs_rd(mem_ap, base, CS_CIDR0, &c0)) return false;
    cs_rd(mem_ap, base, CS_CIDR1, &c1);
    cs_rd(mem_ap, base, CS_CIDR3, &c3);
    if ((c0 & 0xFFu) != 0x0Du || (c3 & 0xFFu) != 0xB1u) return false;  // not a component
    cs_rd(mem_ap, base, CS_PIDR0, &p0);
    cs_rd(mem_ap, base, CS_PIDR1, &p1);
    cs_rd(mem_ap, base, CS_DEVTYPE, devtype);
    cs_rd(mem_ap, base, CS_DEVARCH, devarch);
    *cls  = (c1 >> 4) & 0xFu;
    *part = ((p1 & 0xFu) << 8) | (p0 & 0xFFu);
    return true;
}

// Depth-limited recursive ROM-table walk. In APACC space (mem_ap==0) this walks
// the DP ROM and descends through each enabled MEM-AP into its memory-mapped
// debug ROM (mem_ap = that AP's base). `budget` caps total components so a
// malformed/looping table can't run away; `cpu_found` is set when a CPU-debug
// component (DEVTYPE 0x15) is printed.
static void cs_walk(uint32_t mem_ap, uint32_t base, int depth,
                    int *budget, bool *cpu_found) {
    if (depth > 4 || *budget <= 0) return;
    uint32_t cls = 0, part = 0, devtype = 0, devarch = 0;
    if (!cs_read_component(mem_ap, base, &cls, &part, &devtype, &devarch)) {
        jtag_adiv6_clear_sticky();   // a faulting read poisons the DP; recover
        return;
    }
    (*budget)--;
    uint32_t archid = devarch & 0xFFFFu;
    bool is_rom = (cls == 0x1u) || (cls == 0x9u && archid == CS_ARCHID_ROM);

    if (is_rom) {
        uart_cli_printf("  @0x%08X  ROM table (class 0x%X)\r\n", base, cls);
        for (int i = 0; i < 256 && *budget > 0; i++) {
            uint32_t entry = 0;
            if (!cs_rd(mem_ap, base, (uint32_t)(i * 4), &entry)) { jtag_adiv6_clear_sticky(); break; }
            if (entry == 0) break;                 // end of table
            if (!(entry & 0x1u)) continue;         // entry not present
            int32_t off = (int32_t)(entry & 0xFFFFF000u);
            cs_walk(mem_ap, base + (uint32_t)off, depth + 1, budget, cpu_found);
        }
        return;
    }

    // A MEM-AP in APACC space: report reachability, then descend into its
    // memory-mapped debug ROM — but only if memory access is enabled.
    if (mem_ap == 0 && archid == CS_ARCHID_MEMAP) {
        uint32_t csw = 0, apbase = 0;
        cs_rd(0, base, CS_MEMAP_CSW, &csw);
        cs_rd(0, base, CS_MEMAP_BASE, &apbase);
        int deviceen = (int)((csw >> 6) & 1u);
        bool base_present = (apbase & 0x1u) != 0u;
        uart_cli_printf("  @0x%08X  MEM-AP  DeviceEn=%d  debug-ROM=0x%08X%s\r\n",
                        base, deviceen, apbase & 0xFFFFF000u,
                        base_present ? "" : " (none)");
        if (!base_present) return;
        if (!deviceen) {
            uart_cli_send("      memory access DISABLED (DeviceEn=0) — core/subsystem "
                          "powered down or held in reset; release it and re-probe\r\n");
            return;
        }
        cs_walk(base, apbase & 0xFFFFF000u, depth + 1, budget, cpu_found);
        return;
    }

    // Leaf component.
    const char *pn = cs_part_name(part);
    const char *dt = cs_devtype_name(devtype);
    uart_cli_printf("  @0x%08X  part 0x%03X%s%s%s  DEVTYPE 0x%02X%s%s  ARCHID 0x%04X\r\n",
                    base, part,
                    pn ? " (" : "", pn ? pn : "", pn ? ")" : "",
                    devtype & 0xFFu,
                    dt ? " = " : "", dt ? dt : "",
                    archid);
    if ((devtype & 0xFFu) == 0x15u) {
        *cpu_found = true;
        uart_cli_send("      ^ CPU debug block — the core behind this DAP\r\n");
    }
}

void command_parser_execute(cmd_parts_t *parts) {
    if (!parts || parts->count == 0) {
        return;
    }

    // Initialize API state for this command
    command_failed = false;

    // Send '.' in API mode to acknowledge command received
    if (api_mode) {
        uart_cli_send(".");
    }

    // Match primary command
    const char *primary_commands[] = {
        "SET", "GET", "TRIGGER", "PINS",
        "STATUS", "RESET", "CS", "TARGET", "ARM", "GLITCH",
        "HELP", "REBOOT", "DEBUG", "API", "ERROR", "SWD", "JTAG",
        "TRACE", "VERSION", "CLOCK", "GRBL", "ADC", "PSU", "CONFIG"
    };
    if (!match_and_replace(&parts->parts[0], primary_commands, 24, "command")) {
        goto api_response;
    }

    // Match sub-commands if present
    if (parts->count >= 2) {
        if (strcmp(parts->parts[0], "CS") == 0) {
            const char *chipshot_subcmds[] = {"ARM", "DISARM", "FIRE", "STATUS", "VOLTAGE", "PULSE", "RESET", "TRIGGER", "HVOUT", "FAULTS"};
            if (!match_and_replace(&parts->parts[1], chipshot_subcmds, 10, "CS sub-command")) {
                goto api_response;
            }
        } else if (strcmp(parts->parts[0], "TARGET") == 0) {
            const char *target_subcmds[] = {"LPC", "LPC2", "LPC17", "STM32F1", "STM32F3", "STM32F4", "STM32L4",
                                              "NRF52840", "NRF",
                                              "BOOT0", "BOOT1", "BOOTLOADER", "SYNC", "SEND", "RESPONSE", "RESET", "TIMEOUT", "POWER", "GLITCH", "BL", "I2C",
                                              "TERM", "BAUD", "FORMAT", "REBOOT", "CROWBAR"};
            if (!match_and_replace(&parts->parts[1], target_subcmds, 26, "TARGET sub-command")) {
                goto api_response;
            }
            // Alias: TARGET REBOOT [ms] == TARGET POWER CYCLE [ms] (rewritten here so
            // it shares the CYCLE path, incl. PSU routing and argument validation).
            if (strcmp(parts->parts[1], "REBOOT") == 0) {
                if (parts->count > 3) {
                    api_error("ERROR: Usage: TARGET REBOOT [ms]\r\n");
                    goto api_response;
                }
                // Writable copies, NOT literals: the compiler merges identical
                // literals, so a "CYCLE" literal would share the candidate's address
                // and match_and_replace() would take it for the no-match passthrough.
                static char kw_power[] = "POWER";
                static char kw_cycle[] = "CYCLE";
                if (parts->count == 3) {
                    parts->parts[3] = parts->parts[2];
                }
                parts->parts[1] = kw_power;
                parts->parts[2] = kw_cycle;
                parts->count++;
            }
        } else if (strcmp(parts->parts[0], "SWD") == 0) {
            const char *swd_subcmds[] = {"CONNECT", "CONNECTRST", "DISCONNECT", "READ", "WRITE", "FILL", "IDCODE",
                                          "HALT", "RESUME", "STEP", "REGS", "SETREG", "RDP", "OPT", "FLASH", "RESET", "BPTEST", "SPEED", "SCAN", "SNAPSHOT", "LEAKPROBE", "ROMREAD"};
            if (!match_and_replace(&parts->parts[1], swd_subcmds, 22, "SWD sub-command")) {
                goto api_response;
            }
        } else if (strcmp(parts->parts[0], "JTAG") == 0) {
            const char *jtag_subcmds[] = {"RESET", "TEST", "IDCODE", "SCAN", "IR", "DR",
                                          "DPINIT", "PROBE", "DEVICEEN", "APREAD", "MEMREAD",
                                          "MEMWRITE", "MEMDUMP", "CTRLSTAT", "ABORT", "DPRAW"};
            if (!match_and_replace(&parts->parts[1], jtag_subcmds, 16, "JTAG sub-command")) {
                goto api_response;
            }
        } else if (strcmp(parts->parts[0], "PSU") == 0) {
            const char *psu_subcmds[] = {"VOLT", "CURR", "ON", "OFF", "STATUS", "ID", "BAUD", "RELEASE"};
            if (!match_and_replace(&parts->parts[1], psu_subcmds, 8, "PSU sub-command")) {
                goto api_response;
            }
        } else if (strcmp(parts->parts[0], "TRACE") == 0 && parts->count >= 2) {
            const char *trace_subcmds[] = {"START", "RESET", "STATUS", "DUMP", "ARM", "RATE"};
            match_and_replace(&parts->parts[1], trace_subcmds, 6, NULL);
        } else if (strcmp(parts->parts[0], "CONFIG") == 0) {
            const char *config_subcmds[] = {"SAVE", "RESTORE", "WIPE", "WIPEALL"};
            if (!match_and_replace(&parts->parts[1], config_subcmds, 4, "CONFIG sub-command")) {
                goto api_response;
            }
        }
    }

    // Match arguments
    if (strcmp(parts->parts[0], "TRIGGER") == 0 && parts->count == 2) {
        const char *trigger_types[] = {"NONE", "UART", "GPIO", "I2C"};
        if (!match_and_replace(&parts->parts[1], trigger_types, 4, "trigger type")) {
            goto api_response;
        }
    } else if (strcmp(parts->parts[0], "ARM") == 0 && parts->count == 2) {
        const char *arm_states[] = {"ON", "OFF", "TRACE"};
        if (!match_and_replace(&parts->parts[1], arm_states, 3, "ARM state")) {
            goto api_response;
        }
    } else if (strcmp(parts->parts[0], "SET") == 0 && parts->count >= 2) {
        const char *variables[] = {"PAUSE", "COUNT", "WIDTH", "GAP", "VMIN", "BREAKPOINT", "BP", "NAME"};
        if (!match_and_replace(&parts->parts[1], variables, 8, "variable name")) {
            goto api_response;
        }
    } else if (strcmp(parts->parts[0], "GET") == 0 && parts->count == 2) {
        const char *variables[] = {"PAUSE", "COUNT", "WIDTH", "GAP", "VMIN", "NAME"};
        if (!match_and_replace(&parts->parts[1], variables, 6, "variable name")) {
            goto api_response;
        }
    }

    // Execute commands
    if (strcmp(parts->parts[0], "HELP") == 0) {
        uart_cli_send("=== Raiden Pico Command Reference ===\r\n\r\n");
        uart_cli_send("== ADC ==\r\n");
        uart_cli_send("ADC                    - Read both: ADC0/GP26 (target VDD) + ADC1/GP27 (shunt)\r\n");
        uart_cli_send("ADC 0                  - Read ADC0/GP26 only (target VDD monitor)\r\n");
        uart_cli_send("ADC 1                  - Read ADC1/GP27 only (shunt current monitor)\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== ADC Trace (GP27/ADC1 shunt current) ==\r\n");
        uart_cli_send("TRACE                  - Show trace status\r\n");
        uart_cli_send("TRACE [samples] [pre%] - Start ADC trace (~2us/sample, default 4096/50%)\r\n");
        uart_cli_send("TRACE ARM              - Arm trace (trigger only, no glitch)\r\n");
        uart_cli_send("TRACE DUMP             - Dump raw ADC samples (hex)\r\n");
        uart_cli_send("TRACE RATE <clkdiv>    - Set ADC rate (0=2us, 50=100us, 500=1ms/sample)\r\n");
        uart_cli_send("TRACE RESET            - Discard trace and reset to IDLE\r\n");
        uart_cli_send("TRACE STATUS           - Check trace state (IDLE/RUNNING/COMPLETE)\r\n");
        uart_cli_send("  Usage: TRIGGER UART 79 → TRACE 4096 50 → ARM TRACE → (trigger event)\r\n");
        uart_cli_send("         TRACE STATUS → TRACE DUMP → ARM OFF\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== API Mode (for scripting) ==\r\n");
        uart_cli_send("API [ON|OFF]           - Enable/disable/show API mode (minimal output)\r\n");
        uart_cli_send("ERROR                  - Get last error message\r\n");
        uart_cli_send("API Mode Response Format:\r\n");
        uart_cli_send("  .  = Command received\r\n");
        uart_cli_send("  +  = Command succeeded\r\n");
        uart_cli_send("  !  = Command failed (use ERROR to get details)\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== Board Identity ==\r\n");
        uart_cli_send("GET NAME                  - Show the current alias / USB product name\r\n");
        uart_cli_send("SET NAME <alias>          - Persist a per-board USB alias ('-' clears)\r\n");
        uart_cli_send("                            Appears in iProduct + /dev/serial/by-id name;\r\n");
        uart_cli_send("                            reboot to apply. Serial = chip unique ID.\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== ChipSHOUTER Control ==\r\n");
        uart_cli_send("CS ARM                    - Arm ChipSHOUTER\r\n");
        uart_cli_send("CS DISARM                 - Disarm ChipSHOUTER\r\n");
        uart_cli_send("CS FAULTS                 - Get ChipSHOUTER fault status\r\n");
        uart_cli_send("CS FIRE                   - Trigger ChipSHOUTER\r\n");
        uart_cli_send("CS HVOUT                  - Query HV output status\r\n");
        uart_cli_send("CS PULSE [<80-1000>]      - Set/get ChipSHOUTER pulse width (ns)\r\n");
        uart_cli_send("CS RESET                  - Reset ChipSHOUTER and verify errors cleared\r\n");
        uart_cli_send("CS STATUS                 - Get ChipSHOUTER status\r\n");
        uart_cli_send("CS TRIGGER HW <HIGH|LOW>  - Set HW trigger (active high/low w/ pull)\r\n");
        uart_cli_send("CS TRIGGER SW             - Set SW trigger (fires via interrupt)\r\n");
        uart_cli_send("CS VOLTAGE [<150-500>]    - Set/get ChipSHOUTER voltage (V)\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== Clock Generator ==\r\n");
        uart_cli_send("CLOCK [<freq>] [ON|OFF]   - Set/get clock frequency and enable/disable\r\n");
        uart_cli_send("                            Examples: CLOCK 12000000 ON, CLOCK ON, CLOCK OFF\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== Command Shortcuts ==\r\n");
        uart_cli_send("Non-ambiguous shortcuts supported for commands, sub-commands, and arguments.\r\n");
        uart_cli_send("Examples:\r\n");
        uart_cli_send("  STAT → STATUS       GL → GLITCH         P → PINS\r\n");
        uart_cli_send("  TARG B → TARGET BOOTLOADER\r\n");
        uart_cli_send("  SET P 1000 → SET PAUSE 1000             TRIG G R → TRIGGER GPIO RISING\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== Experimental (research — incomplete/unstable, may change or be removed) ==\r\n");
        uart_cli_send("SWD LEAKPROBE <addr>   - Flash-read-leak probe: raw data+RDBUFF+sticky, SRAM-baselined\r\n");
        uart_cli_send("TARGET GLITCH ETSRECON [phases] [reps]  - Equiv-time power recon of boot-ROM RDP-check window; no glitch (def 80/300) [STM32F401]\r\n");
        uart_cli_send("TARGET GLITCH LPCBYPASS [count]         - ADC-gated Vglitch vs CRP-locked LPC (VMIN=depth, WIDTH=dwell; def 1) [LPC]\r\n");
        uart_cli_send("TARGET GLITCH ROMFPB                    - FPB-remap boot-ROM RDP check, read flash over I2C; no glitch [STM32F401]\r\n");
        uart_cli_send("TARGET GLITCH ROMFPBCTL                 - ROMFPB control: same early-attach flow, no FPB patch [STM32F401]\r\n");
        uart_cli_send("TARGET GLITCH ROMGADGET [N|0xADDR]      - SRAM-boot gadget into boot-ROM read loop, SWD-recover byte [STM32F401]\r\n");
        uart_cli_send("TARGET GLITCH SHADOWSCAN [attempts]     - Fast POR+dip timing pre-screen, watch OPTCR RDP byte (def 5000) [STM32F4]\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== External PSU (TENMA 72-2540 / Korad) ==\r\n");
        uart_cli_send("PSU BAUD [rate]        - Show/set PSU UART baud (default 9600; 1200-921600)\r\n");
        uart_cli_send("PSU CURR <mA>          - Set current limit (0-5000 mA)\r\n");
        uart_cli_send("PSU ID                 - Identify the PSU (connectivity check)\r\n");
        uart_cli_send("PSU ON | OFF           - Enable / disable output\r\n");
        uart_cli_send("PSU RELEASE            - Return GP10/11 to the target power group\r\n");
        uart_cli_send("PSU STATUS             - Read Vset/Iset (configured) + Vout/Iout + CV/CC + output state\r\n");
        uart_cli_send("PSU VOLT <mV>          - Set output voltage (0-30000 mV)\r\n");
        uart_cli_send("  UART1 on GP10/GP11 @ 9600 8N1 default (PSU BAUD to change; needs a MAX3232 on the DB9).\r\n");
        uart_cli_send("  While claimed the PSU is the target supply: TARGET POWER ON/OFF/CYCLE and the\r\n");
        uart_cli_send("  auto power-on drive its output; TARGET POWER INT is refused (needs GP10/11);\r\n");
        uart_cli_send("  TARGET POWER EXT + the GP12 crowbar gate stay usable alongside the PSU.\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== General ==\r\n");
        uart_cli_send("PINS                   - Show GPIO pin assignments\r\n");
        uart_cli_send("REBOOT                 - Reboot Raiden Pico\r\n");
        uart_cli_send("STATUS                 - Show current configuration and state\r\n");
        uart_cli_send("VERSION                - Show firmware version and features\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== Glitch Configuration ==\r\n");
        uart_cli_send("GET [PAUSE|WIDTH|GAP|COUNT|VMIN] - Get current glitch parameter(s)\r\n");
        uart_cli_send("SET [PAUSE|WIDTH|GAP|COUNT] [<cycles>] - Set/get glitch parameter(s)\r\n");
        uart_cli_send("       WIDTH/GAP are exact pin times; PIO minimum WIDTH 3, GAP 4 cycles\r\n");
        uart_cli_send("       PAUSE 0 = no pause (min latency); non-zero PAUSE must be >= trigger offset\r\n");
        uart_cli_send("SET BP LIST / CLEAR [slot|ALL]          - List/clear breakpoints\r\n");
        uart_cli_send("SET BP <slot> <name|0xADDR> [HARD|SOFT] - Set FPB breakpoint\r\n");
        uart_cli_send("SET VMIN <mV>             - 0 = WIDTH-only PIO pulse, !=0 = ADC-gated drop\r\n");
        uart_cli_send("                            (CPU-side, drops GP10/11/12 until ADC<VMIN,\r\n");
        uart_cli_send("                             WIDTH cycles act as minimum dwell)\r\n");
        uart_cli_send("  Example: SET WIDTH 150 = 1us (150 cycles × 6.67ns @ 150MHz)\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== Glitch Control ==\r\n");
        uart_cli_send("ARM [ON|OFF|TRACE]     - Arm/disarm/show (TRACE = trigger only, no glitch)\r\n");
        uart_cli_send("       (ARM ON warns if trigger is NONE or target power is OFF)\r\n");
        uart_cli_send("DEBUG [ON|OFF]         - Toggle/show target UART debug display\r\n");
        uart_cli_send("GLITCH                 - Execute single glitch\r\n");
        uart_cli_send("  GP22 (GLITCH_FIRED) = LOGIC marker, asserts at trigger BEFORE pause;\r\n");
        uart_cli_send("       scope GP22->glitch edge to measure the actual PAUSE\r\n");
        uart_cli_send("PINS                   - Show pin configuration\r\n");
        uart_cli_send("REBOOT [BL]            - Reboot Pico (BL = bootloader mode)\r\n");
        uart_cli_send("RESET                  - Reset system\r\n");
        uart_cli_send("STATUS                 - Show current status (incl. GP22 fired-marker level)\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== JTAG Debug Interface (TCK=17, TMS=18, TDI=19, TDO=20, RTCK=21, TRST=15) ==\r\n");
        uart_cli_send("JTAG ABORT             - Clear DP sticky error flags\r\n");
        uart_cli_send("JTAG APREAD <ap> <reg> - Read an AP register (ADIv6 full address)\r\n");
        uart_cli_send("JTAG CTRLSTAT          - Read DP CTRL/STAT (power/sticky status)\r\n");
        uart_cli_send("JTAG DEVICEEN [ap]     - Read MEM-AP CSW + DeviceEn bit6\r\n");
        uart_cli_send("JTAG DPINIT            - ADIv6 JTAG-DP bring-up + debug power request\r\n");
        uart_cli_send("JTAG DPRAW             - Diagnostic: raw DPACC DPIDR scans (ack+data)\r\n");
        uart_cli_send("JTAG DR <value> [bits] - Shift data register (default 32 bits)\r\n");
        uart_cli_send("JTAG IDCODE            - Read device IDCODE\r\n");
        uart_cli_send("JTAG IR <value> [bits] - Shift instruction register (default 4 bits)\r\n");
        uart_cli_send("JTAG MEMDUMP <addr> <nwords> [ap] - Block-read memory via MEM-AP\r\n");
        uart_cli_send("JTAG MEMREAD <addr>[ap]- Read a 32-bit word via MEM-AP\r\n");
        uart_cli_send("JTAG MEMWRITE <addr> <val> [ap] - Write a 32-bit word via MEM-AP\r\n");
        uart_cli_send("JTAG PROBE             - DPINIT + find root ROM table + walk/ID CoreSight parts\r\n");
        uart_cli_send("JTAG RESET             - Reset TAP state machine\r\n");
        uart_cli_send("JTAG SCAN              - Scan chain for devices\r\n");
        uart_cli_send("JTAG TEST              - Diagnostic: print pinmap + RTCK state, exercise IR/DR shift\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== Persistent Config ==\r\n");
        uart_cli_send("CONFIG                    - Dump live settings as a replayable recipe\r\n");
        uart_cli_send("CONFIG RESTORE            - Reload the saved settings (live, no reboot)\r\n");
        uart_cli_send("CONFIG SAVE               - Persist live settings as the power-on defaults\r\n");
        uart_cli_send("CONFIG WIPE               - Reset to defaults, keep the board name\r\n");
        uart_cli_send("CONFIG WIPEALL            - Reset to defaults AND clear the board name\r\n");
        uart_cli_send("                            (alias + glitch params + crowbar; survives make flash)\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== SWD Debug Interface (GP17=SWCLK, GP18=SWDIO) ==\r\n");
        uart_cli_send("SWD                    - Show full SWD command list\r\n");
        uart_cli_send("SWD BPTEST             - FPB breakpoint self-test (BKPT + DWT PC-match + ROM timing)\r\n");
        uart_cli_send("SWD CONNECT[RST]       - Connect to target [under reset]\r\n");
        uart_cli_send("SWD FILL <addr> <val> [n] - Fill memory with pattern\r\n");
        uart_cli_send("SWD HALT / RESUME      - Halt / resume target core\r\n");
        uart_cli_send("SWD IDCODE             - Identify chip\r\n");
        uart_cli_send("SWD OPT / RDP          - Read option bytes / RDP level\r\n");
        uart_cli_send("SWD READ <addr> [n]    - Read memory (hex dump)\r\n");
        uart_cli_send("SWD REGS               - Read core registers\r\n");
        uart_cli_send("SWD RESET [ms|HOLD|RELEASE] - Target reset via nRST (default 100ms)\r\n");
        uart_cli_send("SWD SETREG <reg> <val> - Write core register\r\n");
        uart_cli_send("SWD SNAPSHOT [addr] [len] - Diffable core/SCB/peripheral + SRAM capture (def 0x20000000/256)\r\n");
        uart_cli_send("SWD SPEED [us]         - Get/set clock delay (0=max, def 1)\r\n");
        uart_cli_send("SWD WRITE <addr|region> <val> - Write memory (auto-verify)\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== Target Control ==\r\n");
        uart_cli_send("TARGET <LPC|LPC2|LPC17|STM32F1|STM32F3|STM32F4|STM32L4|NRF52840|NRF> - Set target type (NRF = NRF52840)\r\n");
        uart_cli_send("                       LPC/LPC2 = LPC2xxx ARM7 (CRP@0x1FC)\r\n");
        uart_cli_send("                       LPC17    = LPC Cortex-M family (CRP@0x2FC)\r\n");
        uart_cli_send("                       NRF52840 = Nordic nRF52840, APPROTECT glitch (SWD GP17/18, DEC1 crowbar GP12)\r\n");
        uart_cli_send("TARGET BAUD [<rate>]   - Get/set console baud (default: 115200)\r\n");
        uart_cli_send("TARGET BL CRP          - Read+decode CRP word at 0x1FC [LPC]\r\n");
        uart_cli_send("TARGET BL ERASE <page|ALL WIPE> - Erase flash page or mass erase\r\n");
        uart_cli_send("TARGET BL GET          - Bootloader version + supported commands\r\n");
        uart_cli_send("TARGET BL GID          - Chip product ID\r\n");
        uart_cli_send("TARGET BL GO <addr>    - Jump to address\r\n");
        uart_cli_send("TARGET BL GV           - Get version + option bytes\r\n");
        uart_cli_send("TARGET BL READ <addr> [count] - Read memory (default 256 bytes)\r\n");
        uart_cli_send("TARGET BL RP CONFIRM   - Readout protect (set RDP1) [STM32]\r\n");
        uart_cli_send("TARGET BL RU WIPE      - Readout unprotect (mass erase + remove RDP) [STM32]\r\n");
        uart_cli_send("TARGET BL UNLOCK       - Unlock destructive commands [LPC]\r\n");
        uart_cli_send("TARGET BL WRITE <addr> <hex>  - Write memory (hex byte string)\r\n");
        uart_cli_send("TARGET BOOT0 [HIGH|LOW]  - Set BOOT0 pin (GP13)\r\n");
        uart_cli_send("TARGET BOOT1 [HIGH|LOW]  - Set BOOT1 pin (GP14)\r\n");
        uart_cli_send("TARGET BOOTLOADER [baud] [crystal_khz] - Enter bootloader\r\n");
        uart_cli_send("                   (defaults: 115200 baud, 12000 kHz crystal)\r\n");
        uart_cli_send("TARGET CROWBAR [ON [AHIGH|ALOW] [PSU LOCAL|EXT]|OFF] - Flag a crowbar FET on GP12\r\n");
        uart_cli_send("                   ON forces EXTERNAL + idles the gate, refuses INTERNAL (session-only)\r\n");
        uart_cli_send("TARGET FORMAT [<fmt>]  - Get/set console line format, e.g. 8N1 8E1 7O2 (default: 8N1)\r\n");
        uart_cli_send("TARGET GLITCH APPROTECT [d0 d1 dstep] [w0 w1 wstep] [off settle tries] - nRF52840 APPROTECT 2D glitch sweep (power-cycle, DEC1 crowbar; delay from power-on) [NRF]\r\n");
        uart_cli_send("TARGET GLITCH APPROTECTREL [d0 d1 dstep] [w0 w1 wstep] [off settle tries] - same cold power-cycle, delay from DETECTED nRST(GP15) release edge (de-jittered) [NRF]\r\n");
        uart_cli_send("TARGET GLITCH APPROTECTRST [d0 d1 dstep] [w0 w1 wstep] [reset_hold settle tries] - same, warm nRST(GP15) reboot, VDD stays on [NRF]\r\n");
        uart_cli_send("TARGET GLITCH APPROTECTCAP [d0 d1 dstep] [w0 w1 wstep] [reset_hold settle tries] - same, warm CTRL-AP reboot over SWD (no nRST pad) [NRF]\r\n");
        uart_cli_send("TARGET GLITCH APPROTECTVDD [d0 d1 dstep] [w0 w1 wstep_us] [off settle tries] - EXPERIMENTAL FET-free supply-collapse (pull GP10 power pin(s) LOW to dip VDD; width in us) [NRF]\r\n");
        uart_cli_send("TARGET GLITCH BYPASS [attempts] [bytes] [voltage_mv] - RDP1 POR-glitch + flash dump; voltage_mv skips SWEEP [STM32F1/F4]\r\n");
        uart_cli_send("TARGET GLITCH CLEANWAKE          - Control: SRAM-boot + STOP/wake, no debug, try flash read\r\n");
        uart_cli_send("TARGET GLITCH ERASE              - nRF52840 CTRL-AP ERASEALL mass-erase + recover (destructive) [NRF]\r\n");
        uart_cli_send("TARGET GLITCH GLITCH_REGDUMP [n]  - Glitch + register dump\r\n");
        uart_cli_send("TARGET GLITCH HALT [bytes]       - RDP1 flash dump via SWD+FPB (no glitch)\r\n");
        uart_cli_send("TARGET GLITCH I2CGATE [attempts] [mv] - Glitch boot-ROM RDP check during I2C cmd stretch [STM32F401]\r\n");
        uart_cli_send("TARGET GLITCH I2CPROBE [samples] [us] - SWD-halt mid-stretch, read PC to map RDP-check timing [STM32F401]\r\n");
        uart_cli_send("TARGET GLITCH I2CPULSE [n] [lo] [hi] [step] [w] - PIO ns-resolution rail-pulse sweep (ticks) [STM32F401]\r\n");
        uart_cli_send("TARGET GLITCH LITERAL             - Literal payload test\r\n");
        uart_cli_send("TARGET GLITCH PAYLOAD [V] [n]    - Glitch with SRAM payload\r\n");
        uart_cli_send("TARGET GLITCH REGDUMP             - Register dump payload\r\n");
        uart_cli_send("TARGET GLITCH RESETTEST           - Reset/low-power disruption test\r\n");
        uart_cli_send("TARGET GLITCH SHADOWBYPASS [attempts] [bytes] [voltage_mv] - RDP1 shadow-load glitch; voltage_mv = ADC-gated dip depth [STM32]\r\n");
        uart_cli_send("TARGET GLITCH SHADOWCHAR [n]     - Characterize POR power-up window (t_vdd..t_nrst) for shadow-load glitch\r\n");
        uart_cli_send("TARGET GLITCH SHADOWTRACE [samples] [reps] [hold_nrst] - ADC1/GP27 shunt current trace of POR window (hold_nrst=1 holds core in reset to ID features)\r\n");
        uart_cli_send("TARGET GLITCH SHOT [delay_us] [width_cyc] - nRF52840 single power-cycle crowbar shot, GP22 scope marker [NRF]\r\n");
        uart_cli_send("TARGET GLITCH SHOTRST [delay_us] [width_cyc] [hold_us] - nRF52840 single warm-nRST crowbar shot, GP15 scope trigger [NRF]\r\n");
        uart_cli_send("TARGET GLITCH STATUS             - nRF52840 DPIDR + APPROTECT lock state (CTRL-AP quick probe) [NRF]\r\n");
        uart_cli_send("TARGET GLITCH SWEEP              - Voltage sweep (SRAM retention, ADC on GP26); nRF: GP26 boot-rail profile = VTRIG 1000 3000 0 0\r\n");
        uart_cli_send("TARGET GLITCH TEST <V> [count]  - Basic power glitch test\r\n");
        uart_cli_send("TARGET GLITCH TIMING [name|0xADDR] [samples] [FLASH|BOOTLOADER]\r\n");
        uart_cli_send("                                   - DWT cycle count + ADC shunt timing\r\n");
        uart_cli_send("TARGET GLITCH VMINSWEEP [d0 d1 dstep] [v0 v1 vstep] [off settle tries] - EXPERIMENTAL pass-2 ADC-gated depth scan: sweep dip-depth (VMIN mV) for the clean->corrupt knee [NRF]\r\n");
        uart_cli_send("TARGET GLITCH VTRIG [thresh_mv] [timeout_us] [offset_us] [width_cyc] - nRF52840 GP26 boot-rail profile (width 0: auto-suggest window from app-start droop) / voltage trigger (EXPERIMENTAL) [NRF]\r\n");
        uart_cli_send("TARGET I2C ERASE ALL WIPE - Mass erase flash (destructive) [STM32]\r\n");
        uart_cli_send("TARGET I2C GET [addr7] - Bootloader version + supported commands [STM32]\r\n");
        uart_cli_send("TARGET I2C GID [addr7] - Chip product ID [STM32]\r\n");
        uart_cli_send("TARGET I2C GO <addr>   - Jump to address [STM32]\r\n");
        uart_cli_send("TARGET I2C GV          - Get version + read-protect status [STM32]\r\n");
        uart_cli_send("TARGET I2C PROBE <cmd_hex> - Send arbitrary bootloader command byte [STM32]\r\n");
        uart_cli_send("TARGET I2C READ <addr> <len> [addr7] - Read memory (len 1..256) [STM32]\r\n");
        uart_cli_send("TARGET I2C RP CONFIRM  - Readout protect (set RDP1) [STM32]\r\n");
        uart_cli_send("TARGET I2C RU WIPE     - Readout unprotect (mass erase + remove RDP) [STM32]\r\n");
        uart_cli_send("TARGET I2C SCAN        - Scan I2C bus for bootloader (GP4=SCL/GP5=SDA) [STM32]\r\n");
        uart_cli_send("TARGET I2C SYNC [addr7] - Scan then GET on found address [STM32]\r\n");
        uart_cli_send("TARGET I2C WRITE <addr> <hex>        - Write memory (hex bytes, max 256) [STM32]\r\n");
        uart_cli_send("TARGET POWER [INT|EXT [AHIGH|ALOW]] - Set power group mode\r\n");
        uart_cli_send("                   INT = GP10/11/12 ganged power source (default)\r\n");
        uart_cli_send("                   EXT = GP10 supply, GP11 spare, GP12 crowbar gate\r\n");
        uart_cli_send("TARGET POWER [ON|OFF|CYCLE [ms]]  - Control target power (GP10/11/12)\r\n");
        uart_cli_send("TARGET REBOOT [ms]     - Alias for TARGET POWER CYCLE [ms] (also TARGET POWER REBOOT)\r\n");
        uart_cli_send("                   (drives the PSU output instead while the PSU is claimed)\r\n");
        uart_cli_send("TARGET RESET           - Pulse reset now using the STORED config (GP15 300ms active-low until configured)\r\n");
        uart_cli_send("TARGET RESET [PERIOD <ms>] [PIN <n>] [HIGH|LOW] [IDLE <FLOAT|HOLD>] - Configure only (updates named fields; then bare RESET to pulse)\r\n");
        uart_cli_send("                         IDLE FLOAT=high-Z after pulse (TREF-safe default); HOLD=keep driving (reliable nRST on Nucleo)\r\n");
        uart_cli_send("                   (defaults: 300ms, GP15, active low)\r\n");
        uart_cli_send("TARGET RESPONSE        - Show response from target\r\n");
        uart_cli_send("TARGET SEND <hex|\"text\"> - Send hex bytes or quoted text (appends \\r)\r\n");
        uart_cli_send("                   Examples: 3F, 68656C6C6F, \"hello\"\r\n");
        uart_cli_send("TARGET SYNC [baud] [crystal_khz] [reset_delay_ms] [retries] - Reset + bootloader\r\n");
        uart_cli_send("                   (defaults: 115200, 12000, 500ms, 5 retries)\r\n");
        uart_cli_send("TARGET TERM [<baud>] [<fmt>] [AUTO] - Interactive console (raw host<->target); Ctrl-] to exit\r\n");
        uart_cli_send("                   (AUTO sends 0x7F autobaud sync on connect; optional baud sets rate)\r\n");
        uart_cli_send("TARGET TIMEOUT [<ms>]  - Get/set transparent bridge timeout (default: 50ms)\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== Trigger Configuration ==\r\n");
        uart_cli_send("TRIGGER [NONE|GPIO|UART|I2C] - Configure/show trigger\r\n");
        uart_cli_send("TRIGGER GPIO <RISING|FALLING> - GPIO trigger on GP3\r\n");
        uart_cli_send("TRIGGER I2C [cmd_hex] [CMDACK|POSTACK|CSACK|STOP] - Fire std glitch (GP2/GP7) on a\r\n");
        uart_cli_send("                         bit-banged I2C bootloader command (cmd 0/omit=any); anchor on the\r\n");
        uart_cli_send("                         cmd-byte ACK (default), post-ACK, checksum ACK, or after STOP [STM32]\r\n");
        uart_cli_send("TRIGGER NONE           - Disable trigger\r\n");
        uart_cli_send("TRIGGER UART <byte> [TX|RX] - UART byte trigger (TX=Raiden TX, RX=Raiden RX)\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== XY Platform (Grbl) ==\r\n");
        uart_cli_send("GRBL AUTOHOME          - Auto-home the XY platform (limit switches)\r\n");
        uart_cli_send("GRBL DEBUG             - Debug RX FIFO status\r\n");
        uart_cli_send("GRBL HOME              - Move to home position (0,0)\r\n");
        uart_cli_send("GRBL MOVE <X> <Y> [F]  - Move to absolute position (mm, feedrate mm/min)\r\n");
        uart_cli_send("GRBL POS               - Get current XYZ position\r\n");
        uart_cli_send("GRBL RESET             - Soft reset Grbl controller\r\n");
        uart_cli_send("GRBL SEND <gcode>      - Send raw G-code command\r\n");
        uart_cli_send("GRBL SET HOME          - Set current position as home (0,0,0)\r\n");
        uart_cli_send("GRBL STEP <DX> <DY> [F]- Move relative distance (mm, feedrate mm/min)\r\n");
        uart_cli_send("GRBL TEST              - Test UART loopback\r\n");
        uart_cli_send("GRBL UNLOCK            - Unlock alarm (enable movement without homing)\r\n");
        uart_cli_send("  -- Z axis (setup only; separate from XY, not used in sweeps) --\r\n");
        uart_cli_send("GRBL Z MOVE <Z> [F]    - Move Z to absolute position (mm, feedrate mm/min)\r\n");
        uart_cli_send("GRBL Z POS             - Get current Z (and XY) position\r\n");
        uart_cli_send("GRBL Z STEP <DZ> [F]   - Move Z relative distance (mm, feedrate mm/min)\r\n");
        uart_cli_send("GRBL Z ZERO            - Set current Z as zero (G92 Z0; XY origin untouched)\r\n");
        uart_cli_send("\r\n");

    } else if (strcmp(parts->parts[0], "VERSION") == 0) {
        uart_cli_printf("%s\r\n", command_parser_version());
    } else if (strcmp(parts->parts[0], "CONFIG") == 0) {
        // Persistent settings store: alias + default glitch params + crowbar
        // bench declaration. Bare CONFIG dumps a REPLAYABLE recipe (the exact
        // commands to recreate the current live settings — this is what
        // scripts/flash.sh captures and replays across a reflash). SAVE snapshots
        // live -> flash; RESTORE reloads saved -> live with no reboot; WIPE resets
        // to defaults but keeps the board name; WIPEALL also clears the name.
        if (parts->count == 1) {
            glitch_config_t *cfg = glitch_get_config();
            const char *a = board_config_alias();
            uart_cli_send("# Raiden config (replayable — paste these back to restore)\r\n");
            if (a[0]) {
                uart_cli_printf("SET NAME %s\r\n", a);
            } else {
                uart_cli_send("# (alias unset)\r\n");
            }
            uart_cli_printf("SET PAUSE %u\r\n", cfg->pause_cycles);
            uart_cli_printf("SET WIDTH %u\r\n", cfg->width_cycles);
            uart_cli_printf("SET GAP %u\r\n", cfg->gap_cycles);
            uart_cli_printf("SET VMIN %u\r\n", cfg->vmin_mv);
            uart_cli_printf("SET COUNT %u\r\n", cfg->count);
            if (target_crowbar_flagged()) {
                uart_cli_printf("TARGET CROWBAR ON %s PSU %s\r\n",
                                target_crowbar_gate_active_high() ? "AHIGH" : "ALOW",
                                target_crowbar_psu_source() == PSU_SRC_LOCAL ? "LOCAL" : "EXT");
            } else {
                uart_cli_send("TARGET CROWBAR OFF\r\n");
            }
            // Is the live state already what a reboot would restore?
            const board_config_t *s = board_config();
            bool differs = cfg->pause_cycles != s->glitch_pause ||
                           cfg->width_cycles != s->glitch_width ||
                           cfg->gap_cycles   != s->glitch_gap ||
                           cfg->vmin_mv      != s->glitch_vmin_mv ||
                           cfg->count        != s->glitch_count ||
                           (target_crowbar_flagged() ? 1 : 0) != s->crowbar_flagged ||
                           (uint8_t)target_crowbar_psu_source() != s->crowbar_psu_source ||
                           (target_crowbar_gate_active_high() ? 1 : 0) != s->crowbar_active_high;
            uart_cli_printf("# saved: %s\r\n",
                            differs ? "differs from live — CONFIG SAVE to persist"
                                    : "matches live");
        } else if (parts->count != 2) {
            api_error("ERROR: Usage: CONFIG [SAVE|RESTORE|WIPE|WIPEALL]\r\n");
            goto api_response;
        } else if (strcmp(parts->parts[1], "SAVE") == 0) {
            system_flags_t *nf = glitch_get_flags();
            config_snapshot_live(board_config());
            if (!board_config_save(nf->armed)) {
                api_error("ERROR: Could not save config (DISARM first — flash write is blocked while ARMED)\r\n");
                goto api_response;
            }
            uart_cli_send("OK: config saved — these settings are now the power-on defaults\r\n");
        } else if (strcmp(parts->parts[1], "RESTORE") == 0) {
            config_apply_to_live(board_config());
            uart_cli_send("OK: config restored from the saved record (live now, no reboot)\r\n");
        } else if (strcmp(parts->parts[1], "WIPE") == 0) {
            // Reset glitch + crowbar to factory defaults but KEEP the board name.
            system_flags_t *nf = glitch_get_flags();
            char keep[BOARD_ALIAS_MAXLEN + 1];
            strncpy(keep, board_config_alias(), BOARD_ALIAS_MAXLEN);
            keep[BOARD_ALIAS_MAXLEN] = '\0';
            board_config_defaults(board_config());
            board_config_set_alias(keep);
            config_apply_to_live(board_config());
            if (!board_config_save(nf->armed)) {
                api_error("ERROR: Could not save config (DISARM first — flash write is blocked while ARMED)\r\n");
                goto api_response;
            }
            uart_cli_printf("OK: config wiped to defaults (name '%s' kept)\r\n",
                            keep[0] ? keep : "(unset)");
        } else if (strcmp(parts->parts[1], "WIPEALL") == 0) {
            // Nuclear: factory defaults INCLUDING the board name.
            system_flags_t *nf = glitch_get_flags();
            board_config_defaults(board_config());
            config_apply_to_live(board_config());
            if (!board_config_save(nf->armed)) {
                api_error("ERROR: Could not save config (DISARM first — flash write is blocked while ARMED)\r\n");
                goto api_response;
            }
            uart_cli_send("OK: all config wiped to factory defaults (name cleared) — reboot to apply the USB name change\r\n");
        } else {
            // match_and_replace() already rejects unknowns, but keep this explicit.
            api_error_printf("ERROR: Unknown CONFIG sub-command '%s'\r\n", parts->parts[1]);
        }
    } else if (strcmp(parts->parts[0], "STATUS") == 0) {
        glitch_config_t *cfg = glitch_get_config();
        system_flags_t *flags = glitch_get_flags();

        // Check chip variant and package
        uint32_t chip_id = sysinfo_hw->chip_id;
        uint32_t revision = sysinfo_hw->gitref_rp2350;
        uint32_t package_sel = sysinfo_hw->package_sel;  // 0=QFN60, 1=QFN80

        // Determine variant and package from PACKAGE_SEL register
        // PACKAGE_SEL: 0 = QFN-60 (RP2350A, 30 GPIOs), 1 = QFN-80 (RP2350B, 48 GPIOs, PSRAM)
        const char *variant;
        const char *package;
        bool has_psram;
        uint32_t num_gpios;

        if (package_sel == 1) {
            variant = "B";
            package = "QFN-80";
            has_psram = true;
            num_gpios = 48;
        } else {
            variant = "A";
            package = "QFN-60";
            has_psram = false;
            num_gpios = 30;
        }

        // Check for WiFi model (compile-time detection)
        #ifdef RASPBERRYPI_PICO2_W
        const char *wifi_str = " W";
        #else
        const char *wifi_str = "";
        #endif

        uart_cli_send("=== System Status ===\r\n\r\n");

        // System info
        uart_cli_send("== System ==\r\n");
        uart_cli_printf("Model:        Raspberry Pi Pico 2%s\r\n", wifi_str);
        uart_cli_printf("Chip:         RP2350%s (%s, %u GPIOs)\r\n", variant, package, num_gpios);
        if (has_psram) {
            uart_cli_printf("Memory:       PSRAM\r\n");
        }
        uart_cli_printf("Chip ID:      0x%08x\r\n", chip_id);
        uart_cli_printf("Revision:     0x%08x\r\n", revision);
        {
            const char *usb_serial = board_config_serial();
            const char *a = board_config_alias();
            uart_cli_printf("USB Alias:    %s\r\n", a[0] ? a : "(unset)");
            uart_cli_printf("USB Mfr/Prod: %s / %s\r\n", RAIDEN_USB_MANUFACTURER, a[0] ? a : "unnamed");
            uart_cli_printf("USB Serial:   %s\r\n", usb_serial);
            if (a[0]) {
                uart_cli_printf("USB Device:   /dev/%s\r\n", a);
            } else {
                uart_cli_printf("USB Device:   /dev/serial/by-id/usb-Raiden_Pico_%s-if00\r\n", usb_serial);
            }
        }
        uart_cli_printf("API Mode:     %s\r\n", api_mode ? "ON" : "OFF");
        uart_cli_send("\r\n");

        // Glitch parameters
        uart_cli_send("== Glitch Parameters ==\r\n");
        uint32_t count = glitch_get_count();  // Check count first (updates armed flag if PIO fired)
        uart_cli_printf("Armed:        %s\r\n", flags->armed ? "YES" : "NO");
        uart_cli_printf("Glitch Count: %u\r\n", count);
        uart_cli_printf("Pause:        %u cycles (%.2f us)\r\n", cfg->pause_cycles, cfg->pause_cycles / 150.0f);
        uart_cli_printf("Width:        %u cycles (%.2f us)\r\n", cfg->width_cycles, cfg->width_cycles / 150.0f);
        uart_cli_printf("Gap:          %u cycles (%.2f us)\r\n", cfg->gap_cycles, cfg->gap_cycles / 150.0f);
        uart_cli_printf("Count:        %u\r\n", cfg->count);
        uart_cli_printf("Output Pins:  GP%u (normal), GP%u (inverted)\r\n", PIN_GLITCH_OUT, PIN_GLITCH_OUT_INV);
        // Pad input level — valid whether GP22 is SIO- or PIO-driven. LOW from ARM
        // until a fire; HIGH after (until the next ARM).
        uart_cli_printf("Fired (GP%u): %s\r\n", PIN_GLITCH_FIRED, gpio_get(PIN_GLITCH_FIRED) ? "HIGH" : "LOW");
        uart_cli_send("\r\n");

        // Trigger configuration
        uart_cli_send("== Trigger ==\r\n");
        const char* trigger_str = "NONE";
        if (cfg->trigger == TRIGGER_GPIO) {
            trigger_str = "GPIO";
        } else if (cfg->trigger == TRIGGER_UART) {
            trigger_str = "UART";
        }
        uart_cli_printf("Type:         %s\r\n", trigger_str);
        if (cfg->trigger == TRIGGER_GPIO) {
            uart_cli_printf("Pin:          GP%u\r\n", cfg->trigger_pin);
            uart_cli_printf("Edge:         %s\r\n", cfg->trigger_edge == EDGE_RISING ? "RISING" : "FALLING");
        } else if (cfg->trigger == TRIGGER_UART) {
            uart_cli_printf("Byte:         0x%02X (%u)\r\n", cfg->trigger_byte, cfg->trigger_byte);
            uart_cli_printf("Pin:          GP%u (%s)\r\n", cfg->trigger_uart_pin,
                           cfg->trigger_uart_pin == 4 ? "TX" : "RX");
        }
        uart_cli_send("\r\n");

        // Target configuration
        extern target_type_t target_get_type(void);
        extern bool target_get_debug(void);
        extern uint32_t target_get_timeout(void);
        extern bool target_power_get_state(void);

        uart_cli_send("== Target ==\r\n");
        target_type_t target_type = target_get_type();
        const char* target_type_str = "NONE";
        if (target_is_lpc(target_type)) {
            target_type_str = lpc_get_target_info_for(target_type)->name;
        } else if (target_is_stm32(target_type)) {
            const stm32_target_info_t *info = stm32_get_target_info(target_type);
            target_type_str = info ? info->name : "STM32";
        } else if (target_is_nrf(target_type)) {
            target_type_str = "nRF52840";
        }
        uart_cli_printf("Type:         %s\r\n", target_type_str);
        extern bool psu_is_active(void);
        if (target_get_power_mode() == POWER_MODE_EXTERNAL) {
            uart_cli_printf("Power mode:   EXTERNAL (GP10 supply enable, GP11 spare, GP12 crowbar gate %s)\r\n",
                            target_crowbar_gate_active_high() ? "active-HIGH/idle-LOW"
                                                              : "active-LOW/idle-HIGH");
            if (psu_is_active()) {
                extern bool psu_supply_state(bool *on);
                bool on;
                uart_cli_printf("Supply (PSU): %s\r\n",
                                !psu_supply_state(&on) ? "NO RESPONSE" : on ? "ON" : "OFF");
            } else {
                uart_cli_printf("Supply (GP10):%s\r\n", target_power_get_state() ? " ON" : " OFF");
            }
        } else {
            uart_cli_send("Power mode:   INTERNAL (GP10/11/12 ganged source)\r\n");
            if (psu_is_active()) {
                extern bool psu_supply_state(bool *on);
                bool on;
                uart_cli_printf("Supply (PSU): %s  (GP10/11 = PSU UART)\r\n",
                                !psu_supply_state(&on) ? "NO RESPONSE" : on ? "ON" : "OFF");
            } else {
                uart_cli_printf("Power (GP10/11/12): %s\r\n", target_power_get_state() ? "ON" : "OFF");
            }
        }
        if (target_crowbar_flagged()) {
            uart_cli_printf("Crowbar bench: ON (gate %s, PSU %s) — INTERNAL refused\r\n",
                            target_crowbar_gate_active_high() ? "AHIGH" : "ALOW",
                            target_crowbar_psu_source() == PSU_SRC_LOCAL
                                ? "LOCAL (Pico UART)" : "EXTERNAL (host/USB)");
        }
        uart_cli_printf("Reset (GP15): HIGH, LOW 300ms pulse\r\n");
        uart_cli_printf("Debug Mode:   %s\r\n", target_get_debug() ? "ON" : "OFF");
        uart_cli_printf("UART Timeout: %u ms\r\n", target_get_timeout());

        // Hardware UART ownership (uart_mux): who holds each peripheral right now.
        uart_cli_send("\r\n== UARTs ==\r\n");
        for (uint n = 0; n < 2; n++) {
            uart_owner_t o = uart_mux_owner(n);
            if (o == UART_OWNER_NONE) {
                uart_cli_printf("UART%u:        free\r\n", n);
            } else {
                uint8_t tx, rx;
                uart_mux_pins(o, &tx, &rx);
                uart_cli_printf("UART%u:        %s (GP%u/GP%u) %lu %s\r\n", n, uart_mux_name(o), tx, rx,
                                (unsigned long)uart_mux_get_baud(o), uart_mux_line_str(o));
            }
        }

        uart_cli_send("\r\n");
        uart_cli_send("== Clock Generator ==\r\n");
        uint32_t clock_freq = clock_get_frequency();
        bool clock_enabled = clock_is_enabled();
        if (clock_freq == 0) {
            uart_cli_send("Status:       Not configured\r\n");
        } else {
            uart_cli_printf("Frequency:    %u Hz\r\n", clock_freq);
            uart_cli_printf("Status:       %s\r\n", clock_enabled ? "ON" : "OFF");
            uart_cli_send("Pin:          GP6\r\n");
        }

    } else if (strcmp(parts->parts[0], "SET") == 0) {
        glitch_config_t *cfg = glitch_get_config();

        if (parts->count == 1) {
            // Show all current glitch parameters
            uart_cli_send("Current glitch parameters:\r\n");
            uart_cli_printf("  PAUSE: %u cycles (%.2f us)\r\n", cfg->pause_cycles, cfg->pause_cycles / 150.0f);
            uart_cli_printf("  WIDTH: %u cycles (%.2f us)\r\n", cfg->width_cycles, cfg->width_cycles / 150.0f);
            uart_cli_printf("  GAP:   %u cycles (%.2f us)\r\n", cfg->gap_cycles, cfg->gap_cycles / 150.0f);
            uart_cli_printf("  VMIN:  %u mV (%s)\r\n", cfg->vmin_mv,
                            cfg->vmin_mv == 0 ? "disabled — WIDTH-only PIO pulse" : "ADC-gated CPU drop, WIDTH = min dwell");
            uart_cli_printf("  COUNT: %u\r\n", cfg->count);
        } else if (strcmp(parts->parts[1], "BREAKPOINT") == 0 || strcmp(parts->parts[1], "BP") == 0) {
            // SET BREAKPOINT <slot> <name|0xADDR> [HARD|SOFT]
            // SET BREAKPOINT LIST
            // SET BREAKPOINT CLEAR [slot|ALL]
            #include "stm32_breakpoints.h"
            if (parts->count == 2 || (parts->count == 3 && strcasecmp(parts->parts[2], "LIST") == 0)) {
                swd_bp_list();
            } else if (parts->count >= 3 && strcasecmp(parts->parts[2], "CLEAR") == 0) {
                if (parts->count >= 4 && strcasecmp(parts->parts[3], "ALL") == 0) {
                    swd_bp_clear_all();
                } else if (parts->count >= 4) {
                    uint32_t slot;
                    if (!parse_u32(parts->parts[3], 0, &slot)) {
                        api_error("ERROR: Invalid slot number\r\n");
                        goto api_response;
                    }
                    swd_bp_clear_hard(slot);
                } else {
                    swd_bp_clear_all();
                }
            } else if (parts->count >= 4) {
                uint32_t slot;
                if (!parse_u32(parts->parts[2], 0, &slot)) {
                    api_error("ERROR: Usage: SET BREAKPOINT <slot 0-5> <name|0xADDR> [HARD|SOFT]\r\n");
                    goto api_response;
                }

                const char *bp_arg = parts->parts[3];
                uint32_t addr = 0;
                const char *bp_name = NULL;

                // Resolve name or address
                extern target_type_t target_get_type(void);
                const stm32_bp_table_t *table = stm32_get_breakpoints(target_get_type());
                if (bp_arg[0] == '0' && (bp_arg[1] == 'x' || bp_arg[1] == 'X')) {
                    addr = strtoul(bp_arg, NULL, 16);
                    if (table) {
                        const stm32_bp_entry_t *e = stm32_find_breakpoint(table, bp_arg);
                        if (e) bp_name = e->name;
                    }
                } else {
                    if (!table) {
                        api_error("ERROR: Set TARGET type first for named breakpoints\r\n");
                        goto api_response;
                    }
                    const stm32_bp_entry_t *e = stm32_find_breakpoint(table, bp_arg);
                    if (!e) {
                        api_error_printf("ERROR: Unknown breakpoint '%s'\r\n", bp_arg);
                        goto api_response;
                    }
                    addr = e->addr;
                    bp_name = e->name;
                }

                // Hard or soft?
                bool soft = false;
                if (parts->count >= 5) {
                    if (strcasecmp(parts->parts[4], "SOFT") == 0) soft = true;
                }

                if (soft) {
                    swd_bp_set_soft(addr, bp_name);
                } else {
                    swd_bp_set_hard(slot, addr, bp_name);
                }
            } else {
                uart_cli_send("Usage: SET BREAKPOINT <slot 0-5> <name|0xADDR> [HARD|SOFT]\r\n");
                uart_cli_send("       SET BREAKPOINT LIST\r\n");
                uart_cli_send("       SET BREAKPOINT CLEAR [slot|ALL]\r\n");
            }
        } else if (strcmp(parts->parts[1], "NAME") == 0) {
            // SET NAME <alias> — persist the per-board USB alias (iProduct).
            // SET NAME - (a lone dash) clears it. Takes effect on next
            // reboot/replug: USB descriptors are read once at enumeration and
            // cached by the host.
            if (parts->count != 3) {
                api_error_printf("ERROR: Usage: SET NAME <alias>  (A-Z a-z 0-9 . _ - ; max %d chars; '-' clears)\r\n",
                                 BOARD_ALIAS_MAXLEN);
                goto api_response;
            }
            // Alias is case-sensitive — use the original-case token, not the
            // uppercased dispatch copy.
            const char *want = parts->raw_parts[2];
            bool clearing = (strcmp(want, "-") == 0);
            if (clearing) want = "";
            if (!board_config_set_alias(want)) {
                api_error_printf("ERROR: Invalid alias '%s' (allowed: A-Z a-z 0-9 . _ - ; max %d chars)\r\n",
                                 parts->raw_parts[2], BOARD_ALIAS_MAXLEN);
                goto api_response;
            }
            system_flags_t *nf = glitch_get_flags();
            if (!board_config_save(nf->armed)) {
                api_error("ERROR: Could not save alias (DISARM first — flash write is blocked while ARMED)\r\n");
                goto api_response;
            }
            const char *now = board_config_alias();
            if (now[0]) {
                uart_cli_printf("OK: alias saved as '%s' — reboot to apply (USB: %s / %s)\r\n", now, RAIDEN_USB_MANUFACTURER, now);
                uart_cli_printf("     by-id: /dev/serial/by-id/usb-Raiden_Pico_%s_%s-if00\r\n", now, board_config_serial());
                uart_cli_printf("     With the udev rule installed, also: /dev/%s\r\n", now);
            } else {
                uart_cli_printf("OK: alias cleared — reboot to apply (USB: %s, unnamed)\r\n", RAIDEN_USB_MANUFACTURER);
            }
        } else if (parts->count != 3) {
            uart_cli_send("ERROR: Usage: SET <PAUSE|WIDTH|GAP|COUNT|VMIN> <value>\r\n");
            uart_cli_send("       PAUSE/WIDTH/GAP value is system clock cycles (150MHz = 6.67ns per cycle)\r\n");
            uart_cli_send("       VMIN value is millivolts (0 = disabled)\r\n");
            uart_cli_send("       SET NAME <alias> sets the per-board USB alias (see HELP)\r\n");
            goto api_response;
        } else {
            uint32_t value;
            // Strict base-10 parse: atoi() silently turned garbage ("abc", "5us")
            // into 0/5. Base 10, not 0, so a leading zero isn't read as octal.
            if (!parse_u32(parts->parts[2], 10, &value)) {
                api_error_printf("ERROR: Invalid %s value '%s' (expected a non-negative integer)\r\n",
                                 parts->parts[1], parts->parts[2]);
                goto api_response;
            }

            if (strcmp(parts->parts[1], "PAUSE") == 0) {
                // A non-zero PAUSE below a positive trigger-pipeline offset cannot be
                // compensated (it would clamp to minimum latency and silently fire
                // early). Reject it. PAUSE 0 (= no pause) is always allowed; negative
                // offsets (e.g. UART) have no lower bound.
                int32_t off = glitch_get_pause_offset();
                if (value != 0 && off > 0 && value < (uint32_t)off) {
                    api_error_printf("ERROR: PAUSE %u below the current trigger's pipeline offset "
                                     "(%d cycles). Use PAUSE 0 (no pause) or PAUSE >= %d.\r\n",
                                     value, off, off);
                } else {
                    glitch_set_pause(value);
                    uart_cli_printf("OK: PAUSE set to %u cycles (%.2f us)\r\n", value, value / 150.0f);
                }
            } else if (strcmp(parts->parts[1], "WIDTH") == 0) {
                glitch_set_width(value);
                uart_cli_printf("OK: WIDTH set to %u cycles (%.2f us)\r\n", value, value / 150.0f);
                if (value < GLITCH_PULSE_MIN_WIDTH) {
                    // Accepted (WIDTH 0 is documented for VMIN mode), but say what the
                    // PIO pulse will actually be rather than let it pass silently.
                    uart_cli_printf("NOTE: PIO pulse minimum is %u cycles (%.1f ns); GP2/GP12 pulses will be %u cycles\r\n",
                                    GLITCH_PULSE_MIN_WIDTH, GLITCH_PULSE_MIN_WIDTH * 1000.0f / 150.0f,
                                    GLITCH_PULSE_MIN_WIDTH);
                }
            } else if (strcmp(parts->parts[1], "GAP") == 0) {
                glitch_set_gap(value);
                uart_cli_printf("OK: GAP set to %u cycles (%.2f us)\r\n", value, value / 150.0f);
                if (value < GLITCH_PULSE_MIN_GAP) {
                    uart_cli_printf("NOTE: PIO gap minimum is %u cycles (%.1f ns); gaps between COUNT>1 pulses will be %u cycles\r\n",
                                    GLITCH_PULSE_MIN_GAP, GLITCH_PULSE_MIN_GAP * 1000.0f / 150.0f,
                                    GLITCH_PULSE_MIN_GAP);
                }
            } else if (strcmp(parts->parts[1], "VMIN") == 0) {
                glitch_set_vmin(value);
                if (value == 0) {
                    uart_cli_send("OK: VMIN disabled — WIDTH-only PIO pulse mode\r\n");
                } else {
                    // Dwell uses integer cycles/150 us — so WIDTH < 150 (< 1us)
                    // truncates to 0. Print the actual dwell that'll be applied.
                    uart_cli_printf("OK: VMIN set to %u mV (%.3f V) — ADC-gated CPU drop, dwell=%uus (WIDTH %u cycles / 150)\r\n",
                                    value, value / 1000.0f, cfg->width_cycles / 150, cfg->width_cycles);
                }
            } else if (strcmp(parts->parts[1], "COUNT") == 0) {
                glitch_set_count(value);
                uart_cli_printf("OK: COUNT set to %u\r\n", value);
            } else {
                api_error_printf("ERROR: Unknown variable '%s' (use PAUSE/WIDTH/GAP/COUNT/VMIN)\r\n", parts->parts[1]);
            }
        }

    } else if (strcmp(parts->parts[0], "GET") == 0) {
        glitch_config_t *cfg = glitch_get_config();

        if (parts->count == 1) {
            // Show all glitch parameters
            uart_cli_printf("PAUSE: %u cycles (%.2f us)\r\n", cfg->pause_cycles, cfg->pause_cycles / 150.0f);
            uart_cli_printf("WIDTH: %u cycles (%.2f us)\r\n", cfg->width_cycles, cfg->width_cycles / 150.0f);
            uart_cli_printf("GAP:   %u cycles (%.2f us)\r\n", cfg->gap_cycles, cfg->gap_cycles / 150.0f);
            uart_cli_printf("VMIN:  %u mV (%s)\r\n", cfg->vmin_mv,
                            cfg->vmin_mv == 0 ? "disabled" : "ADC-gated CPU drop");
            uart_cli_printf("COUNT: %u\r\n", cfg->count);
        } else if (parts->count != 2) {
            uart_cli_send("ERROR: Usage: GET <PAUSE|WIDTH|GAP|COUNT|VMIN|NAME>\r\n");
            goto api_response;
        } else {
            if (strcmp(parts->parts[1], "PAUSE") == 0) {
                uart_cli_printf("%u cycles (%.2f us)\r\n", cfg->pause_cycles, cfg->pause_cycles / 150.0f);
            } else if (strcmp(parts->parts[1], "WIDTH") == 0) {
                uart_cli_printf("%u cycles (%.2f us)\r\n", cfg->width_cycles, cfg->width_cycles / 150.0f);
            } else if (strcmp(parts->parts[1], "GAP") == 0) {
                uart_cli_printf("%u cycles (%.2f us)\r\n", cfg->gap_cycles, cfg->gap_cycles / 150.0f);
            } else if (strcmp(parts->parts[1], "VMIN") == 0) {
                if (cfg->vmin_mv == 0) {
                    uart_cli_send("0 mV (disabled)\r\n");
                } else {
                    uart_cli_printf("%u mV (%.3f V)\r\n", cfg->vmin_mv, cfg->vmin_mv / 1000.0f);
                }
            } else if (strcmp(parts->parts[1], "COUNT") == 0) {
                uart_cli_printf("%u\r\n", cfg->count);
            } else if (strcmp(parts->parts[1], "NAME") == 0) {
                const char *a = board_config_alias();
                if (a[0]) {
                    uart_cli_printf("%s  (USB: %s / %s)\r\n", a, RAIDEN_USB_MANUFACTURER, a);
                } else {
                    uart_cli_printf("(unset)  (USB: %s)\r\n", RAIDEN_USB_MANUFACTURER);
                }
            } else {
                api_error_printf("ERROR: Unknown variable '%s' (use PAUSE/WIDTH/GAP/COUNT/VMIN/NAME)\r\n", parts->parts[1]);
            }
        }

    } else if (strcmp(parts->parts[0], "ARM") == 0) {
        if (parts->count == 1) {
            // Query ARM status
            system_flags_t* flags = glitch_get_flags();
            if (flags->armed) {
                uart_cli_send("ARMED\r\n");
            } else {
                uart_cli_send("DISARMED\r\n");
            }
        } else if (parts->count == 2) {
            if (strcmp(parts->parts[1], "ON") == 0) {
                // Authoritative PAUSE-vs-offset guard (also catches PAUSE set before the
                // trigger type). A non-zero PAUSE below a positive offset can't be
                // compensated; refuse to arm rather than glitch at the wrong time.
                glitch_config_t *gc = glitch_get_config();
                int32_t off = glitch_get_pause_offset();
                if (gc->pause_cycles != 0 && off > 0 && gc->pause_cycles < (uint32_t)off) {
                    api_error_printf("ERROR: PAUSE %u below the trigger's pipeline offset (%d cycles) "
                                     "— set PAUSE 0 or >= %d before arming.\r\n",
                                     gc->pause_cycles, off, off);
                } else if (glitch_arm()) {
                    // Advisory warnings — armed either way, but these usually mean the
                    // glitch won't do what the user expects.
                    if (gc->trigger == TRIGGER_NONE) {
                        uart_cli_send("WARNING: no trigger set (TRIGGER NONE) — only a manual GLITCH will fire\r\n");
                    }
                    extern bool psu_is_active(void);
                    extern bool psu_supply_state(bool *on);
                    bool psu_on;
                    if (psu_is_active() && !psu_supply_state(&psu_on)) {
                        uart_cli_send("WARNING: PSU not responding — can't confirm target power\r\n");
                    } else if (!target_power_get_state()) {
                        uart_cli_send("WARNING: target power is OFF — glitch will not affect the target\r\n");
                    }
                    uart_cli_send("OK: System armed\r\n");
                } else {
                    uart_cli_send("ERROR: Failed to arm system\r\n");
                }
            } else if (strcmp(parts->parts[1], "TRACE") == 0) {
                if (glitch_arm_trace()) {
                    uart_cli_send("OK: Trace armed (trigger only, no glitch pulse)\r\n");
                } else {
                    uart_cli_send("ERROR: Failed to arm trace\r\n");
                }
            } else if (strcmp(parts->parts[1], "OFF") == 0) {
                glitch_disarm();
                uart_cli_send("OK: System disarmed\r\n");
            } else {
                api_error("ERROR: Usage: ARM <ON|OFF|TRACE>\r\n");
                goto api_response;
            }
        } else {
            api_error("ERROR: Usage: ARM [ON|OFF]\r\n");
            goto api_response;
        }

    } else if (strcmp(parts->parts[0], "CLOCK") == 0) {
        if (parts->count == 1) {
            // Show current clock status
            uint32_t freq = clock_get_frequency();
            bool enabled = clock_is_enabled();
            if (freq == 0) {
                uart_cli_send("Clock: not configured\r\n");
            } else {
                uart_cli_printf("Clock: %u Hz (%s)\r\n", freq, enabled ? "ON" : "OFF");
            }
        } else {
            // Parse arguments: CLOCK [freq] [ON|OFF]
            uint32_t new_freq = 0;
            bool set_freq = false;
            bool set_enable = false;
            bool enable = false;

            for (int i = 1; i < parts->count; i++) {
                if (strcmp(parts->parts[i], "ON") == 0) {
                    set_enable = true;
                    enable = true;
                } else if (strcmp(parts->parts[i], "OFF") == 0) {
                    set_enable = true;
                    enable = false;
                } else {
                    // Try to parse as frequency
                    new_freq = atoi(parts->parts[i]);
                    if (new_freq > 0) {
                        set_freq = true;
                    }
                }
            }

            // Apply changes
            if (set_freq) {
                clock_set_frequency(new_freq);
                uart_cli_printf("OK: Clock frequency set to %u Hz\r\n", new_freq);
            }

            if (set_enable) {
                if (enable) {
                    if (clock_get_frequency() == 0) {
                        uart_cli_send("ERROR: Set frequency first\r\n");
                        goto api_response;
                    }
                    clock_enable();
                    uart_cli_send("OK: Clock enabled\r\n");
                } else {
                    clock_disable();
                    uart_cli_send("OK: Clock disabled\r\n");
                }
            }

            // Show final status if both were set
            if (set_freq && set_enable && enable) {
                uart_cli_printf("Clock running at %u Hz\r\n", clock_get_frequency());
            }

            if (!set_freq && !set_enable) {
                api_error("ERROR: Usage: CLOCK <freq> [ON|OFF] or CLOCK ON|OFF\r\n");
            }
        }

    } else if (strcmp(parts->parts[0], "GLITCH") == 0) {
        if (glitch_execute()) {
            uart_cli_send("OK: Glitch executed\r\n");
        } else {
            uart_cli_send("ERROR: Failed to execute glitch\r\n");
        }

    } else if (strcmp(parts->parts[0], "RESET") == 0) {
        glitch_reset();
        uart_cli_send("OK: System reset\r\n");

    } else if (strcmp(parts->parts[0], "REBOOT") == 0) {
        // Check for bootloader argument
        if (parts->count >= 2 && strcmp(parts->parts[1], "BL") == 0) {
            uart_cli_send("Rebooting into bootloader mode...\r\n");
            sleep_ms(100);  // Give time for message to be sent
            reset_usb_boot(0, 0);  // Reboot into USB bootloader
        } else {
            uart_cli_send("Rebooting Pico...\r\n");
            sleep_ms(100);  // Give time for message to be sent
            watchdog_reboot(0, 0, 0);
        }

    } else if (strcmp(parts->parts[0], "DEBUG") == 0) {
        extern void target_set_debug(bool enable);
        extern bool target_get_debug(void);

        if (parts->count < 2) {
            // No argument - show current state
            uart_cli_printf("Debug mode: %s\r\n", target_get_debug() ? "ON" : "OFF");
        } else if (strcmp(parts->parts[1], "ON") == 0) {
            target_set_debug(true);
            uart_cli_send("OK: Debug mode enabled - all target UART traffic will be displayed\r\n");
        } else if (strcmp(parts->parts[1], "OFF") == 0) {
            target_set_debug(false);
            uart_cli_send("OK: Debug mode disabled\r\n");
        } else {
            uart_cli_send("ERROR: Usage: DEBUG [ON|OFF]\r\n");
        }

    } else if (strcmp(parts->parts[0], "PINS") == 0) {
        glitch_config_t *cfg = glitch_get_config();

        uart_cli_send("=== Pin Configuration ===\r\n\r\n");
        uart_cli_send("== Communication ==\r\n");
        uart_cli_send("USB  - CLI (ttyACM0, USB CDC)\r\n");
        uart_cli_send("GP0  - ChipSHOUTER UART TX (UART0)\r\n");
        uart_cli_send("GP1  - ChipSHOUTER UART RX (UART0)\r\n");
        uart_cli_send("GP4  - Target UART TX (UART1, bootloader/bypass TX)\r\n");
        uart_cli_send("GP5  - Target UART RX (UART1, bootloader/bypass RX, also PIO monitored)\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== Glitch Control ==\r\n");
        uart_cli_printf("GP%u  - Glitch Output (normal)\r\n", PIN_GLITCH_OUT);
        uart_cli_printf("GP%u  - Glitch Output (inverted)\r\n", PIN_GLITCH_OUT_INV);
        uart_cli_printf("GP%u  - Trigger Input\r\n", cfg->trigger_pin);
        uart_cli_printf("GP%u  - Clock Output\r\n", PIN_CLOCK);
        uart_cli_printf("GP%u  - Armed Status\r\n", PIN_ARMED);
        uart_cli_printf("GP%u  - Glitch Fired (LOGIC marker, asserts at trigger BEFORE pause; GP22->glitch = PAUSE)\r\n", PIN_GLITCH_FIRED);
        uart_cli_send("\r\n");
        uart_cli_send("== XY Platform (Grbl) ==\r\n");
        uart_cli_send("GP8  - Grbl UART TX (UART1 alternate)\r\n");
        uart_cli_send("GP9  - Grbl UART RX (UART1 alternate)\r\n");
        uart_cli_send("CNC3018 Woodpecker offline header wiring:\r\n");
        uart_cli_send("  Pico GND -> controller pin 3 or 4 (GND)\r\n");
        uart_cli_send("  Pico GP8 -> controller pin 8 (controller RX)\r\n");
        uart_cli_send("  Pico GP9 <- controller pin 6 (controller TX)\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== Target Control ==\r\n");
        if (target_get_power_mode() == POWER_MODE_EXTERNAL) {
            uart_cli_send("GP10 - Target Power supply enable (EXTERNAL mode)\r\n");
            uart_cli_send("GP11 - Reserved spare (EXTERNAL mode, driven LOW)\r\n");
            uart_cli_printf("GP12 - Crowbar gate, PIO-driven, same waveform as GP2 (%s)\r\n",
                            target_crowbar_gate_active_high() ? "active-HIGH, idle LOW"
                                                              : "active-LOW, idle HIGH");
        } else {
            uart_cli_send("GP10 - Target Power (ganged, default ON, 12mA drive)\r\n");
            uart_cli_send("GP11 - Target Power (ganged, default ON, 12mA drive)\r\n");
            uart_cli_send("GP12 - Target Power (ganged, default ON, 12mA drive)\r\n");
        }
        uart_cli_send("       (GP10/11/12 mode: TARGET POWER [INT|EXT])\r\n");
        uart_cli_send("       (or GP10/11 = external PSU UART1 via PSU cmds — needs MAX3232;\r\n");
        uart_cli_send("        the EXTERNAL-mode GP12 crowbar gate coexists with the PSU)\r\n");
        uart_cli_send("GP15 - Target Reset (default HIGH, LOW 300ms pulse)\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("GP13 - BOOT0 Control\r\n");
        uart_cli_send("GP14 - BOOT1 Control\r\n");
        uart_cli_send("GP26 - ADC Power Monitor (voltage sense for glitch detection)\r\n");
        uart_cli_send("GP27 - ADC Shunt Current Monitor (timing measurement)\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== Debug Interface (SWD/JTAG) ==\r\n");
        uart_cli_send("GP15 - nRST / TRST (shared with Target Reset)\r\n");
        uart_cli_send("GP17 - SWCLK / TCK\r\n");
        uart_cli_send("GP18 - SWDIO / TMS\r\n");
        uart_cli_send("GP19 - TDI (JTAG only)\r\n");
        uart_cli_send("GP20 - TDO (JTAG only)\r\n");
        uart_cli_send("GP21 - RTCK (JTAG adaptive clocking, optional)\r\n");
        uart_cli_send("\r\n");
        uart_cli_send("== Status ==\r\n");
#ifdef PICO_DEFAULT_LED_PIN
        uart_cli_printf("GP%u - Status LED\r\n", PICO_DEFAULT_LED_PIN);
#else
        uart_cli_send("Status LED - on CYW43 wireless chip (Pico 2 W), no GPIO\r\n");
#endif
        uart_cli_send("\r\n");
        uart_cli_send("== External Reset (suggested) ==\r\n");
        uart_cli_send("EN   - Tie to FTDI DTR (on /dev/ttyUSB0) for host-driven reset.\r\n");
        uart_cli_send("       Use scripts/reset_pico.py to pulse DTR low ~100ms.\r\n");
        uart_cli_send("       Useful when the CLI is hung and REBOOT BL won't respond.\r\n");

    } else if (strcmp(parts->parts[0], "TRIGGER") == 0) {
        glitch_config_t *cfg = glitch_get_config();

        if (parts->count == 1) {
            // Show current trigger configuration
            uart_cli_printf("Trigger type: ");
            if (cfg->trigger == TRIGGER_NONE) {
                uart_cli_send("NONE\r\n");
            } else if (cfg->trigger == TRIGGER_GPIO) {
                uart_cli_printf("GPIO (Pin: GP%u, Edge: %s)\r\n",
                    cfg->trigger_pin,
                    cfg->trigger_edge == EDGE_RISING ? "RISING" : "FALLING");
            } else if (cfg->trigger == TRIGGER_UART) {
                uart_cli_printf("UART (Byte: 0x%02X, %s)\r\n", cfg->trigger_byte,
                               cfg->trigger_uart_pin == 4 ? "TX" : "RX");
            } else if (cfg->trigger == TRIGGER_I2C) {
                const char *an = cfg->trigger_i2c_anchor == I2C_ANCHOR_CMD_POSTACK ? "POSTACK" :
                                 cfg->trigger_i2c_anchor == I2C_ANCHOR_CHECKSUM_ACK ? "CSACK" :
                                 cfg->trigger_i2c_anchor == I2C_ANCHOR_STOP ? "STOP" : "CMDACK";
                if (cfg->trigger_i2c_cmd == 0)
                    uart_cli_printf("I2C (any command, anchor %s)\r\n", an);
                else
                    uart_cli_printf("I2C (command 0x%02X, anchor %s)\r\n", cfg->trigger_i2c_cmd, an);
            }
        } else if (strcmp(parts->parts[1], "NONE") == 0) {
            glitch_set_trigger_type(TRIGGER_NONE);
            uart_cli_send("OK: Trigger disabled\r\n");
        } else if (strcmp(parts->parts[1], "GPIO") == 0) {
            if (parts->count < 3) {
                uart_cli_send("ERROR: Usage: TRIGGER GPIO <RISING|FALLING>\r\n");
                goto api_response;
            }
            edge_type_t edge = (strcmp(parts->parts[2], "RISING") == 0) ? EDGE_RISING : EDGE_FALLING;
            glitch_set_trigger_pin(3, edge);  // GPIO trigger is hardcoded to GP3
            glitch_set_trigger_type(TRIGGER_GPIO);
            uart_cli_printf("OK: GPIO trigger on GP3, %s edge\r\n",
                          edge == EDGE_RISING ? "RISING" : "FALLING");
        } else if (strcmp(parts->parts[1], "UART") == 0) {
            if (parts->count < 3) {
                uart_cli_send("ERROR: Usage: TRIGGER UART <byte> [TX|RX]\r\n");
                goto api_response;
            }
            // Parse hex value (support both 0x0D and 0D formats)
            uint8_t byte;
            const char *val = parts->parts[2];
            if (val[0] == '0' && (val[1] == 'X' || val[1] == 'x')) {
                // Has 0x prefix, skip it
                byte = (uint8_t)strtol(val + 2, NULL, 16);
            } else {
                // No prefix, try hex first, fall back to decimal
                char *endptr;
                long parsed = strtol(val, &endptr, 16);
                if (*endptr == '\0') {
                    // Successfully parsed as hex
                    byte = (uint8_t)parsed;
                } else {
                    // Fall back to decimal
                    byte = (uint8_t)atoi(val);
                }
            }
            // Optional TX/RX pin selection (default RX = GP5)
            uint8_t uart_pin = 5;  // GP5 = RX (STM32 TX → Pico)
            const char *pin_name = "RX";
            if (parts->count >= 4) {
                if (strcasecmp(parts->parts[3], "TX") == 0) {
                    uart_pin = 4;  // GP4 = TX (Pico → STM32)
                    pin_name = "TX";
                } else if (strcasecmp(parts->parts[3], "RX") == 0) {
                    uart_pin = 5;
                    pin_name = "RX";
                }
            }
            glitch_set_trigger_byte(byte);
            glitch_set_trigger_type(TRIGGER_UART);
            glitch_get_config()->trigger_uart_pin = uart_pin;
            uart_cli_printf("OK: UART trigger on %s byte 0x%02X (%u)\r\n", pin_name, byte, byte);
        } else if (strcmp(parts->parts[1], "I2C") == 0) {
            // TRIGGER I2C [cmd_hex] [CMDACK|POSTACK|CSACK|STOP]
            // CPU-sourced: fires the standard glitch (GP2/GP7) at the chosen
            // frame anchor of the next armed TARGET I2C bootloader command.
            uint8_t cmd = 0;   // 0 = fire on any command
            if (parts->count >= 3) {
                uint32_t v;
                if (!parse_u32(parts->parts[2], 16, &v) || v > 0xFF) {
                    api_error("ERROR: Invalid cmd byte. Usage: TRIGGER I2C [cmd_hex] [CMDACK|POSTACK|CSACK|STOP]\r\n");
                    goto api_response;
                }
                cmd = (uint8_t)v;
            }
            i2c_anchor_t anchor = I2C_ANCHOR_CMD_ACK;
            const char *aname = "CMDACK";
            if (parts->count >= 4) {
                const char *anchors[] = {"CMDACK", "POSTACK", "CSACK", "STOP"};
                if (!match_and_replace(&parts->parts[3], anchors, 4, "I2C anchor")) {
                    goto api_response;  // match_and_replace emitted the error
                }
                if (strcmp(parts->parts[3], "POSTACK") == 0)      { anchor = I2C_ANCHOR_CMD_POSTACK;  aname = "POSTACK"; }
                else if (strcmp(parts->parts[3], "CSACK") == 0)   { anchor = I2C_ANCHOR_CHECKSUM_ACK; aname = "CSACK"; }
                else if (strcmp(parts->parts[3], "STOP") == 0)    { anchor = I2C_ANCHOR_STOP;         aname = "STOP"; }
                else                                              { anchor = I2C_ANCHOR_CMD_ACK;      aname = "CMDACK"; }
            }
            cfg->trigger_i2c_cmd = cmd;
            cfg->trigger_i2c_anchor = anchor;
            glitch_set_trigger_type(TRIGGER_I2C);
            if (cmd == 0)
                uart_cli_printf("OK: I2C trigger on any command, anchor %s (fires standard glitch GP2/GP7)\r\n", aname);
            else
                uart_cli_printf("OK: I2C trigger on command 0x%02X, anchor %s (fires standard glitch GP2/GP7)\r\n", cmd, aname);
        } else {
            api_error_printf("ERROR: Unknown trigger type '%s' (use NONE/GPIO/UART/I2C)\r\n", parts->parts[1]);
        }

    } else if (strcmp(parts->parts[0], "TARGET") == 0) {
        extern void target_set_type(target_type_t type);
        extern target_type_t target_get_type(void);
        extern bool target_enter_bootloader(uint32_t baud, uint32_t crystal_khz);
        extern void target_uart_send_hex(const char *hex_str);
        extern void target_uart_print_response_hex(void);
        extern void target_uart_clear_response(void);
        extern void target_reset_execute(void);
        extern void target_reset_config(uint8_t pin, uint32_t period_ms, bool active_high);
        extern void target_reset_set_idle_hold(bool hold);
        extern bool target_reset_get_idle_hold(void);

        if (parts->count < 2) {
            uart_cli_send("ERROR: Usage: TARGET <LPC|LPC2|LPC17|STM32F1|STM32F3|STM32F4|STM32L4|NRF52840|NRF|BOOTLOADER|SYNC|SEND|RESPONSE|RESET|TIMEOUT|TERM|BAUD|FORMAT|POWER|I2C>\r\n");
            goto api_response;
        }

        if (strcmp(parts->parts[1], "LPC") == 0 ||
            strcmp(parts->parts[1], "LPC2") == 0) {
            target_set_type(TARGET_LPC);
            uart_cli_send("OK: Target type set to LPC2xxx (ARM7TDMI-S, CRP at 0x000001FC)\r\n");
        } else if (strcmp(parts->parts[1], "LPC17") == 0) {
            target_set_type(TARGET_LPC_CM);
            uart_cli_send("OK: Target type set to LPC Cortex-M family (LPC17xx/18xx/43xx/etc., CRP at 0x000002FC)\r\n");
        } else if (strcmp(parts->parts[1], "STM32F1") == 0) {
            target_set_type(TARGET_STM32F1);
            uart_cli_send("OK: Target type set to STM32F1 (Cortex-M3, 128KB flash)\r\n");
        } else if (strcmp(parts->parts[1], "STM32F3") == 0) {
            target_set_type(TARGET_STM32F3);
            uart_cli_send("OK: Target type set to STM32F3 (Cortex-M4, 64KB flash)\r\n");
        } else if (strcmp(parts->parts[1], "STM32F4") == 0) {
            target_set_type(TARGET_STM32F4);
            uart_cli_send("OK: Target type set to STM32F4 (Cortex-M4, 512KB flash)\r\n");
        } else if (strcmp(parts->parts[1], "STM32L4") == 0) {
            target_set_type(TARGET_STM32L4);
            uart_cli_send("OK: Target type set to STM32L4 (Cortex-M4, 256KB flash)\r\n");
        } else if (strcmp(parts->parts[1], "NRF52840") == 0 ||
                   strcmp(parts->parts[1], "NRF") == 0) {
            // TARGET NRF is an alias of TARGET NRF52840: BOTH just select the type,
            // like every other TARGET <type>. The nRF operations live under
            // TARGET GLITCH <STATUS|SHOT|SHOTRST|VTRIG|APPROTECT*|ERASE>; generic
            // readout goes through SWD (SWD IDCODE / SWD READ / SWD RESET).
            target_set_type(TARGET_NRF52840);
            swd_init();
            uart_cli_send("OK: Target type set to nRF52840 (Cortex-M4F, SWD GP17/GP18, nRST GP15)\r\n");
            uart_cli_send("    attack: TARGET GLITCH APPROTECT | profile: TARGET GLITCH VTRIG | "
                          "lock check: TARGET GLITCH STATUS\r\n");
        } else if (strcmp(parts->parts[1], "BOOT0") == 0) {
            gpio_init(PIN_BOOT0);
            gpio_set_dir(PIN_BOOT0, GPIO_OUT);
            if (parts->count >= 3 && strcmp(parts->parts[2], "LOW") == 0) {
                gpio_put(PIN_BOOT0, 0);
                uart_cli_send("OK: BOOT0 (GP13) = LOW\r\n");
            } else {
                gpio_put(PIN_BOOT0, 1);
                uart_cli_send("OK: BOOT0 (GP13) = HIGH\r\n");
            }
        } else if (strcmp(parts->parts[1], "BOOT1") == 0) {
            gpio_init(PIN_BOOT1);
            gpio_set_dir(PIN_BOOT1, GPIO_OUT);
            if (parts->count >= 3 && strcmp(parts->parts[2], "LOW") == 0) {
                gpio_put(PIN_BOOT1, 0);
                uart_cli_send("OK: BOOT1 (GP14) = LOW\r\n");
            } else {
                gpio_put(PIN_BOOT1, 1);
                uart_cli_send("OK: BOOT1 (GP14) = HIGH\r\n");
            }
        } else if (strcmp(parts->parts[1], "BOOTLOADER") == 0 ||
                   strcmp(parts->parts[1], "SYNC") == 0) {
            uint32_t baud = 115200;        // Default baud
            uint32_t crystal_khz = 12000;  // Default 12MHz crystal
            uint32_t reset_delay_ms = 500; // Default 500ms boot delay
            uint32_t retries = 5;          // Default 5 retries
            if (parts->count >= 3) baud = atoi(parts->parts[2]);
            if (parts->count >= 4) crystal_khz = atoi(parts->parts[3]);
            if (parts->count >= 5) reset_delay_ms = atoi(parts->parts[4]);
            if (parts->count >= 6) { retries = atoi(parts->parts[5]); if (retries < 1) retries = 1; }

            if (target_get_type() == TARGET_NONE) {
                api_error("ERROR: No target type set. Use TARGET <LPC|STM32F1|STM32F3|...> first\r\n");
                goto api_response;
            }

            // Shared sequence — identical to the TARGET BL auto-sync path.
            if (!target_bl_sync_sequence(baud, crystal_khz, reset_delay_ms, retries)) {
                uart_cli_printf("ERROR: Failed to sync with target after %u attempts\r\n", retries);
            }
        } else if (strcmp(parts->parts[1], "SEND") == 0) {
            extern void target_uart_send_string(const char *str);
            extern const char* uart_cli_get_command(void);

            if (parts->count < 3) {
                uart_cli_send("ERROR: Usage: TARGET SEND <hex_data or \"text\">\r\n");
                goto api_response;
            }

            // Get original command to check for quoted string
            const char *orig_cmd = uart_cli_get_command();
            const char *send_pos = strstr(orig_cmd, "send ");
            if (!send_pos) {
                send_pos = strstr(orig_cmd, "SEND ");
            }

            if (send_pos) {
                // Skip past "SEND " to get to the argument
                send_pos += 5;
                // Skip whitespace
                while (*send_pos == ' ' || *send_pos == '\t') {
                    send_pos++;
                }

                // Check if it starts with a quote
                if (*send_pos == '"' || *send_pos == '\'') {
                    char quote_char = *send_pos;
                    send_pos++; // Skip opening quote

                    // Find closing quote
                    const char *end_quote = strchr(send_pos, quote_char);
                    if (end_quote) {
                        // Extract the string between quotes
                        static char quoted_str[128];
                        size_t len = end_quote - send_pos;
                        if (len >= sizeof(quoted_str)) {
                            len = sizeof(quoted_str) - 1;
                        }
                        strncpy(quoted_str, send_pos, len);
                        quoted_str[len] = '\0';

                        // Send as string (no uppercase conversion)
                        target_uart_send_string(quoted_str);
                    } else {
                        uart_cli_send("ERROR: Unterminated quote\r\n");
                    }
                } else {
                    // No quotes, treat as hex
                    target_uart_send_hex(parts->parts[2]);
                }
            } else {
                // Fallback to hex
                target_uart_send_hex(parts->parts[2]);
            }
        } else if (strcmp(parts->parts[1], "RESPONSE") == 0) {
            target_uart_print_response_hex();
        } else if (strcmp(parts->parts[1], "RESET") == 0) {
            // Parse configuration parameters with defaults. Every token must be a
            // recognized option (PIN <n> / PERIOD <ms> / HIGH / LOW) — an unknown or
            // malformed token is an ERROR, never silently ignored (a dropped arg here
            // leaves the reset mis-timed and the user unaware).
            // Seed from the STORED config (GP15/300ms/LOW at boot, or whatever a
            // prior TARGET RESET set) so a partial 'TARGET RESET <opt>' updates only
            // the field it names instead of resetting the rest to parse-time defaults.
            uint8_t pin = target_reset_get_pin();
            uint32_t period = target_reset_get_period_ms();
            bool active_high = target_reset_get_active_high();
            bool has_params = (parts->count > 2);
            bool parse_ok = true;

            for (uint8_t i = 2; i < parts->count; i++) {
                if (strcmp(parts->parts[i], "PIN") == 0) {
                    if (i + 1 >= parts->count) {
                        api_error("ERROR: TARGET RESET PIN requires a GPIO number\r\n");
                        parse_ok = false; break;
                    }
                    uint32_t p;
                    const char *arg = parts->parts[++i];
                    if (!parse_u32(arg, 10, &p) || p >= NUM_BANK0_GPIOS) {
                        api_error_printf("ERROR: Invalid TARGET RESET PIN '%s' (GPIO 0-%u)\r\n",
                                         arg, NUM_BANK0_GPIOS - 1);
                        parse_ok = false; break;
                    }
                    // Never let the reset line take a UART pin (gpio_init would cut
                    // that UART off its pins — e.g. PIN 0/1 silences ChipSHOUTER).
                    uart_owner_t uo = uart_mux_pin_owner(p);
                    if (uo != UART_OWNER_NONE) {
                        api_error_printf("ERROR: GP%lu is a %s UART pin — pick another TARGET RESET PIN\r\n",
                                         (unsigned long)p, uart_mux_name(uo));
                        parse_ok = false; break;
                    }
                    pin = (uint8_t)p;
                } else if (strcmp(parts->parts[i], "PERIOD") == 0) {
                    if (i + 1 >= parts->count) {
                        api_error("ERROR: TARGET RESET PERIOD requires a value in ms\r\n");
                        parse_ok = false; break;
                    }
                    period = atoi(parts->parts[++i]);
                } else if (strcmp(parts->parts[i], "HIGH") == 0) {
                    active_high = true;
                } else if (strcmp(parts->parts[i], "LOW") == 0) {
                    active_high = false;
                } else if (strcmp(parts->parts[i], "IDLE") == 0) {
                    if (i + 1 >= parts->count) {
                        api_error("ERROR: TARGET RESET IDLE requires FLOAT or HOLD\r\n");
                        parse_ok = false; break;
                    }
                    const char *m = parts->parts[++i];
                    if (strcmp(m, "FLOAT") == 0) {
                        target_reset_set_idle_hold(false);
                    } else if (strcmp(m, "HOLD") == 0) {
                        target_reset_set_idle_hold(true);
                    } else {
                        api_error_printf("ERROR: Unknown TARGET RESET IDLE mode '%s' (use FLOAT or HOLD)\r\n", m);
                        parse_ok = false; break;
                    }
                } else {
                    api_error_printf("ERROR: Unknown TARGET RESET option '%s' "
                                     "(use PIN <n>, PERIOD <ms>, HIGH, LOW, or IDLE <FLOAT|HOLD>; bare TARGET RESET pulses)\r\n",
                                     parts->parts[i]);
                    parse_ok = false; break;
                }
            }

            if (!parse_ok) {
                goto api_response;
            }

            if (has_params) {
                // Params given = (re)configure only; bare TARGET RESET is what pulses.
                target_reset_config(pin, period, active_high);
                uart_cli_printf("OK: Reset configured: GP%u, %u ms, active %s, idle %s (use bare 'TARGET RESET' to pulse)\r\n",
                                pin, period, active_high ? "HIGH" : "LOW",
                                target_reset_get_idle_hold() ? "HOLD" : "FLOAT");
            } else {
                // Bare TARGET RESET = pulse the STORED config. Do NOT call
                // target_reset_config here: that was the bug — it clobbered the
                // just-configured period/polarity back to parse-time defaults
                // (e.g. 'RESET PERIOD 1000 HIGH' then bare 'RESET' fired 300ms LOW).
                target_reset_execute();
            }
        } else if (strcmp(parts->parts[1], "TIMEOUT") == 0) {
            if (parts->count >= 3) {
                // Set timeout
                uint32_t timeout_ms = atoi(parts->parts[2]);
                target_set_timeout(timeout_ms);
                char msg[64];
                snprintf(msg, sizeof(msg), "Target bridge timeout set to %lu ms\r\n", timeout_ms);
                uart_cli_send(msg);
            } else {
                // Show current timeout
                uint32_t timeout_ms = target_get_timeout();
                char msg[64];
                snprintf(msg, sizeof(msg), "Target bridge timeout: %lu ms\r\n", timeout_ms);
                uart_cli_send(msg);
            }
        } else if (strcmp(parts->parts[1], "TERM") == 0) {
            // Persistent interactive terminal: raw host<->target until Ctrl-].
            // Optional args: TARGET TERM [<baud>] [AUTO]
            //   <baud> sets the console baud for this session (else current),
            //   AUTO sends a 0x7F autobaud sync byte on connect.
            extern void target_uart_terminal(bool);
            extern bool target_uart_set_console_baud(uint32_t);
            extern bool target_uart_set_console_format(const char *);
            bool auto_baud = false;
            for (int i = 2; i < parts->count; i++) {
                if (strcasecmp(parts->parts[i], "AUTO") == 0) {
                    auto_baud = true;
                } else if (strlen(parts->parts[i]) == 3 && isdigit((unsigned char)parts->parts[i][0])) {
                    // 8E1/8N1/7O2 ... — bootloader sessions need EVEN parity, so the
                    // session line format must be settable here (the bootloader paths
                    // set it internally, the raw bridge does not).
                    if (!target_uart_set_console_format(parts->parts[i])) {
                        api_error("ERROR: TARGET TERM <format> must be <data><parity><stop>, e.g. 8E1\r\n");
                        goto api_response;
                    }
                } else {
                    uint32_t baud = (uint32_t)strtoul(parts->parts[i], NULL, 0);
                    if (baud == 0 || !target_uart_set_console_baud(baud)) {
                        api_error("ERROR: Usage: TARGET TERM [<baud 300..3000000>] [AUTO]\r\n");
                        goto api_response;
                    }
                }
            }
            target_uart_terminal(auto_baud);
        } else if (strcmp(parts->parts[1], "BAUD") == 0) {
            extern uint32_t target_uart_get_console_baud(void);
            extern bool target_uart_set_console_baud(uint32_t);
            if (parts->count >= 3) {
                uint32_t baud = (uint32_t)strtoul(parts->parts[2], NULL, 0);
                if (!target_uart_set_console_baud(baud)) {
                    api_error("ERROR: baud out of range (300..3000000)\r\n");
                    goto api_response;
                }
                uart_cli_printf("OK: TARGET console baud set to %u\r\n", baud);
            } else {
                uart_cli_printf("TARGET console baud: %u\r\n", target_uart_get_console_baud());
            }
        } else if (strcmp(parts->parts[1], "FORMAT") == 0) {
            extern const char *target_uart_get_console_format(void);
            extern bool target_uart_set_console_format(const char *);
            if (parts->count >= 3) {
                if (!target_uart_set_console_format(parts->parts[2])) {
                    api_error("ERROR: Usage: TARGET FORMAT <data><parity><stop>, e.g. 8N1 8E1 7O2 (data 5-8, parity N/E/O, stop 1-2)\r\n");
                    goto api_response;
                }
                uart_cli_printf("OK: TARGET console format set to %s\r\n", target_uart_get_console_format());
            } else {
                uart_cli_printf("TARGET console format: %s\r\n", target_uart_get_console_format());
            }
        } else if (strcmp(parts->parts[1], "POWER") == 0) {
            extern bool psu_is_active(void);
            if (parts->count < 3) {
                // Query: power on/off state + current group mode / crowbar polarity.
                // With the PSU claimed, the supply is the PSU output (GP10/11 = its UART).
                bool ext = (target_get_power_mode() == POWER_MODE_EXTERNAL);
                if (psu_is_active()) {
                    extern bool psu_supply_state(bool *on);
                    bool on;
                    uart_cli_printf("Target power (PSU output): %s\r\n",
                                    !psu_supply_state(&on) ? "NO RESPONSE" : on ? "ON" : "OFF");
                } else {
                    uart_cli_printf("Target power (%s): %s\r\n",
                                    ext ? "GP10 supply" : "GP10/11/12",
                                    target_power_get_state() ? "ON" : "OFF");
                }
                if (ext) {
                    uart_cli_printf("Power mode: EXTERNAL (GP10 supply enable, GP11 spare, GP12 crowbar gate %s)\r\n",
                                    target_crowbar_gate_active_high() ? "active-HIGH/idle-LOW"
                                                                      : "active-LOW/idle-HIGH");
                } else {
                    uart_cli_send("Power mode: INTERNAL (GP10/11/12 ganged power source)\r\n");
                }
            } else {
                // ON/OFF/CYCLE drive the supply; INTERNAL/EXTERNAL set the GP10/11/12
                // group mode directly (INT/EXT resolve via prefix match).
                const char *power_cmds[] = {"ON", "OFF", "CYCLE", "REBOOT", "INTERNAL", "EXTERNAL"};
                if (!match_and_replace(&parts->parts[2], power_cmds, 6, "POWER command")) {
                    goto api_response;
                }
                if (strcmp(parts->parts[2], "REBOOT") == 0) {
                    parts->parts[2] = (char *)"CYCLE";   // alias
                }
                // The PSU UART holds GP10/11: ON/OFF/CYCLE are routed to the PSU
                // output (target_power_*), EXTERNAL only touches the GP12 crowbar
                // gate — but INTERNAL needs GP10/11 as power outputs.
                if (psu_is_active() && strcmp(parts->parts[2], "INTERNAL") == 0) {
                    api_error("ERROR: GP10/11 held by the PSU UART — PSU RELEASE before TARGET POWER INTERNAL\r\n");
                    goto api_response;
                }

                if (strcmp(parts->parts[2], "ON") == 0) {
                    target_power_on(false);
                } else if (strcmp(parts->parts[2], "OFF") == 0) {
                    target_power_off(false);
                } else if (strcmp(parts->parts[2], "CYCLE") == 0) {
                    uint32_t cycle_time_ms = 300;
                    if (parts->count > 4) {
                        api_error("ERROR: Usage: TARGET POWER CYCLE [ms] (alias TARGET REBOOT [ms])\r\n");
                        goto api_response;
                    }
                    if (parts->count == 4) {
                        if (!parse_u32(parts->parts[3], 0, &cycle_time_ms)) {
                            api_error("ERROR: Invalid cycle time. Usage: TARGET POWER CYCLE [ms] (alias TARGET REBOOT [ms])\r\n");
                            goto api_response;
                        }
                    }
                    target_power_cycle(cycle_time_ms);
                } else {
                    // INTERNAL / EXTERNAL — set the group mode. Changing mode while
                    // armed would tear GP12 out from under the crowbar pulse SM, so
                    // refuse and make the user disarm first.
                    if (glitch_get_flags()->armed) {
                        api_error("ERROR: disarm (ARM OFF) before changing power mode\r\n");
                        goto api_response;
                    }
                    if (strcmp(parts->parts[2], "EXTERNAL") == 0) {
                        // Optional crowbar gate polarity: AHIGH (default) | ALOW.
                        // Nothing may follow the polarity token.
                        if (parts->count > 4) {
                            api_error("ERROR: Usage: TARGET POWER EXT [AHIGH|ALOW]\r\n");
                            goto api_response;
                        }
                        if (parts->count >= 4) {
                            const char *pol_names[] = {"AHIGH", "ALOW"};
                            if (!match_and_replace(&parts->parts[3], pol_names, 2, "gate polarity")) {
                                goto api_response;
                            }
                            target_set_crowbar_polarity(strcmp(parts->parts[3], "AHIGH") == 0);
                        }
                        target_set_power_mode(POWER_MODE_EXTERNAL);
                        uart_cli_printf("OK: Power mode EXTERNAL (GP10 supply, GP11 spare, GP12 crowbar gate %s)\r\n",
                                        target_crowbar_gate_active_high() ? "active-HIGH/idle-LOW"
                                                                          : "active-LOW/idle-HIGH");
                    } else {  // INTERNAL
                        // The crowbar gate is EXTERNAL-only: in INTERNAL, GP12 is a
                        // ganged power pin, not a gate, so AHIGH/ALOW (or any other
                        // trailing token) here is a mode mix-up. Reject it explicitly
                        // rather than silently ignore it and imply a crowbar was set.
                        if (parts->count >= 4) {
                            api_error("ERROR: INTERNAL takes no argument "
                                      "(AHIGH/ALOW gate polarity is EXTERNAL-only; "
                                      "GP12 is ganged power in INTERNAL)\r\n");
                            goto api_response;
                        }
                        // A flagged crowbar bench has a FET on GP12: INTERNAL would
                        // drive GP12 HIGH as a power output straight into the gate =
                        // sustained short. Refuse until the operator clears the flag.
                        if (target_crowbar_flagged()) {
                            api_error("ERROR: crowbar bench flagged — INTERNAL would drive "
                                      "the GP12 gate FET into a short. TARGET CROWBAR OFF first.\r\n");
                            goto api_response;
                        }
                        target_set_power_mode(POWER_MODE_INTERNAL);
                        uart_cli_send("OK: Power mode INTERNAL (GP10/11/12 ganged power source)\r\n");
                    }
                }
            }
        } else if (strcmp(parts->parts[1], "CROWBAR") == 0) {
            // TARGET CROWBAR [ON [AHIGH|ALOW] [PSU LOCAL|EXT] | OFF]
            // Operator declares a crowbar MOSFET on GP12 (session flag, no persistence
            // yet). ON forces EXTERNAL at the given polarity + idles the gate, and
            // INTERNAL is refused while flagged. Bare query prints the state.
            if (parts->count < 3) {
                // Query.
                if (target_crowbar_flagged()) {
                    uart_cli_printf("Crowbar bench: ON (gate %s, PSU %s)\r\n",
                                    target_crowbar_gate_active_high() ? "AHIGH/idle-LOW"
                                                                      : "ALOW/idle-HIGH",
                                    target_crowbar_psu_source() == PSU_SRC_LOCAL
                                        ? "LOCAL (Pico UART)" : "EXTERNAL (host/USB)");
                } else {
                    uart_cli_send("Crowbar bench: OFF\r\n");
                }
            } else if (strcmp(parts->parts[2], "OFF") == 0) {
                if (parts->count > 3) {
                    api_error("ERROR: Usage: TARGET CROWBAR OFF\r\n");
                    goto api_response;
                }
                target_set_crowbar_flag(false, target_crowbar_gate_active_high(),
                                        target_crowbar_psu_source());
                uart_cli_send("OK: Crowbar bench OFF (power mode unchanged — set INT/EXT explicitly)\r\n");
            } else if (strcmp(parts->parts[2], "ON") == 0) {
                // Optional, order-fixed: [AHIGH|ALOW] then [PSU LOCAL|EXT].
                bool active_high = target_crowbar_gate_active_high();   // keep current unless given
                psu_source_t src = target_crowbar_psu_source();
                int i = 3;
                // Optional gate polarity: any token here that isn't the PSU keyword.
                if (i < parts->count && strcmp(parts->parts[i], "PSU") != 0) {
                    const char *pol_names[] = {"AHIGH", "ALOW"};
                    if (!match_and_replace(&parts->parts[i], pol_names, 2, "gate polarity")) {
                        goto api_response;
                    }
                    active_high = (strcmp(parts->parts[i], "AHIGH") == 0);
                    i++;
                }
                // Optional PSU source.
                if (i < parts->count) {
                    // Remaining must be: PSU LOCAL|EXT
                    if (strcmp(parts->parts[i], "PSU") != 0) {
                        api_error("ERROR: Unknown CROWBAR ON argument "
                                  "(expected [AHIGH|ALOW] [PSU LOCAL|EXT])\r\n");
                        goto api_response;
                    }
                    i++;
                    if (i >= parts->count) {
                        api_error("ERROR: PSU needs a source: LOCAL (Pico UART) or EXT (host/USB)\r\n");
                        goto api_response;
                    }
                    const char *src_names[] = {"LOCAL", "EXT"};
                    if (!match_and_replace(&parts->parts[i], src_names, 2, "PSU source")) {
                        goto api_response;
                    }
                    src = (strcmp(parts->parts[i], "LOCAL") == 0) ? PSU_SRC_LOCAL : PSU_SRC_EXTERNAL;
                    i++;
                }
                if (i < parts->count) {
                    api_error("ERROR: Usage: TARGET CROWBAR ON [AHIGH|ALOW] [PSU LOCAL|EXT]\r\n");
                    goto api_response;
                }
                target_set_crowbar_flag(true, active_high, src);
                uart_cli_printf("OK: Crowbar bench ON — EXTERNAL, gate %s, PSU %s. "
                                "INTERNAL now refused.\r\n",
                                target_crowbar_gate_active_high() ? "AHIGH/idle-LOW"
                                                                  : "ALOW/idle-HIGH",
                                src == PSU_SRC_LOCAL ? "LOCAL (Pico UART)" : "EXTERNAL (host/USB)");
            } else {
                api_error_printf("ERROR: Unknown CROWBAR command '%s' "
                                 "(use ON|OFF or bare TARGET CROWBAR to query)\r\n",
                                 parts->parts[2]);
                goto api_response;
            }
        } else if (strcmp(parts->parts[1], "BL") == 0) {
            if (parts->count < 3) {
                uart_cli_send("Usage: TARGET BL <command>\r\n");
                uart_cli_send("  GET                  - Bootloader version (STM32: GET, LPC: K)\r\n");
                uart_cli_send("  GV                   - Get version + option bytes [STM32 only]\r\n");
                uart_cli_send("  GID                  - Chip product ID (STM32: GID, LPC: J)\r\n");
                uart_cli_send("  READ <addr> [count]  - Read memory (default 256 bytes)\r\n");
                uart_cli_send("  WRITE <addr> <hex>   - Write hex bytes to memory\r\n");
                uart_cli_send("  GO <addr>            - Jump to address (LPC: append T for Thumb)\r\n");
                uart_cli_send("  ERASE <page|ALL WIPE> - Erase flash page or mass erase\r\n");
                uart_cli_send("  RU WIPE              - Readout unprotect [STM32 only]\r\n");
                uart_cli_send("  RP CONFIRM           - Readout protect [STM32 only]\r\n");
                uart_cli_send("  UNLOCK               - Unlock destructive cmds [LPC only]\r\n");
                uart_cli_send("  CRP [STATUS]         - Read+decode CRP word at 0x1FC [LPC only]\r\n");
                uart_cli_send("  CRP INFO             - List CRP levels + magic values [LPC only]\r\n");
                uart_cli_send("  CRP CHECK <hex>      - Decode a hypothetical CRP word [LPC only]\r\n");
                uart_cli_send("  CRP SET <0..3> LOCK-CRP - Re-program sector 0 with new CRP [LPC only]\r\n");
                uart_cli_send("Requires: TARGET SYNC first\r\n");
            } else {
                const char *bl_cmds[] = {"GET", "GV", "GID", "READ", "WRITE", "GO", "ERASE", "RU", "RP", "UNLOCK", "CRP"};
                if (!match_and_replace(&parts->parts[2], bl_cmds, 11, "BL command")) {
                    goto api_response;
                }

                // Reject cross-target commands BEFORE auto-sync so they fail fast
                // instead of timing out on a sync attempt for the wrong protocol.
                {
                    bool tgt_lpc = target_is_lpc(target_get_type());
                    const char *cmd2 = parts->parts[2];
                    if (tgt_lpc) {
                        if (strcmp(cmd2, "GV") == 0) {
                            api_error("ERROR: GV not applicable for LPC (use GET)\r\n");
                            goto api_response;
                        }
                        if (strcmp(cmd2, "RU") == 0) {
                            api_error("ERROR: RU not applicable for LPC (use ERASE ALL WIPE)\r\n");
                            goto api_response;
                        }
                        if (strcmp(cmd2, "RP") == 0) {
                            api_error("ERROR: RP not applicable for LPC (write CRP word via WRITE)\r\n");
                            goto api_response;
                        }
                    } else if (target_get_type() != TARGET_NONE) {
                        if (strcmp(cmd2, "UNLOCK") == 0) {
                            api_error("ERROR: UNLOCK is LPC-only (STM32 has no explicit unlock)\r\n");
                            goto api_response;
                        }
                        if (strcmp(cmd2, "CRP") == 0) {
                            api_error("ERROR: CRP is LPC-only (STM32 uses RDP — see GV or RU/RP)\r\n");
                            goto api_response;
                        }
                    }
                }

                // Pre-sync dispatch for informational commands that don't touch the target.
                if (target_is_lpc(target_get_type()) &&
                    strcmp(parts->parts[2], "CRP") == 0 && parts->count >= 4) {
                    const char *sub = parts->parts[3];
                    if (strcasecmp(sub, "INFO") == 0) {
                        lpc_bl_crp_info();
                        goto api_response;
                    }
                    if (strcasecmp(sub, "CHECK") == 0) {
                        if (parts->count < 5) {
                            api_error("ERROR: Usage: TARGET BL CRP CHECK <hex-word>\r\n");
                            goto api_response;
                        }
                        uint32_t crp_value = (uint32_t)strtoul(parts->parts[4], NULL, 16);
                        lpc_bl_crp_check(crp_value);
                        goto api_response;
                    }
                }

                // Auto-sync: if the bootloader isn't synced, run the EXACT SAME
                // sequence as the explicit `TARGET SYNC` (shared helper) so the two
                // can't diverge. (The old inline copy omitted target_power_ensure_on(),
                // which is why `TARGET BL GV` NACKed where `TARGET SYNC` worked.)
                if (!target_is_bl_synced()) {
                    if (target_get_type() == TARGET_NONE) {
                        api_error("ERROR: No target type set. Use TARGET <LPC|STM32F1|STM32F3|...> first\r\n");
                        goto api_response;
                    }
                    uart_cli_send("Bootloader not synced — running TARGET SYNC...\r\n");
                    if (!target_bl_sync_sequence(115200, 12000, 500, 5)) {
                        api_error("ERROR: Auto-sync failed — check wiring and target power\r\n");
                        if (target_is_stm32(target_get_type()))
                            uart_cli_send("HINT: target may need a reboot (power-cycle) if at RDP1 — "
                                          "SWD activity latches the ROM bootloader out until a POR\r\n");
                        goto api_response;
                    }
                }

                bool is_lpc = target_is_lpc(target_get_type());

                if (strcmp(parts->parts[2], "GET") == 0) {
                    if (is_lpc) lpc_bl_get(); else stm32_bl_get();
                } else if (strcmp(parts->parts[2], "GV") == 0) {
                    if (is_lpc) api_error("ERROR: GV not applicable for LPC (use GET)\r\n");
                    else stm32_bl_get_version();
                } else if (strcmp(parts->parts[2], "GID") == 0) {
                    if (is_lpc) lpc_bl_gid(); else stm32_bl_gid();
                } else if (strcmp(parts->parts[2], "READ") == 0) {
                    if (parts->count < 4) {
                        api_error("ERROR: Usage: TARGET BL READ <addr> [count]\r\n");
                        goto api_response;
                    }
                    uint32_t addr = strtoul(parts->parts[3], NULL, 16);
                    uint32_t count = 256;
                    if (parts->count >= 5) {
                        if (!parse_u32(parts->parts[4], 0, &count)) {
                            api_error("ERROR: Invalid count\r\n");
                            goto api_response;
                        }
                    }
                    if (is_lpc) lpc_bl_read(addr, count);
                    else stm32_bl_read(addr, count);
                } else if (strcmp(parts->parts[2], "WRITE") == 0) {
                    if (parts->count < 5) {
                        api_error("ERROR: Usage: TARGET BL WRITE <addr> <hex_bytes> [LOCK-CRP]\r\n");
                        goto api_response;
                    }
                    uint32_t addr = strtoul(parts->parts[3], NULL, 16);
                    const char *hex = parts->parts[4];
                    size_t hex_len = strlen(hex);
                    if (hex_len == 0 || hex_len % 2 != 0 || hex_len > 512) {
                        api_error("ERROR: Hex data must be even length, max 256 bytes\r\n");
                        goto api_response;
                    }
                    uint8_t buf[256];
                    uint32_t data_len = hex_len / 2;
                    for (uint32_t i = 0; i < data_len; i++) {
                        char byte_str[3] = {hex[i*2], hex[i*2+1], '\0'};
                        buf[i] = (uint8_t)strtoul(byte_str, NULL, 16);
                    }
                    if (is_lpc) {
                        // CRP-write guard: any write overlapping the 4-byte CRP
                        // word permanently locks the chip if the bytes happen to
                        // spell one of the CRP magic values. Address is
                        // family-dependent (0x1FC on ARM7 LPCs, 0x2FC on
                        // Cortex-M LPCs) — pull it from the family info struct.
                        const lpc_target_info_t *lpc_info = lpc_get_target_info();
                        bool overlaps_crp = lpc_info->has_crp &&
                            (addr <= lpc_info->crp_word_end) &&
                            (addr + data_len - 1 >= lpc_info->crp_word_addr);
                        bool got_token = (parts->count >= 6 &&
                                          strcasecmp(parts->parts[5], "LOCK-CRP") == 0);
                        if (overlaps_crp && !got_token) {
                            uart_cli_printf("ERROR: write touches the CRP word at 0x%08lX.\r\n",
                                            (unsigned long)lpc_info->crp_word_addr);
                            uart_cli_send("       Writing the magic value PERMANENTLY locks the chip.\r\n");
                            uart_cli_send("       Run TARGET BL CRP INFO for the level table, or CRP CHECK\r\n");
                            uart_cli_send("       <hex> to see what a given value would do.\r\n");
                            uart_cli_send("       To confirm, append LOCK-CRP:\r\n");
                            uart_cli_send("         TARGET BL WRITE <addr> <hex> LOCK-CRP\r\n");
                            api_error("ERROR: CRP-write guard tripped\r\n");
                            goto api_response;
                        }
                        lpc_bl_write(addr, buf, data_len);
                    } else {
                        stm32_bl_write(addr, buf, data_len);
                    }
                } else if (strcmp(parts->parts[2], "GO") == 0) {
                    if (parts->count < 4) {
                        api_error("ERROR: Usage: TARGET BL GO <addr> [T|A]\r\n");
                        goto api_response;
                    }
                    uint32_t addr = strtoul(parts->parts[3], NULL, 16);
                    if (is_lpc) {
                        bool thumb = false;
                        if (parts->count >= 5) {
                            if (parts->parts[4][0] == 'T' || parts->parts[4][0] == 't') thumb = true;
                            else if (parts->parts[4][0] == 'A' || parts->parts[4][0] == 'a') thumb = false;
                            else {
                                api_error("ERROR: GO mode must be T (Thumb) or A (ARM)\r\n");
                                goto api_response;
                            }
                        }
                        lpc_bl_go(addr, thumb);
                    } else {
                        stm32_bl_go(addr);
                    }
                } else if (strcmp(parts->parts[2], "ERASE") == 0) {
                    if (parts->count < 4) {
                        api_error("ERROR: Usage: TARGET BL ERASE <page> or TARGET BL ERASE ALL WIPE\r\n");
                        goto api_response;
                    }
                    if (strcasecmp(parts->parts[3], "ALL") == 0) {
                        if (parts->count < 5 || strcasecmp(parts->parts[4], "WIPE") != 0) {
                            api_error("ERROR: Mass erase requires confirmation: TARGET BL ERASE ALL WIPE\r\n");
                            goto api_response;
                        }
                        if (is_lpc) lpc_bl_erase(-1, -1);
                        else stm32_bl_erase(-1, true);
                    } else {
                        int page = (int)strtol(parts->parts[3], NULL, 0);
                        if (is_lpc) lpc_bl_erase(page, page);
                        else stm32_bl_erase(page, false);
                    }
                } else if (strcmp(parts->parts[2], "RU") == 0) {
                    if (is_lpc) {
                        api_error("ERROR: RU not applicable for LPC (use ERASE ALL WIPE)\r\n");
                        goto api_response;
                    }
                    if (parts->count < 4 || strcasecmp(parts->parts[3], "WIPE") != 0) {
                        api_error("ERROR: Readout unprotect erases all flash! Confirm: TARGET BL RU WIPE\r\n");
                        goto api_response;
                    }
                    stm32_bl_readout_unprotect();
                } else if (strcmp(parts->parts[2], "RP") == 0) {
                    if (is_lpc) {
                        api_error("ERROR: RP not applicable for LPC (write CRP word via WRITE)\r\n");
                        goto api_response;
                    }
                    if (parts->count < 4 || strcasecmp(parts->parts[3], "CONFIRM") != 0) {
                        api_error("ERROR: Readout protect locks flash! Confirm: TARGET BL RP CONFIRM\r\n");
                        goto api_response;
                    }
                    stm32_bl_readout_protect();
                } else if (strcmp(parts->parts[2], "UNLOCK") == 0) {
                    if (!is_lpc) {
                        api_error("ERROR: UNLOCK is LPC-only (STM32 has no explicit unlock)\r\n");
                        goto api_response;
                    }
                    lpc_bl_unlock();
                } else if (strcmp(parts->parts[2], "CRP") == 0) {
                    // INFO and CHECK are handled before auto-sync. Anything that
                    // reaches here is "TARGET BL CRP" (bare), an explicit
                    // STATUS, or a destructive SET <level> LOCK-CRP.
                    if (parts->count == 3 ||
                        strcasecmp(parts->parts[3], "STATUS") == 0) {
                        lpc_bl_crp();
                    } else if (strcasecmp(parts->parts[3], "SET") == 0) {
                        // TARGET BL CRP SET <level> LOCK-CRP
                        if (parts->count < 5) {
                            api_error("ERROR: Usage: TARGET BL CRP SET <0|1|2|3> LOCK-CRP\r\n");
                            goto api_response;
                        }
                        uint32_t lvl = 0;
                        if (!parse_u32(parts->parts[4], 10, &lvl) || lvl > 3) {
                            api_error("ERROR: CRP level must be 0..3\r\n");
                            goto api_response;
                        }
                        if (parts->count < 6 ||
                            strcasecmp(parts->parts[5], "LOCK-CRP") != 0) {
                            uart_cli_send("ERROR: TARGET BL CRP SET re-programs sector 0 and changes\r\n");
                            uart_cli_send("       chip-wide debug+ISP behavior. Level 3 can brick the chip.\r\n");
                            uart_cli_send("       To confirm, append LOCK-CRP:\r\n");
                            uart_cli_send("         TARGET BL CRP SET <level> LOCK-CRP\r\n");
                            api_error("ERROR: CRP SET requires LOCK-CRP token\r\n");
                            goto api_response;
                        }
                        if (lvl == 3) {
                            uart_cli_send("WARNING: CRP3 disables ISP-on-reset. Without user code that\r\n");
                            uart_cli_send("         re-invokes the bootloader, the chip becomes locked.\r\n");
                        }
                        lpc_bl_crp_set((uint8_t)lvl);
                    } else {
                        api_error("ERROR: Unknown CRP subcommand. Use: STATUS, INFO, CHECK <hex>, SET <level> LOCK-CRP\r\n");
                    }
                }
            }
        } else if (strcmp(parts->parts[1], "I2C") == 0) {
            // STM32 bootloader over bit-banged I2C (GP4=SCL/GP5=SDA, reusing the
            // target UART pins). Each command resets the target into the ROM
            // bootloader and drives I2C — never mixes with a USART 0x7F sync.
            if (parts->count < 3) {
                api_error("ERROR: Usage: TARGET I2C <SCAN|SYNC|GET|GV|GID|READ <addr> <len>|WRITE <addr> <hex>|GO <addr>|PROBE <cmd_hex>|ERASE ALL WIPE|RP CONFIRM|RU WIPE> [addr7]\r\n");
                goto api_response;
            }
            // The I2C ROM bootloader is STM32-only (LPC has no I2C ISP). Lock the
            // whole TARGET I2C path to a set STM32 target type, mirroring the UART
            // TARGET BL discipline, so destructive commands (ERASE/RP/RU/WRITE)
            // can't run on an unknown or non-STM32 part.
            if (!target_is_stm32(target_get_type())) {
                if (target_get_type() == TARGET_NONE)
                    api_error("ERROR: No target type set. Use TARGET STM32F1|STM32F3|STM32F4|STM32L4 (or SWD ID to auto-detect) first\r\n");
                else
                    api_error("ERROR: TARGET I2C is STM32-only (I2C ROM bootloader); current target is not STM32\r\n");
                goto api_response;
            }
            if (strcmp(parts->parts[2], "SCAN") == 0) {
                i2c_bl_enter();
                uint8_t found = 0;
                i2c_bl_scan(&found);
            } else if (strcmp(parts->parts[2], "SYNC") == 0) {
                i2c_bl_enter();
                uint8_t found = I2C_BL_ADDR7_DEFAULT;
                if (i2c_bl_scan(&found)) {
                    // The scan's bare address-probe (addr+STOP, no command frame)
                    // desyncs the fresh STM32 I2C bootloader, so a Get immediately
                    // after NACKs. Re-enter (reset to a clean state) before the
                    // confirming Get now that we know the address.
                    i2c_bl_enter();
                    i2c_bl_get(found);
                }
            } else if (strcmp(parts->parts[2], "GET") == 0) {
                uint32_t a = I2C_BL_ADDR7_DEFAULT;
                if (parts->count >= 4 && !parse_u32(parts->parts[3], 0, &a)) {
                    api_error("ERROR: Invalid addr7. Usage: TARGET I2C GET [addr7]\r\n");
                    goto api_response;
                }
                i2c_bl_enter();
                i2c_bl_get((uint8_t)a);
            } else if (strcmp(parts->parts[2], "GID") == 0) {
                uint32_t a = I2C_BL_ADDR7_DEFAULT;
                if (parts->count >= 4 && !parse_u32(parts->parts[3], 0, &a)) {
                    api_error("ERROR: Invalid addr7. Usage: TARGET I2C GID [addr7]\r\n");
                    goto api_response;
                }
                i2c_bl_enter();
                i2c_bl_get_id((uint8_t)a);
            } else if (strcmp(parts->parts[2], "STRETCH") == 0) {
                // EXPERIMENTAL: time the SCL-release clock-stretch at a cmd-ACK (RDP
                // verdict = decision time, when gated) vs the address-byte ACK (control),
                // over N reads. Cycle-resolution; measures the target directly (no scope).
                // Usage: TARGET I2C STRETCH [n] [cmd_hex]  (default n=100, cmd=0x11)
                uint32_t nn = 100, cc = 0x11;
                if (parts->count >= 4 && !parse_u32(parts->parts[3], 0, &nn)) {
                    api_error("ERROR: Usage: TARGET I2C STRETCH [n] [cmd_hex]\r\n");
                    goto api_response;
                }
                if (parts->count >= 5 && (!parse_u32(parts->parts[4], 16, &cc) || cc > 0xFF)) {
                    api_error("ERROR: Usage: TARGET I2C STRETCH [n] [cmd_hex]\r\n");
                    goto api_response;
                }
                i2c_bl_stretch_measure(I2C_BL_ADDR7_DEFAULT, (uint8_t)cc, nn);
            } else if (strcmp(parts->parts[2], "DLY") == 0) {
                // EXPERIMENTAL: set/show the bit-bang master half-bit delay (us) to sweep
                // the I2C clock. Usage: TARGET I2C DLY [us]
                if (parts->count >= 4) {
                    uint32_t us = 0;
                    if (!parse_u32(parts->parts[3], 0, &us) || us > 100000) {
                        api_error("ERROR: Usage: TARGET I2C DLY [us]  (0..100000)\r\n");
                        goto api_response;
                    }
                    i2c_bl_set_dly(us);
                }
                uart_cli_printf("OK: I2C master half-bit delay = %lu us\r\n", (unsigned long)i2c_bl_get_dly());
            } else if (strcmp(parts->parts[2], "READ") == 0) {
                uint32_t addr = 0, len = 0, a = I2C_BL_ADDR7_DEFAULT;
                if (parts->count < 5 ||
                    !parse_u32(parts->parts[3], 0, &addr) ||
                    !parse_u32(parts->parts[4], 0, &len)) {
                    api_error("ERROR: Usage: TARGET I2C READ <addr> <len> [addr7]\r\n");
                    goto api_response;
                }
                if (parts->count >= 6 && !parse_u32(parts->parts[5], 0, &a)) {
                    api_error("ERROR: Invalid addr7. Usage: TARGET I2C READ <addr> <len> [addr7]\r\n");
                    goto api_response;
                }
                if (len < 1 || len > 256) {
                    api_error("ERROR: len must be 1..256\r\n");
                    goto api_response;
                }
                i2c_bl_enter();
                i2c_bl_read((uint8_t)a, addr, len);
            } else if (strcmp(parts->parts[2], "RU") == 0) {
                // Readout Unprotect over I2C — DESTRUCTIVE (mass-erase). Require WIPE.
                uint32_t a = I2C_BL_ADDR7_DEFAULT;
                if (parts->count < 4 || strcmp(parts->parts[3], "WIPE") != 0) {
                    api_error("ERROR: Readout unprotect erases all flash! Confirm: TARGET I2C RU WIPE\r\n");
                    goto api_response;
                }
                if (parts->count >= 5 && !parse_u32(parts->parts[4], 0, &a)) {
                    api_error("ERROR: Invalid addr7. Usage: TARGET I2C RU WIPE [addr7]\r\n");
                    goto api_response;
                }
                i2c_bl_enter();
                i2c_bl_ru((uint8_t)a);
            } else if (strcmp(parts->parts[2], "GV") == 0) {
                i2c_bl_enter();
                i2c_bl_gv(I2C_BL_ADDR7_DEFAULT);
            } else if (strcmp(parts->parts[2], "PROBE") == 0) {
                uint32_t op = 0;
                if (parts->count < 4 || !parse_u32(parts->parts[3], 16, &op) || op > 0xFF) {
                    api_error("ERROR: Usage: TARGET I2C PROBE <cmd_hex>\r\n");
                    goto api_response;
                }
                i2c_bl_enter();
                i2c_bl_probe(I2C_BL_ADDR7_DEFAULT, (uint8_t)op);
            } else if (strcmp(parts->parts[2], "GO") == 0) {
                uint32_t addr = 0;
                if (parts->count < 4 || !parse_u32(parts->parts[3], 0, &addr)) {
                    api_error("ERROR: Usage: TARGET I2C GO <addr>\r\n");
                    goto api_response;
                }
                i2c_bl_enter();
                i2c_bl_go(I2C_BL_ADDR7_DEFAULT, addr);
            } else if (strcmp(parts->parts[2], "WRITE") == 0) {
                uint32_t waddr = 0;
                if (parts->count < 5 || !parse_u32(parts->parts[3], 0, &waddr)) {
                    api_error("ERROR: Usage: TARGET I2C WRITE <addr> <hex>\r\n");
                    goto api_response;
                }
                const char *hex = parts->parts[4];
                size_t hl = strlen(hex);
                if (hl == 0 || hl % 2 != 0 || hl > 512) {
                    api_error("ERROR: Hex data must be even length, max 256 bytes\r\n");
                    goto api_response;
                }
                uint8_t wbuf[256];
                uint32_t wlen = hl / 2;
                for (uint32_t i = 0; i < wlen; i++) {
                    char bs[3] = { hex[i*2], hex[i*2+1], '\0' };
                    wbuf[i] = (uint8_t)strtoul(bs, NULL, 16);
                }
                i2c_bl_enter();
                i2c_bl_write(I2C_BL_ADDR7_DEFAULT, waddr, wbuf, wlen);
            } else if (strcmp(parts->parts[2], "ERASE") == 0) {
                if (parts->count < 5 || strcmp(parts->parts[3], "ALL") != 0 || strcmp(parts->parts[4], "WIPE") != 0) {
                    api_error("ERROR: Erase is destructive! Confirm: TARGET I2C ERASE ALL WIPE\r\n");
                    goto api_response;
                }
                i2c_bl_enter();
                i2c_bl_erase_mass(I2C_BL_ADDR7_DEFAULT);
            } else if (strcmp(parts->parts[2], "RP") == 0) {
                if (parts->count < 4 || strcmp(parts->parts[3], "CONFIRM") != 0) {
                    api_error("ERROR: Readout protect re-locks the chip! Confirm: TARGET I2C RP CONFIRM\r\n");
                    goto api_response;
                }
                i2c_bl_enter();
                i2c_bl_rp(I2C_BL_ADDR7_DEFAULT);
            } else {
                api_error("ERROR: Unknown I2C subcommand. Use: SCAN, SYNC, GET, GV, GID, READ, WRITE, GO, ERASE, RP, RU, PROBE\r\n");
                goto api_response;
            }
        } else if (strcmp(parts->parts[1], "GLITCH") == 0) {
            if (parts->count < 3) {
                uart_cli_send("Usage: TARGET GLITCH <command>\r\n");
                uart_cli_send("  TEST <voltage> [count]     - Basic power glitch test\r\n");
                uart_cli_send("  SWEEP                      - Voltage sweep (nRF: GP26 boot-rail profile, = VTRIG 1000 3000 0 0)\r\n");
                uart_cli_send("  PAYLOAD [voltage] [attempts] - Glitch with SRAM payload\r\n");
                uart_cli_send("  BYPASS [attempts] [dump_bytes] [voltage_mv] - STM32 RDP bypass + flash dump\r\n");
                uart_cli_send("  LPCBYPASS [count]              - LPC CRP-bypass; depth=VMIN, dwell=WIDTH\r\n");
                uart_cli_send("  HALT [dump_bytes]          - Halt-based flash dump\r\n");
                uart_cli_send("  LITERAL                    - Literal payload test\r\n");
                uart_cli_send("  REGDUMP                    - Register dump payload\r\n");
                uart_cli_send("  GLITCH_REGDUMP [attempts]  - Glitch + register dump\r\n");
                uart_cli_send("  RESETTEST                  - Reset/low-power disruption test\r\n");
                uart_cli_send("  TIMING [name|0xADDR] [samples] [FLASH|BOOTLOADER]\r\n");
                uart_cli_send("                             - Measure cycle count to breakpoint (DWT+ADC)\r\n");
                uart_cli_send("  ROMFPB                     - FPB-patch boot ROM RDP check, read flash over I2C (no glitch)\r\n");
                uart_cli_send("  ROMFPBCTL                  - control: same early-attach flow, no FPB patch\r\n");
                uart_cli_send("  ROMGADGET [N | 0xADDR]     - SRAM stage2 -> boot-ROM gadget -> SWD recovery\r\n");
                uart_cli_send("                               (N: 0=control 1=flash 2=flash+unlock 3=reader\r\n");
                uart_cli_send("                               4=fetch-probe 5=data-read; 0xADDR = probe target)\r\n");
                uart_cli_send("  I2CGATE [attempts] [mv]    - glitch boot-ROM RDP check during I2C cmd stretch\r\n");
                uart_cli_send("  I2CPROBE [samples] [us]    - SWD-halt mid-stretch, read PC (map RDP check timing)\r\n");
                uart_cli_send("  I2CPULSE [n] [lo] [hi] [step] [w] - PIO ns-resolution rail pulse sweep (ticks)\r\n");
                uart_cli_send("  ETSRECON [phases] [reps]   - ADC1 equivalent-time power recon: locate RDP check in time\r\n");
                uart_cli_send("                               (mv = dip depth in mV, 0/omit = auto-sweep 1.30->0.70V)\r\n");
                uart_cli_send("  APPROTECT [d0 d1 dstep] [w0 w1 wstep] [off settle tries]\r\n");
                uart_cli_send("                             - nRF52840 APPROTECT 2D glitch sweep (delay x width, DEC1 crowbar, power-cycle; delay from power-on)\r\n");
                uart_cli_send("  APPROTECTREL [d0 d1 dstep] [w0 w1 wstep] [off settle tries]\r\n");
                uart_cli_send("                             - same COLD power-cycle, but delay measured from the DETECTED nRST(GP15) reset-release edge (de-jittered)\r\n");
                uart_cli_send("  APPROTECTRST [d0 d1 dstep] [w0 w1 wstep] [reset_hold_us settle tries]\r\n");
                uart_cli_send("                             - same, warm reboot via nRST(GP15), VDD stays on; delay from reset edge\r\n");
                uart_cli_send("  APPROTECTCAP [d0 d1 dstep] [w0 w1 wstep] [reset_hold_us settle tries]\r\n");
                uart_cli_send("                             - same, warm reboot via CTRL-AP over SWD (no nRST pad needed)\r\n");
                uart_cli_send("  APPROTECTVDD [d0 d1 dstep] [w0 w1 wstep us] [off settle tries]\r\n");
                uart_cli_send("                             - EXPERIMENTAL FET-free supply-collapse: pull GP10 power pin(s) LOW to dip VDD; width in us\r\n");
                uart_cli_send("  STATUS                     - nRF52840 DPIDR + APPROTECT lock state (CTRL-AP)\r\n");
                uart_cli_send("  SHOT [delay_us] [width_cyc] - nRF52840 single cold-boot glitch shot (scope)\r\n");
                uart_cli_send("  SHOTRST [delay_us] [width_cyc] [reset_hold_us] - single warm-reset glitch shot (scope)\r\n");
                uart_cli_send("  VTRIG [thresh_mv] [timeout_us] [offset_us] [width_cyc]\r\n");
                uart_cli_send("                             - nRF52840 GP26 boot-rail profile (width 0: auto-suggest window) / voltage trigger (EXPERIMENTAL)\r\n");
                uart_cli_send("  VMINSWEEP [d0 d1 dstep] [v0 v1 vstep] [off settle tries]\r\n");
                uart_cli_send("                             - EXPERIMENTAL pass-2 ADC-gated depth scan: sweep dip-depth (VMIN mV) for the clean->corrupt knee [NRF]\r\n");
                uart_cli_send("  ERASE                      - nRF52840 CTRL-AP mass-erase + recover\r\n");
            } else {
                const char *glitch_cmds[] = {"TEST", "SWEEP", "PAYLOAD", "BYPASS", "SHADOWBYPASS", "SHADOWSCAN", "LPCBYPASS",
                                             "HALT", "CLEANWAKE", "SHADOWCHAR", "SHADOWTRACE", "LITERAL", "REGDUMP", "GLITCH_REGDUMP", "RESETTEST", "TIMING",
                                             "ROMFPB", "ROMFPBCTL", "ROMGADGET", "I2CGATE",
                                             "I2CPROBE", "I2CPULSE", "ETSRECON",
                                             "APPROTECT", "APPROTECTREL", "APPROTECTRST", "APPROTECTCAP", "APPROTECTVDD",
                                             "STATUS", "SHOT", "SHOTRST", "VTRIG", "VMINSWEEP", "ERASE"};
                if (!match_and_replace(&parts->parts[2], glitch_cmds, sizeof(glitch_cmds) / sizeof(glitch_cmds[0]), "GLITCH command")) {
                    goto api_response;
                }

                if (strcmp(parts->parts[2], "APPROTECT") == 0) {
                    // nRF52840 APPROTECT 2D sweep (power-cycle entry). Defaults set to
                    // the SOLVED PCA10059 rev-2 operating point (iceman, cold power-cycle):
                    // delay 1050..1350 us (window ~1065-1170), width 225..265 cyc (~1.5-1.77 us),
                    // power-off 18 ms (rail fully discharges -> clean cold boot each attempt),
                    // swd-wait (settle) 100 ms. Width inner / delay outer. NB: the absolute
                    // delay tracks the VDD ramp rate, so it shifts with the supply/switch used —
                    // re-find the window per rig with the boot marker (nrf_timing_marker.py).
                    // If tries is omitted it defaults to one full grid pass. All positional.
                    uint32_t d_start = (parts->count >= 4)  ? (uint32_t)strtoul(parts->parts[3],  NULL, 0) : 1050;
                    uint32_t d_end   = (parts->count >= 5)  ? (uint32_t)strtoul(parts->parts[4],  NULL, 0) : 1350;
                    uint32_t d_step  = (parts->count >= 6)  ? (uint32_t)strtoul(parts->parts[5],  NULL, 0) : 5;
                    uint32_t w_start = (parts->count >= 7)  ? (uint32_t)strtoul(parts->parts[6],  NULL, 0) : 225;
                    uint32_t w_end   = (parts->count >= 8)  ? (uint32_t)strtoul(parts->parts[7],  NULL, 0) : 265;
                    uint32_t w_step  = (parts->count >= 9)  ? (uint32_t)strtoul(parts->parts[8],  NULL, 0) : 5;
                    uint32_t off_ms  = (parts->count >= 10) ? (uint32_t)strtoul(parts->parts[9],  NULL, 0) : 18;
                    uint32_t settle  = (parts->count >= 11) ? (uint32_t)strtoul(parts->parts[10], NULL, 0) : 100;
                    uint32_t tries;
                    if (parts->count >= 12) {
                        tries = (uint32_t)strtoul(parts->parts[11], NULL, 0);
                    } else {
                        uint32_t ds = d_step ? d_step : 1, ws = w_step ? w_step : 1;
                        uint32_t nd = (d_end >= d_start) ? ((d_end - d_start) / ds + 1) : 1;
                        uint32_t nw = (w_end >= w_start) ? ((w_end - w_start) / ws + 1) : 1;
                        tries = nd * nw;
                    }
                    if (target_get_type() != TARGET_NRF52840) {
                        target_set_type(TARGET_NRF52840);
                        swd_init();
                    }
                    bool ok = nrf_glitch_approtect(d_start, d_end, d_step, w_start, w_end, w_step,
                                                   off_ms, settle, tries, false);
                    uart_cli_printf("APPROTECT glitch %s\r\n", ok ? "SUCCEEDED" : "did not unlock");
                    goto api_response;
                }

                if (strcmp(parts->parts[2], "APPROTECTREL") == 0) {
                    // COLD power-cycle sweep (guaranteed APPROTECT-latch reload) but each shot
                    // anchors `delay` to the DETECTED nRST(GP15) reset-release edge instead of
                    // power-on — removes the power-on->release jitter that tracks the VDD ramp.
                    // delay is from the release edge (0..~500 us covers release..core-start on
                    // PCA10059). [d0 d1 dstep] [w0 w1 wstep] [off settle tries], all positional.
                    uint32_t d_start = (parts->count >= 4)  ? (uint32_t)strtoul(parts->parts[3],  NULL, 0) : 0;
                    uint32_t d_end   = (parts->count >= 5)  ? (uint32_t)strtoul(parts->parts[4],  NULL, 0) : 500;
                    uint32_t d_step  = (parts->count >= 6)  ? (uint32_t)strtoul(parts->parts[5],  NULL, 0) : 2;
                    uint32_t w_start = (parts->count >= 7)  ? (uint32_t)strtoul(parts->parts[6],  NULL, 0) : 225;
                    uint32_t w_end   = (parts->count >= 8)  ? (uint32_t)strtoul(parts->parts[7],  NULL, 0) : 265;
                    uint32_t w_step  = (parts->count >= 9)  ? (uint32_t)strtoul(parts->parts[8],  NULL, 0) : 5;
                    uint32_t off_ms  = (parts->count >= 10) ? (uint32_t)strtoul(parts->parts[9],  NULL, 0) : 18;
                    uint32_t settle  = (parts->count >= 11) ? (uint32_t)strtoul(parts->parts[10], NULL, 0) : 100;
                    uint32_t tries;
                    if (parts->count >= 12) {
                        tries = (uint32_t)strtoul(parts->parts[11], NULL, 0);
                    } else {
                        uint32_t ds = d_step ? d_step : 1, ws = w_step ? w_step : 1;
                        uint32_t nd = (d_end >= d_start) ? ((d_end - d_start) / ds + 1) : 1;
                        uint32_t nw = (w_end >= w_start) ? ((w_end - w_start) / ws + 1) : 1;
                        tries = nd * nw;
                    }
                    if (target_get_type() != TARGET_NRF52840) {
                        target_set_type(TARGET_NRF52840);
                        swd_init();
                    }
                    bool ok = nrf_glitch_approtect(d_start, d_end, d_step, w_start, w_end, w_step,
                                                   off_ms, settle, tries, true);
                    uart_cli_printf("APPROTECTREL glitch %s\r\n", ok ? "SUCCEEDED" : "did not unlock");
                    goto api_response;
                }

                if (strcmp(parts->parts[2], "APPROTECTRST") == 0 ||
                    strcmp(parts->parts[2], "APPROTECTCAP") == 0) {
                    // RESET-based variants: VDD stays ON, reboot each attempt. delay is
                    // measured from the reset RELEASE edge (de-jittered). RST reboots via
                    // nRST(GP15); CAP reboots via CTRL-AP over SWD (no nRST pad needed).
                    // [d0 d1 dstep] [w0 w1 wstep] [reset_hold_us settle tries], all positional.
                    bool via_ctrlap = (strcmp(parts->parts[2], "APPROTECTCAP") == 0);
                    uint32_t d_start = (parts->count >= 4)  ? (uint32_t)strtoul(parts->parts[3],  NULL, 0) : 0;
                    uint32_t d_end   = (parts->count >= 5)  ? (uint32_t)strtoul(parts->parts[4],  NULL, 0) : 300;
                    uint32_t d_step  = (parts->count >= 6)  ? (uint32_t)strtoul(parts->parts[5],  NULL, 0) : 2;
                    uint32_t w_start = (parts->count >= 7)  ? (uint32_t)strtoul(parts->parts[6],  NULL, 0) : 165;
                    uint32_t w_end   = (parts->count >= 8)  ? (uint32_t)strtoul(parts->parts[7],  NULL, 0) : 175;
                    uint32_t w_step  = (parts->count >= 9)  ? (uint32_t)strtoul(parts->parts[8],  NULL, 0) : 2;
                    uint32_t rhold   = (parts->count >= 10) ? (uint32_t)strtoul(parts->parts[9],  NULL, 0) : 200;
                    uint32_t settle  = (parts->count >= 11) ? (uint32_t)strtoul(parts->parts[10], NULL, 0) : 8;
                    uint32_t tries;
                    if (parts->count >= 12) {
                        tries = (uint32_t)strtoul(parts->parts[11], NULL, 0);
                    } else {
                        uint32_t ds = d_step ? d_step : 1, ws = w_step ? w_step : 1;
                        uint32_t nd = (d_end >= d_start) ? ((d_end - d_start) / ds + 1) : 1;
                        uint32_t nw = (w_end >= w_start) ? ((w_end - w_start) / ws + 1) : 1;
                        tries = nd * nw;
                    }
                    if (target_get_type() != TARGET_NRF52840) {
                        target_set_type(TARGET_NRF52840);
                        swd_init();
                    }
                    bool ok = nrf_glitch_approtect_reset(d_start, d_end, d_step, w_start, w_end, w_step,
                                                         rhold, settle, tries, via_ctrlap);
                    uart_cli_printf("%s glitch %s\r\n", via_ctrlap ? "APPROTECTCAP" : "APPROTECTRST",
                                    ok ? "SUCCEEDED" : "did not unlock");
                    goto api_response;
                }

                if (strcmp(parts->parts[2], "APPROTECTVDD") == 0) {
                    // EXPERIMENTAL supply-collapse sweep: pull the power pin(s) LOW mid-boot
                    // to dip VDD (FET-free). width is in MICROSECONDS (us-scale supply dip).
                    // Defaults target the single-GP10 profile window (read ~just before the
                    // ~1540 us app-start droop). [d0 d1 dstep] [w0 w1 wstep] [off settle tries].
                    if (target_get_type() != TARGET_NRF52840) { target_set_type(TARGET_NRF52840); swd_init(); }
                    uint32_t d_start = (parts->count >= 4)  ? (uint32_t)strtoul(parts->parts[3],  NULL, 0) : 1300;
                    uint32_t d_end   = (parts->count >= 5)  ? (uint32_t)strtoul(parts->parts[4],  NULL, 0) : 1540;
                    uint32_t d_step  = (parts->count >= 6)  ? (uint32_t)strtoul(parts->parts[5],  NULL, 0) : 2;
                    uint32_t w_start = (parts->count >= 7)  ? (uint32_t)strtoul(parts->parts[6],  NULL, 0) : 1;
                    uint32_t w_end   = (parts->count >= 8)  ? (uint32_t)strtoul(parts->parts[7],  NULL, 0) : 10;
                    uint32_t w_step  = (parts->count >= 9)  ? (uint32_t)strtoul(parts->parts[8],  NULL, 0) : 1;
                    uint32_t off_ms  = (parts->count >= 10) ? (uint32_t)strtoul(parts->parts[9],  NULL, 0) : 18;
                    uint32_t settle  = (parts->count >= 11) ? (uint32_t)strtoul(parts->parts[10], NULL, 0) : 100;
                    uint32_t tries;
                    if (parts->count >= 12) {
                        tries = (uint32_t)strtoul(parts->parts[11], NULL, 0);
                    } else {
                        uint32_t ds = d_step ? d_step : 1, ws = w_step ? w_step : 1;
                        uint32_t nd = (d_end >= d_start) ? ((d_end - d_start) / ds + 1) : 1;
                        uint32_t nw = (w_end >= w_start) ? ((w_end - w_start) / ws + 1) : 1;
                        tries = nd * nw;
                    }
                    bool ok = nrf_glitch_approtect_vdd(d_start, d_end, d_step, w_start, w_end, w_step,
                                                       off_ms, settle, tries);
                    uart_cli_printf("APPROTECTVDD glitch %s\r\n", ok ? "SUCCEEDED" : "did not unlock");
                    goto api_response;
                }

                if (strcmp(parts->parts[2], "VMINSWEEP") == 0) {
                    // EXPERIMENTAL pass-2 depth scan: sweep the VMIN (dip-depth) threshold
                    // at the profiled timing to find the clean->corrupt knee (ADC-gated GPIO
                    // sink, keeps the current power mode). [d0 d1 dstep] [v0 v1 vstep] [off settle tries].
                    if (target_get_type() != TARGET_NRF52840) { target_set_type(TARGET_NRF52840); swd_init(); }
                    uint32_t d_start = (parts->count >= 4)  ? (uint32_t)strtoul(parts->parts[3],  NULL, 0) : 1300;
                    uint32_t d_end   = (parts->count >= 5)  ? (uint32_t)strtoul(parts->parts[4],  NULL, 0) : 1540;
                    uint32_t d_step  = (parts->count >= 6)  ? (uint32_t)strtoul(parts->parts[5],  NULL, 0) : 40;
                    uint32_t v_start = (parts->count >= 7)  ? (uint32_t)strtoul(parts->parts[6],  NULL, 0) : 2800;
                    uint32_t v_end   = (parts->count >= 8)  ? (uint32_t)strtoul(parts->parts[7],  NULL, 0) : 1000;
                    uint32_t v_step  = (parts->count >= 9)  ? (uint32_t)strtoul(parts->parts[8],  NULL, 0) : 100;
                    uint32_t off_ms  = (parts->count >= 10) ? (uint32_t)strtoul(parts->parts[9],  NULL, 0) : 18;
                    uint32_t settle  = (parts->count >= 11) ? (uint32_t)strtoul(parts->parts[10], NULL, 0) : 100;
                    uint32_t tries   = (parts->count >= 12) ? (uint32_t)strtoul(parts->parts[11], NULL, 0) : 0; // 0 = auto (full grid)
                    bool ok = nrf_vmin_corruption_sweep(d_start, d_end, d_step, v_start, v_end, v_step,
                                                        off_ms, settle, tries);
                    uart_cli_printf("VMINSWEEP %s\r\n", ok ? "UNLOCKED" : "done (no unlock)");
                    goto api_response;
                }

                // --- nRF52840 ops (moved here from the removed TARGET NRF verb) ---
                if (strcmp(parts->parts[2], "STATUS") == 0) {
                    if (target_get_type() != TARGET_NRF52840) { target_set_type(TARGET_NRF52840); swd_init(); }
                    uint32_t dpidr = nrf_connect();
                    if (dpidr == 0) {
                        uart_cli_send("nRF: NOT CONNECTED\r\n");
                    } else {
                        uart_cli_printf("nRF: DPIDR=0x%08X  APPROTECT=%s\r\n", (unsigned)dpidr,
                                        nrf_is_unlocked() ? "UNPROTECTED" : "PROTECTED");
                    }
                    goto api_response;
                }

                if (strcmp(parts->parts[2], "SHOT") == 0) {
                    if (target_get_type() != TARGET_NRF52840) { target_set_type(TARGET_NRF52840); swd_init(); }
                    uint32_t delay_us = (parts->count >= 4) ? (uint32_t)strtoul(parts->parts[3], NULL, 0) : 5000;
                    uint32_t width    = (parts->count >= 5) ? (uint32_t)strtoul(parts->parts[4], NULL, 0) : 200;
                    nrf_glitch_shot(delay_us, width);
                    goto api_response;
                }

                if (strcmp(parts->parts[2], "SHOTRST") == 0) {
                    if (target_get_type() != TARGET_NRF52840) { target_set_type(TARGET_NRF52840); swd_init(); }
                    uint32_t delay_us = (parts->count >= 4) ? (uint32_t)strtoul(parts->parts[3], NULL, 0) : 3;
                    uint32_t width    = (parts->count >= 5) ? (uint32_t)strtoul(parts->parts[4], NULL, 0) : 300;
                    uint32_t hold     = (parts->count >= 6) ? (uint32_t)strtoul(parts->parts[5], NULL, 0) : 200;
                    nrf_glitch_shot_reset(delay_us, width, hold);
                    goto api_response;
                }

                if (strcmp(parts->parts[2], "VTRIG") == 0) {
                    // EXPERIMENTAL: GP26 boot-rail profile (width 0 -> auto-suggest window)
                    // / voltage trigger on the up-crossing (width >0).
                    if (target_get_type() != TARGET_NRF52840) { target_set_type(TARGET_NRF52840); swd_init(); }
                    uint32_t thresh = (parts->count >= 4) ? (uint32_t)strtoul(parts->parts[3], NULL, 0) : 1000;
                    uint32_t tout   = (parts->count >= 5) ? (uint32_t)strtoul(parts->parts[4], NULL, 0) : 3000;
                    uint32_t offset = (parts->count >= 6) ? (uint32_t)strtoul(parts->parts[5], NULL, 0) : 0;
                    uint32_t width  = (parts->count >= 7) ? (uint32_t)strtoul(parts->parts[6], NULL, 0) : 0;
                    nrf_glitch_vtrig(thresh, tout, offset, width);
                    goto api_response;
                }

                if (strcmp(parts->parts[2], "ERASE") == 0) {
                    if (target_get_type() != TARGET_NRF52840) { target_set_type(TARGET_NRF52840); swd_init(); }
                    nrf_erase_all();
                    goto api_response;
                }

                if (strcmp(parts->parts[2], "TEST") == 0) {
                    if (parts->count < 4) {
                        api_error("ERROR: Usage: TARGET GLITCH TEST <voltage> [count]\r\n");
                        goto api_response;
                    }
                    float voltage = strtof(parts->parts[3], NULL);
                    uint32_t count = 10;
                    if (parts->count >= 5) {
                        if (!parse_u32(parts->parts[4], 0, &count)) {
                            api_error("ERROR: Invalid count. Usage: TARGET GLITCH TEST <voltage> [count]\r\n");
                            goto api_response;
                        }
                    }
                    if (count < 1) count = 1;
                    if (count > 1000) count = 1000;
                    target_power_glitch(voltage, count);
                } else if (strcmp(parts->parts[2], "SWEEP") == 0) {
                    if (target_get_type() == TARGET_NRF52840) {
                        // On nRF, SWEEP = the GP26 boot-rail profile that auto-suggests
                        // the APPROTECT window from the app-start droop (alias of
                        // TARGET GLITCH VTRIG 1000 3000 0 0).
                        nrf_glitch_vtrig(1000, 3000, 0, 0);
                    } else {
                        target_power_sweep();
                    }
                } else if (strcmp(parts->parts[2], "PAYLOAD") == 0) {
                    float voltage = 1.8f;
                    uint32_t attempts = 20;
                    if (parts->count >= 4)
                        voltage = strtof(parts->parts[3], NULL);
                    if (parts->count >= 5) {
                        if (!parse_u32(parts->parts[4], 0, &attempts)) {
                            api_error("ERROR: Invalid attempts. Usage: TARGET GLITCH PAYLOAD [voltage] [attempts]\r\n");
                            goto api_response;
                        }
                    }
                    if (attempts < 1) attempts = 1;
                    if (attempts > 100) attempts = 100;
                    target_power_payload(voltage, attempts);
                } else if (strcmp(parts->parts[2], "BYPASS") == 0) {
                    uint32_t attempts = 20;
                    uint32_t dump_bytes = 0;
                    uint32_t glitch_mv = 0;
                    if (parts->count >= 4) {
                        if (!parse_u32(parts->parts[3], 0, &attempts)) {
                            api_error("ERROR: Invalid attempts. Usage: TARGET GLITCH BYPASS [attempts] [dump_bytes] [voltage_mv]\r\n");
                            goto api_response;
                        }
                    }
                    if (parts->count >= 5) {
                        if (!parse_u32(parts->parts[4], 0, &dump_bytes)) {
                            api_error("ERROR: Invalid dump_bytes. Usage: TARGET GLITCH BYPASS [attempts] [dump_bytes] [voltage_mv]\r\n");
                            goto api_response;
                        }
                    }
                    if (parts->count >= 6) {
                        if (!parse_u32(parts->parts[5], 0, &glitch_mv) || glitch_mv > 3300) {
                            api_error("ERROR: Invalid voltage_mv (0-3300). Usage: TARGET GLITCH BYPASS [attempts] [dump_bytes] [voltage_mv]\r\n");
                            goto api_response;
                        }
                    }
                    if (attempts < 1) attempts = 1;
                    if (attempts > 100) attempts = 100;
                    target_power_bypass(attempts, dump_bytes, glitch_mv);
                } else if (strcmp(parts->parts[2], "SHADOWBYPASS") == 0) {
                    // RDP1 shadow-load glitch bypass: sweep a timed voltage dip
                    // during POR recovery to corrupt the RDP option-byte shadow,
                    // then read via the FPB chain. Usage: [attempts] [dump_bytes]
                    extern void target_power_shadowbypass(uint32_t max_attempts, uint32_t dump_bytes, uint32_t glitch_mv, uint32_t off_lo, uint32_t off_hi);
                    uint32_t attempts = 2000;
                    uint32_t dump_bytes = 64;
                    uint32_t glitch_mv = 0;
                    uint32_t off_lo = 0, off_hi = 0;   // 0/0 = default full 5..1500us sweep
                    const char *sbusage = "ERROR: Usage: TARGET GLITCH SHADOWBYPASS [attempts] [dump_bytes] [voltage_mv] [off_lo_us] [off_hi_us]\r\n";
                    if (parts->count >= 4) {
                        if (!parse_u32(parts->parts[3], 0, &attempts)) {
                            api_error(sbusage); goto api_response;
                        }
                    }
                    if (parts->count >= 5) {
                        if (!parse_u32(parts->parts[4], 0, &dump_bytes)) {
                            api_error(sbusage); goto api_response;
                        }
                    }
                    if (parts->count >= 6) {
                        if (!parse_u32(parts->parts[5], 0, &glitch_mv) || glitch_mv > 3300) {
                            api_error("ERROR: Invalid voltage_mv (0-3300). Usage: TARGET GLITCH SHADOWBYPASS [attempts] [dump_bytes] [voltage_mv] [off_lo_us] [off_hi_us]\r\n");
                            goto api_response;
                        }
                    }
                    if (parts->count >= 7) {
                        if (!parse_u32(parts->parts[6], 0, &off_lo)) { api_error(sbusage); goto api_response; }
                    }
                    if (parts->count >= 8) {
                        if (!parse_u32(parts->parts[7], 0, &off_hi)) { api_error(sbusage); goto api_response; }
                    }
                    if (attempts < 1) attempts = 1;
                    if (attempts > 200000) attempts = 200000;
                    target_power_shadowbypass(attempts, dump_bytes, glitch_mv, off_lo, off_hi);
                } else if (strcmp(parts->parts[2], "SHADOWSCAN") == 0) {
                    // FAST timing pre-screen: glitch POR + dip, then SWD-read
                    // FLASH_OPTCR and log any change from baseline. Usage: [attempts]
                    extern void target_power_shadowscan(uint32_t max_attempts);
                    uint32_t attempts = 5000;
                    if (parts->count >= 4) {
                        if (!parse_u32(parts->parts[3], 0, &attempts)) {
                            api_error("ERROR: Invalid attempts. Usage: TARGET GLITCH SHADOWSCAN [attempts]\r\n");
                            goto api_response;
                        }
                    }
                    if (attempts < 1) attempts = 1;
                    if (attempts > 500000) attempts = 500000;
                    target_power_shadowscan(attempts);
                } else if (strcmp(parts->parts[2], "LPCBYPASS") == 0) {
                    // ADC-controlled voltage glitch against a CRP-locked LPC.
                    // Reads depth (VMIN) and dwell (WIDTH) from glitch config —
                    // SET VMIN <mV> + SET WIDTH <cycles> before firing.
                    // Usage: TARGET GLITCH LPCBYPASS [count]
                    uint32_t count = 1;
                    if (parts->count >= 4) {
                        if (!parse_u32(parts->parts[3], 0, &count)) {
                            api_error("ERROR: Invalid count. Usage: TARGET GLITCH LPCBYPASS [count]\r\n");
                            goto api_response;
                        }
                    }
                    if (count < 1) count = 1;
                    if (count > 10000) count = 10000;
                    target_power_lpc_glitch(count);
                } else if (strcmp(parts->parts[2], "HALT") == 0) {
                    uint32_t dump_bytes = 0;
                    if (parts->count >= 4) {
                        if (!parse_u32(parts->parts[3], 0, &dump_bytes)) {
                            api_error("ERROR: Invalid dump_bytes. Usage: TARGET GLITCH HALT [dump_bytes]\r\n");
                            goto api_response;
                        }
                    }
                    target_power_halt(dump_bytes);
                } else if (strcmp(parts->parts[2], "CLEANWAKE") == 0) {
                    target_power_cleanwake();
                } else if (strcmp(parts->parts[2], "SHADOWCHAR") == 0) {
                    uint32_t iters = 0;
                    if (parts->count >= 4 && !parse_u32(parts->parts[3], 0, &iters)) {
                        api_error("ERROR: Invalid count. Usage: TARGET GLITCH SHADOWCHAR [iterations]\r\n");
                        goto api_response;
                    }
                    target_power_shadowchar(iters);
                } else if (strcmp(parts->parts[2], "SHADOWTRACE") == 0) {
                    // ADC1/GP27 shunt current trace of the POR window (localize shadow load)
                    // [hold_nrst] 1 = drive nRST LOW throughout (core held in reset) to
                    // identify whether a trace feature is chip reset-exit activity vs a
                    // rig/rail/analog artifact.
                    extern void target_power_shadowtrace(uint32_t samples, uint32_t reps, uint32_t hold_nrst);
                    uint32_t samples = 0, reps = 0, hold_nrst = 0;
                    if (parts->count >= 4 && !parse_u32(parts->parts[3], 0, &samples)) {
                        api_error("ERROR: Invalid samples. Usage: TARGET GLITCH SHADOWTRACE [samples] [reps] [hold_nrst]\r\n");
                        goto api_response;
                    }
                    if (parts->count >= 5 && !parse_u32(parts->parts[4], 0, &reps)) {
                        api_error("ERROR: Invalid reps. Usage: TARGET GLITCH SHADOWTRACE [samples] [reps] [hold_nrst]\r\n");
                        goto api_response;
                    }
                    if (parts->count >= 6 && !parse_u32(parts->parts[5], 0, &hold_nrst)) {
                        api_error("ERROR: Invalid hold_nrst. Usage: TARGET GLITCH SHADOWTRACE [samples] [reps] [hold_nrst]\r\n");
                        goto api_response;
                    }
                    target_power_shadowtrace(samples, reps, hold_nrst);
                } else if (strcmp(parts->parts[2], "LITERAL") == 0) {
                    target_power_literal();
                } else if (strcmp(parts->parts[2], "REGDUMP") == 0) {
                    target_power_regdump();
                } else if (strcmp(parts->parts[2], "GLITCH_REGDUMP") == 0) {
                    uint32_t attempts = 20;
                    if (parts->count >= 4) {
                        if (!parse_u32(parts->parts[3], 0, &attempts)) {
                            api_error("ERROR: Invalid attempts. Usage: TARGET GLITCH GLITCH_REGDUMP [attempts]\r\n");
                            goto api_response;
                        }
                    }
                    if (attempts < 1) attempts = 1;
                    if (attempts > 100) attempts = 100;
                    target_power_glitch_regdump(attempts);
                } else if (strcmp(parts->parts[2], "RESETTEST") == 0) {
                    target_power_resettest();
                } else if (strcmp(parts->parts[2], "ROMFPB") == 0) {
                    // No-glitch RDP1 probe: FPB-remap the boot ROM's software RDP
                    // check while the genuine bootloader runs, then READ flash over
                    // I2C. Requires: F401 target, BOOT0=1 wiring, GP26 rail monitor
                    // unused (no glitching), SWD + I2C (GP4/5) wired.
                    target_power_romfpb();
                } else if (strcmp(parts->parts[2], "ROMFPBCTL") == 0) {
                    // Control experiment: identical early-attach flow but NO FPB
                    // patch — isolates whether the halt/patch or the halt alone is
                    // what breaks the bootloader's I2C.
                    target_power_romfpb_control();
                } else if (strcmp(parts->parts[2], "ROMGADGET") == 0) {
                    // Premise test: SRAM-boot stage2 via brownout (debug domain
                    // dies), stage2 jumps into the boot-ROM read loop with a fake
                    // SRAM register block; SWD recovers the parked flash byte.
                    // Optional arg: variant index (0-4) or "0xADDR" (fetch-probe).
                    if (parts->count >= 4) {
                        const char *a = parts->parts[3];
                        char *end = NULL;
                        if (a[0] == '0' && (a[1] == 'x' || a[1] == 'X')) {
                            uint32_t addr = (uint32_t)strtoul(a, &end, 16);
                            if (end == a || *end != '\0') {
                                uart_cli_printf("ERROR: Bad ROMGADGET address '%s' (expect 0x1FFF0000..0x1FFF77FF)\r\n", a);
                            } else {
                                target_power_romgadget_addr(addr);
                            }
                        } else {
                            uint32_t var = (uint32_t)strtoul(a, &end, 10);
                            if (end == a || *end != '\0') {
                                uart_cli_printf("ERROR: Bad ROMGADGET variant '%s' (0-5 or 0xADDR)\r\n", a);
                            } else {
                                target_power_romgadget_variant(var);
                            }
                        }
                    } else {
                        target_power_romgadget();
                    }
                } else if (strcmp(parts->parts[2], "I2CGATE") == 0) {
                    // Glitch the boot-ROM per-command RDP check (0x1FFF0B94)
                    // during the I2C clock-stretch after the command byte ACK.
                    // Optional arg: attempt count (default 20).
                    uint32_t n = 20;
                    uint32_t mv = 0;   // 0 = auto depth sweep
                    if (parts->count >= 4) {
                        char *end = NULL;
                        n = (uint32_t)strtoul(parts->parts[3], &end, 10);
                        if (end == parts->parts[3] || *end != '\0') {
                            uart_cli_printf("ERROR: Bad I2CGATE attempt count '%s'\r\n", parts->parts[3]);
                            n = 0;
                        }
                    }
                    if (n && parts->count >= 5) {
                        char *end = NULL;
                        mv = (uint32_t)strtoul(parts->parts[4], &end, 10);
                        if (end == parts->parts[4] || *end != '\0') {
                            uart_cli_printf("ERROR: Bad I2CGATE depth '%s' (mV, 0 = auto-sweep)\r\n", parts->parts[4]);
                            n = 0;
                        }
                    }
                    if (n) target_power_i2cgate(n, mv);
                } else if (strcmp(parts->parts[2], "I2CPROBE") == 0) {
                    // SWD-halt mid-stretch at delay_us after the 0x11 frame,
                    // read PC: maps where rdp_locked() runs relative to STOP.
                    // Usage: TARGET GLITCH I2CPROBE [samples] [delay_us]
                    uint32_t n = 10;
                    uint32_t us = 100;
                    if (parts->count >= 4) {
                        char *end = NULL;
                        n = (uint32_t)strtoul(parts->parts[3], &end, 10);
                        if (end == parts->parts[3] || *end != '\0' || n == 0 || n > 500) {
                            uart_cli_printf("ERROR: Bad I2CPROBE sample count '%s' (1..500)\r\n", parts->parts[3]);
                            n = 0;
                        }
                    }
                    if (n && parts->count >= 5) {
                        char *end = NULL;
                        us = (uint32_t)strtoul(parts->parts[4], &end, 10);
                        if (end == parts->parts[4] || *end != '\0' || us > 1000000) {
                            uart_cli_printf("ERROR: Bad I2CPROBE delay '%s' (us, max 1000000)\r\n", parts->parts[4]);
                            n = 0;
                        }
                    }
                    if (n) target_power_i2cprobe(n, us);
                } else if (strcmp(parts->parts[2], "I2CPULSE") == 0) {
                    // PIO ns-resolution rail pulse swept across the stretch.
                    // Usage: TARGET GLITCH I2CPULSE [attempts] [pause_lo] [pause_hi] [pause_step] [width]
                    //   pauses in 6.67ns ticks; width in ticks (0 = default 300 = 2us)
                    uint32_t n = 100, lo = 0, hi = 2000, step = 40, w = 300;
                    bool ok = true;
                    if (parts->count >= 4) {
                        char *end = NULL;
                        n = (uint32_t)strtoul(parts->parts[3], &end, 10);
                        if (end == parts->parts[3] || *end != '\0' || n == 0 || n > 2000) {
                            uart_cli_printf("ERROR: Bad I2CPULSE attempt count '%s' (1..2000)\r\n", parts->parts[3]);
                            ok = false;
                        }
                    }
                    if (ok && parts->count >= 5) {
                        char *end = NULL;
                        lo = (uint32_t)strtoul(parts->parts[4], &end, 10);
                        if (end == parts->parts[4] || *end != '\0') {
                            uart_cli_printf("ERROR: Bad I2CPULSE pause_lo '%s'\r\n", parts->parts[4]);
                            ok = false;
                        }
                    }
                    if (ok && parts->count >= 6) {
                        char *end = NULL;
                        hi = (uint32_t)strtoul(parts->parts[5], &end, 10);
                        if (end == parts->parts[5] || *end != '\0' || hi < lo) {
                            uart_cli_printf("ERROR: Bad I2CPULSE pause_hi '%s' (>= pause_lo)\r\n", parts->parts[5]);
                            ok = false;
                        }
                    }
                    if (ok && parts->count >= 7) {
                        char *end = NULL;
                        step = (uint32_t)strtoul(parts->parts[6], &end, 10);
                        if (end == parts->parts[6] || *end != '\0' || step == 0) {
                            uart_cli_printf("ERROR: Bad I2CPULSE pause_step '%s' (>0)\r\n", parts->parts[6]);
                            ok = false;
                        }
                    }
                    if (ok && parts->count >= 8) {
                        char *end = NULL;
                        w = (uint32_t)strtoul(parts->parts[7], &end, 10);
                        if (end == parts->parts[7] || *end != '\0') {
                            uart_cli_printf("ERROR: Bad I2CPULSE width '%s'\r\n", parts->parts[7]);
                            ok = false;
                        }
                    }
                    if (ok) target_power_i2cpulse(n, lo, hi, step, w);
                } else if (strcmp(parts->parts[2], "ETSRECON") == 0) {
                    // Equivalent-time-sampling power recon (ADC1/GP27 shunt):
                    // reconstruct a sub-ADC-sample power trace of the RDP-check
                    // window from many deterministic repeats, to LOCATE the check
                    // in time (the halt-probe can't — SWD-attach latency >> the
                    // ~0.6us window). Needs no glitch, so the target never BORs.
                    // Usage: TARGET GLITCH ETSRECON [phases] [reps]
                    extern void target_power_etsrecon(uint32_t phases, uint32_t reps);
                    uint32_t phases = 80, reps = 300;
                    bool ok = true;
                    if (parts->count >= 4) {
                        char *end = NULL;
                        phases = (uint32_t)strtoul(parts->parts[3], &end, 10);
                        if (end == parts->parts[3] || *end != '\0' || phases == 0 || phases > 400) {
                            uart_cli_printf("ERROR: Bad ETSRECON phases '%s' (1..400)\r\n", parts->parts[3]);
                            ok = false;
                        }
                    }
                    if (ok && parts->count >= 5) {
                        char *end = NULL;
                        reps = (uint32_t)strtoul(parts->parts[4], &end, 10);
                        if (end == parts->parts[4] || *end != '\0' || reps == 0 || reps > 5000) {
                            uart_cli_printf("ERROR: Bad ETSRECON reps '%s' (1..5000)\r\n", parts->parts[4]);
                            ok = false;
                        }
                    }
                    if (ok) target_power_etsrecon(phases, reps);
                } else if (strcmp(parts->parts[2], "TIMING") == 0) {
                    if (parts->count < 4) {
                        // No args: list breakpoints
                        target_power_timing(NULL, 0, true);
                    } else {
                        const char *bp_name = parts->parts[3];
                        uint32_t samples = 0;  // 0 = use default in target_power_timing()
                        bool bootloader = true;
                        if (parts->count >= 5) {
                            // Check if arg 4 is a boot mode or sample count
                            if (strcasecmp(parts->parts[4], "FLASH") == 0) {
                                bootloader = false;
                            } else if (strcasecmp(parts->parts[4], "BOOTLOADER") == 0) {
                                bootloader = true;
                            } else {
                                if (!parse_u32(parts->parts[4], 0, &samples)) {
                                    api_error("ERROR: Invalid samples. Usage: TARGET GLITCH TIMING <name|0xADDR> [samples] [FLASH|BOOTLOADER]\r\n");
                                    goto api_response;
                                }
                            }
                        }
                        if (parts->count >= 6) {
                            if (strcasecmp(parts->parts[5], "FLASH") == 0) {
                                bootloader = false;
                            } else if (strcasecmp(parts->parts[5], "BOOTLOADER") == 0) {
                                bootloader = true;
                            }
                        }
                        target_power_timing(bp_name, samples, bootloader);
                    }
                }
            }
        } else {
            api_error_printf("ERROR: Unknown TARGET command '%s'\r\n", parts->parts[1]);
        }

    } else if (strcmp(parts->parts[0], "CS") == 0) {
        extern void chipshot_uart_init(void);
        extern void chipshot_uart_send(const char *data);
        extern void chipshot_uart_process(void);
        extern bool chipshot_uart_response_ready(void);
        extern const char* chipshot_uart_get_response(void);
        extern void chipshot_uart_clear_response(void);
        extern const char* chipshot_uart_read_response_blocking(uint32_t timeout_ms);
        extern void chipshot_arm(void);
        extern void chipshot_disarm(void);
        extern void chipshot_fire(void);
        extern void chipshot_set_voltage(uint32_t voltage);
        extern void chipshot_set_pulse(uint32_t pulse_us);
        extern void chipshot_get_status(void);
        extern void chipshot_reset(void);
        extern void chipshot_set_trigger_hw(bool active_high);
        extern void chipshot_set_trigger_sw(void);

        if (parts->count < 2) {
            uart_cli_send("ERROR: Usage: CS <ARM|DISARM|FIRE|STATUS|VOLTAGE|PULSE|RESET|TRIGGER>\r\n");
            goto api_response;
        }

        if (strcmp(parts->parts[1], "ARM") == 0) {
            chipshot_arm();
            uart_cli_send("ChipSHOUTER: Sent arm command\r\n");

            cs_print_response("response", chipshot_uart_read_response_blocking(2000));

        } else if (strcmp(parts->parts[1], "DISARM") == 0) {
            chipshot_disarm();
            uart_cli_send("ChipSHOUTER: Sent disarm command\r\n");

            cs_print_response("response", chipshot_uart_read_response_blocking(2000));

        } else if (strcmp(parts->parts[1], "FIRE") == 0) {
            chipshot_fire();
            uart_cli_send("ChipSHOUTER: Sent trigger command\r\n");

            cs_print_response("response", chipshot_uart_read_response_blocking(2000));

        } else if (strcmp(parts->parts[1], "STATUS") == 0) {
            chipshot_get_status();
            uart_cli_send("ChipSHOUTER: Sent status command\r\n");

            cs_print_response("response", chipshot_uart_read_response_blocking(2000));

        } else if (strcmp(parts->parts[1], "VOLTAGE") == 0) {
            if (parts->count < 3) {
                // Show current voltage by querying status
                uart_cli_send("ChipSHOUTER: Querying status for voltage...\r\n");
                chipshot_get_status();
                cs_print_response("status", chipshot_uart_read_response_blocking(2000));
            } else {
                uint32_t voltage;
                if (!parse_u32(parts->parts[2], 10, &voltage)) {
                    api_error("ERROR: Invalid voltage. Usage: CS VOLTAGE <150-500>\r\n");
                    goto api_response;
                }
                if (voltage < 150 || voltage > 500) {
                    api_error_printf("ERROR: CS voltage %u out of range (150-500 V)\r\n", voltage);
                    goto api_response;
                }
                chipshot_set_voltage(voltage);
                uart_cli_printf("ChipSHOUTER: Sent voltage %u command\r\n", voltage);
                cs_print_response("response", chipshot_uart_read_response_blocking(2000));
            }

        } else if (strcmp(parts->parts[1], "PULSE") == 0) {
            if (parts->count < 3) {
                // Show current pulse width by querying status
                uart_cli_send("ChipSHOUTER: Querying status for pulse width...\r\n");
                chipshot_get_status();
                cs_print_response("status", chipshot_uart_read_response_blocking(2000));
            } else {
                uint32_t pulse_ns;
                if (!parse_u32(parts->parts[2], 10, &pulse_ns)) {
                    api_error("ERROR: Invalid pulse width. Usage: CS PULSE <80-1000> (ns)\r\n");
                    goto api_response;
                }
                if (pulse_ns < 80 || pulse_ns > 1000) {
                    api_error_printf("ERROR: CS pulse width %u out of range (80-1000 ns)\r\n", pulse_ns);
                    goto api_response;
                }
                chipshot_set_pulse(pulse_ns);
                uart_cli_printf("ChipSHOUTER: Sent pulse %u ns command\r\n", pulse_ns);
                cs_print_response("response", chipshot_uart_read_response_blocking(2000));
            }

        } else if (strcmp(parts->parts[1], "RESET") == 0) {
            uart_cli_send("ChipSHOUTER: Sending reset command...\r\n");
            chipshot_reset();

            // Wait 5 seconds for reset to complete, actively draining UART
            uart_cli_send("ChipSHOUTER: Waiting 5 seconds for reset to complete...\r\n");
            uint32_t reset_start = to_ms_since_boot(get_absolute_time());
            while (to_ms_since_boot(get_absolute_time()) - reset_start < 5000) {
                // Continuously drain UART
                while (uart_is_readable(CHIPSHOT_UART_ID)) {
                    uart_getc(CHIPSHOT_UART_ID);
                }
                sleep_ms(10);
            }

            // Clear response buffer to start fresh
            chipshot_uart_clear_response();

            // Now send STATUS command to verify reset was successful
            uart_cli_send("ChipSHOUTER: Verifying reset...\r\n");
            chipshot_get_status();

            // Blocking read for status response
            const char* status_response = chipshot_uart_read_response_blocking(2000);
            if (status_response) {
                uart_cli_send("ChipSHOUTER Status:\r\n");
                send_multiline_response(status_response);
                uart_cli_send("\r\n");

                // Check if errors are cleared (look for "error" or "fault" in response)
                bool has_error = (strstr(status_response, "error") != NULL ||
                                 strstr(status_response, "fault") != NULL ||
                                 strstr(status_response, "Error") != NULL ||
                                 strstr(status_response, "Fault") != NULL);

                if (!has_error) {
                    uart_cli_send("SUCCESS: ChipSHOUTER reset complete, no errors\r\n");
                } else {
                    uart_cli_send("WARNING: ChipSHOUTER may still have errors\r\n");
                }
            } else {
                uart_cli_send("WARNING: Could not verify status after reset\r\n");
            }

        } else if (strcmp(parts->parts[1], "TRIGGER") == 0) {
            if (parts->count < 3) {
                uart_cli_send("ERROR: Usage: CS TRIGGER HW <HIGH|LOW> | CS TRIGGER SW\r\n");
                goto api_response;
            }

            // Match HW/SW argument
            const char *trigger_modes[] = {"HW", "SW"};
            if (!match_and_replace(&parts->parts[2], trigger_modes, 2, "trigger mode")) {
                goto api_response;
            }

            if (strcmp(parts->parts[2], "HW") == 0) {
                // Hardware trigger mode requires HIGH or LOW argument
                if (parts->count < 4) {
                    uart_cli_send("ERROR: Usage: CS TRIGGER HW <HIGH|LOW>\r\n");
                    goto api_response;
                }

                // Match HIGH/LOW argument
                const char *polarity_args[] = {"HIGH", "LOW"};
                if (!match_and_replace(&parts->parts[3], polarity_args, 2, "trigger polarity")) {
                    goto api_response;
                }

                bool active_high = (strcmp(parts->parts[3], "HIGH") == 0);
                chipshot_set_trigger_hw(active_high);
                uart_cli_send("ChipSHOUTER: Sent set trigger hw command (");
                uart_cli_send(active_high ? "active high)\r\n" : "active low)\r\n");
                uart_cli_printf("Configured GPIO%u with %s\r\n",
                    PIN_GLITCH_OUT,
                    active_high ? "pull-down" : "pull-up");

            } else if (strcmp(parts->parts[2], "SW") == 0) {
                chipshot_set_trigger_sw();
                uart_cli_send("ChipSHOUTER: Sent set trigger sw commands\r\n");
            }

            cs_print_response("response", chipshot_uart_read_response_blocking(2000));

        } else if (strcmp(parts->parts[1], "HVOUT") == 0) {
            extern void chipshot_get_hv_out(void);
            chipshot_get_hv_out();
            uart_cli_send("ChipSHOUTER: Querying HV output status...\r\n");
            cs_print_response("HV status", chipshot_uart_read_response_blocking(2000));

        } else if (strcmp(parts->parts[1], "FAULTS") == 0) {
            extern void chipshot_get_faults(void);
            chipshot_get_faults();
            uart_cli_send("ChipSHOUTER: Querying faults...\r\n");
            cs_print_response("faults", chipshot_uart_read_response_blocking(2000));
        } else {
            api_error_printf("ERROR: Unknown CS command '%s'\r\n", parts->parts[1]);
        }

    } else if (strcmp(parts->parts[0], "API") == 0) {
        if (parts->count < 2) {
            // No argument - show current state
            uart_cli_printf("API mode: %s\r\n", api_mode ? "ON" : "OFF");
        } else if (strcmp(parts->parts[1], "ON") == 0) {
            api_mode = true;
            uart_cli_send("OK: API mode enabled\r\n");
        } else if (strcmp(parts->parts[1], "OFF") == 0) {
            api_mode = false;
            uart_cli_send("OK: API mode disabled\r\n");
        } else {
            api_error("ERROR: Usage: API [ON|OFF]\r\n");
        }

    } else if (strcmp(parts->parts[0], "GRBL") == 0) {
        extern void grbl_init(void);
        extern bool grbl_is_active(void);
        extern void grbl_send(const char *gcode);
        extern void grbl_home(void);
        extern void grbl_move_absolute(float x, float y, float feedrate);
        extern void grbl_move_relative(float dx, float dy, float feedrate);
        extern bool grbl_get_position(float *x, float *y, float *z);

        if (parts->count < 2) {
            uart_cli_send("ERROR: Usage: GRBL <SEND|UNLOCK|SET|HOME|MOVE|STEP|POS|Z|TEST|DEBUG>\r\n");
            goto api_response;
        }

        // Auto-initialize Grbl UART if not already active (will auto-deinit target if needed)
        if (!grbl_is_active()) {
            grbl_init();
        }

        if (strcmp(parts->parts[1], "SEND") == 0) {
            if (parts->count < 3) {
                api_error("ERROR: Usage: GRBL SEND <gcode>\r\n");
                goto api_response;
            }
            // Reconstruct G-code from remaining parts, stripping quotes if present
            char gcode[128] = {0};
            for (int i = 2; i < parts->count; i++) {
                const char *part = parts->parts[i];
                // Strip leading quote from first part
                if (i == 2 && part[0] == '"') {
                    part++;
                }
                if (i > 2) strcat(gcode, " ");
                strcat(gcode, part);
            }
            // Strip trailing quote from final string
            size_t len = strlen(gcode);
            if (len > 0 && gcode[len-1] == '"') {
                gcode[len-1] = '\0';
            }
            grbl_send(gcode);
        } else if (strcmp(parts->parts[1], "HOME") == 0) {
            // Move to home position (0,0) - synchronous
            uint32_t timeout_ms = 30000;  // Default 30 second timeout
            if (parts->count >= 3) {
                timeout_ms = atoi(parts->parts[2]);
            }
            if (grbl_move_absolute_sync(0.0f, 0.0f, 300.0f, timeout_ms)) {
                uart_cli_send("OK: Moved to home position (0,0)\r\n");
            } else {
                api_error("ERROR: Move to home failed or timeout\r\n");
            }
        } else if (strcmp(parts->parts[1], "RESET") == 0) {
            grbl_reset();
            uart_cli_send("OK: Grbl soft reset sent\r\n");
        } else if (strcmp(parts->parts[1], "AUTOHOME") == 0) {
            // Synchronous homing - waits for completion
            uint32_t timeout_ms = 60000;  // Default 60 second timeout
            if (parts->count >= 3) {
                timeout_ms = atoi(parts->parts[2]);
            }

            if (grbl_home_sync(timeout_ms)) {
                uart_cli_send("OK: Homing complete\r\n");
            } else {
                api_error("ERROR: Homing failed or timeout\r\n");
            }
        } else if (strcmp(parts->parts[1], "MOVE") == 0) {
            // Synchronous move - waits for ack and idle before returning
            if (parts->count < 4) {
                uart_cli_send("ERROR: Usage: GRBL MOVE <X> <Y> [FEEDRATE] [TIMEOUT_MS]\r\n");
                goto api_response;
            }

            float x = atof(parts->parts[2]);
            float y = atof(parts->parts[3]);
            float feedrate = 300.0f;  // Default 300 mm/min (5mm/sec)
            uint32_t timeout_ms = 30000;  // Default 30 second timeout
            if (parts->count >= 5) {
                feedrate = atof(parts->parts[4]);
            }
            if (parts->count >= 6) {
                timeout_ms = atoi(parts->parts[5]);
            }

            if (grbl_move_absolute_sync(x, y, feedrate, timeout_ms)) {
                uart_cli_printf("OK: Move to X=%.3f Y=%.3f complete\r\n", x, y);
            } else {
                api_error("ERROR: Move failed or timeout\r\n");
            }
        } else if (strcmp(parts->parts[1], "STEP") == 0) {
            // Synchronous step - waits for ack and idle before returning
            if (parts->count < 4) {
                uart_cli_send("ERROR: Usage: GRBL STEP <DX> <DY> [FEEDRATE] [TIMEOUT_MS]\r\n");
                goto api_response;
            }

            float dx = atof(parts->parts[2]);
            float dy = atof(parts->parts[3]);
            float feedrate = 300.0f;  // Default 300 mm/min (5mm/sec)
            uint32_t timeout_ms = 30000;  // Default 30 second timeout
            if (parts->count >= 5) {
                feedrate = atof(parts->parts[4]);
            }
            if (parts->count >= 6) {
                timeout_ms = atoi(parts->parts[5]);
            }

            if (grbl_move_relative_sync(dx, dy, feedrate, timeout_ms)) {
                uart_cli_printf("OK: Step DX=%.3f DY=%.3f complete\r\n", dx, dy);
            } else {
                api_error("ERROR: Step failed or timeout\r\n");
            }
        } else if (strcmp(parts->parts[1], "POS") == 0) {
            float x, y, z;
            if (grbl_get_position(&x, &y, &z)) {
                uart_cli_printf("Position: X=%.3f Y=%.3f Z=%.3f\r\n", x, y, z);
            } else {
                api_error("ERROR: Failed to get position\r\n");
            }
        } else if (strcmp(parts->parts[1], "UNLOCK") == 0) {
            // Unlock alarm state (kill alarm lock) to allow movement without homing
            grbl_send("$X");
            uart_cli_send("OK: Alarm unlocked (movement enabled without homing)\r\n");
        } else if (strcmp(parts->parts[1], "SET") == 0) {
            if (parts->count < 3 || strcmp(parts->parts[2], "HOME") != 0) {
                api_error("ERROR: Usage: GRBL SET HOME\r\n");
                goto api_response;
            }
            // Set current position as home (0,0,0) using G92
            grbl_send("G92 X0 Y0 Z0");
            uart_cli_send("OK: Current position set as home (0,0,0)\r\n");
        } else if (strcmp(parts->parts[1], "TEST") == 0) {
            // Test hardware UART loopback
            extern bool grbl_test_loopback(void);
            grbl_test_loopback();
        } else if (strcmp(parts->parts[1], "DEBUG") == 0) {
            // Debug: Check RX FIFO and report status
            extern int grbl_debug_rx_fifo(char *buffer, int max_len);
            char debug_buf[256];
            int count = grbl_debug_rx_fifo(debug_buf, sizeof(debug_buf));
            if (count > 0) {
                uart_cli_printf("RX FIFO has %d bytes:\r\n", count);
                for (int i = 0; i < count; i++) {
                    uart_cli_printf("  [%d] 0x%02X '%c'\r\n", i, debug_buf[i],
                                    (debug_buf[i] >= 32 && debug_buf[i] < 127) ? debug_buf[i] : '.');
                }
            } else {
                uart_cli_send("RX FIFO is empty\r\n");
            }
        } else if (strcmp(parts->parts[1], "Z") == 0) {
            // Z axis - a DELIBERATELY SEPARATE sub-command set under GRBL. The Z
            // axis is only useful during initial probe setup, never during a
            // sweep campaign, so Z motion is kept off the XY MOVE/STEP commands
            // (no Z arg there) and confined here, where it cannot creep into a
            // sweep script. Same Grbl controller, same shared UART1 on GP8/9.
            extern bool grbl_move_absolute_z_sync(float z, float feedrate, uint32_t timeout_ms);
            extern bool grbl_move_relative_z_sync(float dz, float feedrate, uint32_t timeout_ms);
            const float z_default_feed = 100.0f;  // slow by default: probe descent

            if (parts->count < 3) {
                uart_cli_send("ERROR: Usage: GRBL Z <MOVE|STEP|POS|ZERO>\r\n");
                goto api_response;
            }

            if (strcmp(parts->parts[2], "MOVE") == 0) {
                if (parts->count < 4) {
                    api_error("ERROR: Usage: GRBL Z MOVE <Z> [FEEDRATE] [TIMEOUT_MS]\r\n");
                    goto api_response;
                }
                float z = atof(parts->parts[3]);
                float feedrate = z_default_feed;
                uint32_t timeout_ms = 30000;
                if (parts->count >= 5) feedrate = atof(parts->parts[4]);
                if (parts->count >= 6) timeout_ms = atoi(parts->parts[5]);
                if (grbl_move_absolute_z_sync(z, feedrate, timeout_ms)) {
                    uart_cli_printf("OK: Z move to Z=%.3f complete\r\n", z);
                } else {
                    api_error("ERROR: Z move failed or timeout\r\n");
                }
            } else if (strcmp(parts->parts[2], "STEP") == 0) {
                if (parts->count < 4) {
                    api_error("ERROR: Usage: GRBL Z STEP <DZ> [FEEDRATE] [TIMEOUT_MS]\r\n");
                    goto api_response;
                }
                float dz = atof(parts->parts[3]);
                float feedrate = z_default_feed;
                uint32_t timeout_ms = 30000;
                if (parts->count >= 5) feedrate = atof(parts->parts[4]);
                if (parts->count >= 6) timeout_ms = atoi(parts->parts[5]);
                if (grbl_move_relative_z_sync(dz, feedrate, timeout_ms)) {
                    uart_cli_printf("OK: Z step DZ=%.3f complete\r\n", dz);
                } else {
                    api_error("ERROR: Z step failed or timeout\r\n");
                }
            } else if (strcmp(parts->parts[2], "POS") == 0) {
                float x, y, z;
                if (grbl_get_position(&x, &y, &z)) {
                    uart_cli_printf("Position: Z=%.3f (X=%.3f Y=%.3f)\r\n", z, x, y);
                } else {
                    api_error("ERROR: Failed to get position\r\n");
                }
            } else if (strcmp(parts->parts[2], "ZERO") == 0) {
                // Set current Z as zero (G92 Z0) without touching the X/Y origin
                grbl_send("G92 Z0");
                uart_cli_send("OK: Current Z set as zero (Z0)\r\n");
            } else {
                api_error("ERROR: Unknown GRBL Z command\r\n");
            }
        } else {
            api_error("ERROR: Unknown GRBL command\r\n");
        }

    } else if (strcmp(parts->parts[0], "SWD") == 0) {
        // SWD debug interface commands
        if (parts->count < 2) {
            uart_cli_send("SWD commands:\r\n");
            uart_cli_send("  SWD CONNECT              - Connect (line reset + JTAG-to-SWD)\r\n");
            uart_cli_send("  SWD CONNECTRST           - Connect under reset (hold nRST, halt)\r\n");
            uart_cli_send("  SWD DISCONNECT           - Disconnect and release pins\r\n");
            uart_cli_send("  SWD FILL <addr|region> <val> [n] - Fill n words with pattern\r\n");
            uart_cli_send("  SWD FLASH ERASE <page>   - Erase flash page\r\n");
            uart_cli_send("  SWD HALT                 - Halt target core\r\n");
            uart_cli_send("  SWD IDCODE               - Identify chip (DPIDR + CPUID + debug ID)\r\n");
            uart_cli_send("  SWD OPT                  - Read option bytes\r\n");
            uart_cli_send("  SWD RDP                  - Read RDP level\r\n");
            uart_cli_send("  SWD RDP SET <0|1>        - Set RDP level\r\n");
            uart_cli_send("  SWD READ <addr> [n]      - Read n words (hex dump)\r\n");
            uart_cli_send("  SWD READ <region> [n]    - Read FLASH|SRAM|BOOTROM (default: full)\r\n");
            uart_cli_send("  SWD READ DP|AP <addr>    - Read debug/access port register\r\n");
            uart_cli_send("  SWD REGS                 - Read core registers (r0-r15, xPSR)\r\n");
            uart_cli_send("  SWD RESET [ms|HOLD|RELEASE] - Target reset via nRST (default 100ms)\r\n");
            uart_cli_send("  SWD RESUME               - Resume target core\r\n");
            uart_cli_send("  SWD SETREG <reg> <val>   - Write core register (r0-r12,sp,lr,pc,...)\r\n");
            uart_cli_send("  SWD SPEED [us]               - Get/set clock delay (0=max, default 1)\r\n");
            uart_cli_send("  SWD WRITE <addr|region> <val> - Write memory (auto-verify)\r\n");
            uart_cli_send("  SWD WRITE DP|AP <addr> <val> - Write debug/access port register\r\n");
            uart_cli_send("  SWD BPTEST               - Run FPB breakpoint self-test\r\n");
            goto api_response;
        }

        // Auto-connect for all SWD commands except CONNECT, CONNECTRST, DISCONNECT
        // and RESET. RESET drives nRST as a pure GPIO toggle (swd_nrst_assert/
        // release/pulse) and must work even when no SWD link can be established —
        // e.g. an APPROTECT-locked nRF, where ensure_connected() falls into
        // connect-under-reset, times out on the halt, and would otherwise abort
        // the RESET before it ran (so you could never hold/release reset on a
        // locked part).
        if (strcmp(parts->parts[1], "CONNECT") != 0 &&
            strcmp(parts->parts[1], "CONNECTRST") != 0 &&
            strcmp(parts->parts[1], "DISCONNECT") != 0 &&
            strcmp(parts->parts[1], "RESET") != 0 &&
            strcmp(parts->parts[1], "BPTEST") != 0 &&
            strcmp(parts->parts[1], "SPEED") != 0) {
            if (!swd_ensure_connected()) {
                api_error("ERROR: SWD connection failed (check target power and wiring)\r\n");
                goto api_response;
            }
            // Clear any sticky errors from previous commands
            swd_clear_errors();
        }

        if (strcmp(parts->parts[1], "CONNECT") == 0) {
            target_power_ensure_on();  // energise target first (power-off boot default)
            if (swd_connect()) {
                uint32_t dpidr;
                swd_read_dp(DP_DPIDR, &dpidr);
                uart_cli_printf("OK: Connected, DPIDR=0x%08X\r\n", dpidr);
            } else {
                api_error("ERROR: SWD connect failed (check target power and wiring)\r\n");
            }

        } else if (strcmp(parts->parts[1], "CONNECTRST") == 0) {
            target_power_ensure_on();  // energise target first (power-off boot default)
            if (swd_connect_under_reset()) {
                uart_cli_send("OK: Connected under reset, core halted\r\n");
            } else {
                api_error("ERROR: Connect-under-reset failed\r\n");
            }

        } else if (strcmp(parts->parts[1], "DISCONNECT") == 0) {
            swd_deinit();
            uart_cli_send("OK: SWD disconnected (pins high-Z)\r\n");

        } else if (strcmp(parts->parts[1], "SCAN") == 0) {
            // Enumerate the DAP (APs + CoreSight ROM table). Auto-connect already
            // ran above. SWD-only — no JTAG needed.
            swd_scan();

        } else if (strcmp(parts->parts[1], "SNAPSHOT") == 0) {
            // Diffable capture of non-flash state (regs + peripherals + SRAM).
            uint32_t sram_addr = 0x20000000, sram_len = 256;
            if (parts->count >= 3 && !parse_u32(parts->parts[2], 0, &sram_addr)) {
                api_error("ERROR: Invalid sram_addr. Usage: SWD SNAPSHOT [sram_addr] [sram_len]\r\n");
                goto api_response;
            }
            if (parts->count >= 4 && !parse_u32(parts->parts[3], 0, &sram_len)) {
                api_error("ERROR: Invalid sram_len. Usage: SWD SNAPSHOT [sram_addr] [sram_len]\r\n");
                goto api_response;
            }
            swd_snapshot(sram_addr, sram_len);

        } else if (strcmp(parts->parts[1], "LEAKPROBE") == 0) {
            uint32_t addr = 0;
            if (parts->count < 3 || !parse_u32(parts->parts[2], 0, &addr)) {
                api_error("ERROR: Usage: SWD LEAKPROBE <addr>\r\n");
                goto api_response;
            }
            swd_leakprobe(addr);

        } else if (strcmp(parts->parts[1], "SPEED") == 0) {
            if (parts->count >= 3) {
                uint32_t delay = strtoul(parts->parts[2], NULL, 0);
                swd_set_speed(delay);
                if (delay == 0) {
                    uart_cli_send("OK: SWD speed set to 0 (MAX, no delay)\r\n");
                } else {
                    uart_cli_printf("OK: SWD speed set to %lu us (~%lu kHz)\r\n",
                                    delay, 1000 / (2 * delay));
                }
            } else {
                uint32_t delay = swd_get_speed();
                if (delay == 0) {
                    uart_cli_send("SWD clock delay: 0 (MAX, no delay)\r\n");
                } else {
                    uart_cli_printf("SWD clock delay: %lu us (~%lu kHz)\r\n",
                                    delay, 1000 / (2 * delay));
                }
            }

        } else if (strcmp(parts->parts[1], "IDCODE") == 0) {
            // Auto-connect already ran; just read DPIDR
            uint32_t dpidr;
            if (!swd_read_dp(DP_DPIDR, &dpidr) || dpidr == 0) {
                api_error("ERROR: Could not read DPIDR\r\n");
                goto api_response;
            }
            uart_cli_printf("DPIDR:    0x%08X\r\n", dpidr);
            uint16_t designer = (dpidr >> 1) & 0x7FF;
            uart_cli_printf("  Designer: 0x%03X%s, PartNo: 0x%02X, Rev: %u, Ver: %u\r\n",
                           designer, designer == 0x23B ? " (ARM)" : "",
                           (dpidr >> 20) & 0xFF, (dpidr >> 28) & 0xF, (dpidr >> 12) & 0xF);

            // DPIDR-based family hint: needs NO AHB-AP, so it works even while the
            // part is locked (when the CPUID/ROM-table reads below are blocked and
            // read back as junk). The nRF52 DP ID is a reliable fingerprint on its own.
            if (dpidr == NRF_DPIDR) {
                extern void target_set_type(target_type_t type);
                uart_cli_send("  Chip (from DPIDR): nRF52 series (Cortex-M4; CPUID hidden until APPROTECT bypass)\r\n");
                target_set_type(TARGET_NRF52840);
                uart_cli_send("  TARGET auto-set to NRF52840 (TARGET GLITCH STATUS / TARGET GLITCH APPROTECT)\r\n");
            }

            uint32_t cpuid = 0, dbg_id = 0;
            if (swd_detect(&cpuid, &dbg_id)) {
                uart_cli_printf("CPUID:    0x%08X\r\n", cpuid);
                uint8_t impl = (cpuid >> 24) & 0xFF;
                uint8_t var = (cpuid >> 20) & 0xF;
                uint16_t part = (cpuid >> 4) & 0xFFF;
                uint8_t rev = cpuid & 0xF;
                uart_cli_printf("  Implementer: 0x%02X%s\r\n", impl,
                               impl == 0x41 ? " (ARM)" : "");
                const char *core = "Unknown";
                if (part == 0xC23) core = "Cortex-M3";
                else if (part == 0xC24) core = "Cortex-M4";
                else if (part == 0xC27) core = "Cortex-M7";
                else if (part == 0xC60) core = "Cortex-M0+";
                uart_cli_printf("  Core: %s r%up%u\r\n", core, var, rev);

                uart_cli_printf("DBG_ID:   0x%08X\r\n", dbg_id);
                uint16_t dev_id = dbg_id & 0xFFF;
                uint16_t rev_id = (dbg_id >> 16) & 0xFFFF;
                uart_cli_printf("  DEV_ID: 0x%03X, REV_ID: 0x%04X\r\n", dev_id, rev_id);

                // Identify the part and auto-set TARGET from the central DEV_ID table.
                // Skip for an nRF already identified from its DPIDR above: while the
                // part is locked the AHB-AP DEV_ID is junk and must not clobber the
                // nRF type or print a bogus STM32 name.
                if (dpidr != NRF_DPIDR) {
                    uart_cli_printf("  Chip: %s\r\n", stm32_chip_name_from_dev_id(dev_id));

                    extern void target_set_type(target_type_t type);
                    target_type_t auto_tt = stm32_family_from_dev_id(dev_id);
                    if (auto_tt != TARGET_NONE) {
                        target_set_type(auto_tt);
                        const stm32_target_info_t *ai = stm32_get_target_info(auto_tt);
                        uart_cli_printf("  TARGET auto-set to %s\r\n", ai->name);
                    }
                }
            } else {
                api_error("ERROR: Could not read CPUID/debug registers\r\n");
            }

        } else if (strcmp(parts->parts[1], "HALT") == 0) {
            if (swd_halt()) {
                uart_cli_send("OK: Target halted\r\n");
            } else {
                api_error("ERROR: Halt failed\r\n");
            }

        } else if (strcmp(parts->parts[1], "RESUME") == 0) {
            if (swd_resume()) {
                uart_cli_send("OK: Target resumed\r\n");
            } else {
                api_error("ERROR: Resume failed\r\n");
            }

        } else if (strcmp(parts->parts[1], "STEP") == 0) {
            // Single-step N instructions (default 1). Core must be halted.
            uint32_t n = 1;
            if (parts->count >= 3) n = strtoul(parts->parts[2], NULL, 0);
            if (n == 0 || n > 100000) { api_error("ERROR: count 1..100000\r\n"); goto api_response; }
            swd_halt();
            uint32_t i;
            for (i = 0; i < n; i++) { if (!swd_step()) break; }
            uint32_t pc = 0, xpsr = 0;
            swd_read_core_reg(15, &pc);
            swd_read_core_reg(16, &xpsr);
            uart_cli_printf("OK: stepped %lu/%lu; pc=0x%08X xPSR=0x%08X\r\n",
                            (unsigned long)i, (unsigned long)n, (unsigned)pc, (unsigned)xpsr);

        } else if (strcmp(parts->parts[1], "ROMREAD") == 0) {
            // SWD ROMREAD <flash_addr> <len> — dump flash by single-stepping the
            // F401 boot ROM's own read gadget (0x1FFF0550: ldrb r0,[r5],#1), which
            // sits AFTER the ROM's software RDP check. Tests whether a core data
            // read executed from ROM-region PC is HW-permitted at RDP1 while debug
            // is attached (the untested cell vs. AHB-AP reads, which fault).
            #define F401_ROM_LDRB_GADGET 0x1FFF0550u
            uint32_t faddr = 0, flen = 0;
            if (parts->count < 4 ||
                !parse_u32(parts->parts[2], 0, &faddr) ||
                !parse_u32(parts->parts[3], 0, &flen)) {
                api_error("ERROR: Usage: SWD ROMREAD <flash_addr> <len>\r\n");
                goto api_response;
            }
            if (flen == 0 || flen > 4096) { api_error("ERROR: len 1..4096\r\n"); goto api_response; }
            if (!swd_ensure_connected()) { api_error("ERROR: SWD not connected\r\n"); goto api_response; }
            if (!swd_halt()) { api_error("ERROR: halt failed\r\n"); goto api_response; }
            // Pre-check 1: is the boot ROM itself reachable over the debug port?
            // At RDP1 the system-memory ROM faults to AHB-AP reads (walled like flash),
            // so the gadget can never be reached this way. Report it plainly.
            uint32_t rom_probe = 0;
            if (swd_read_mem(F401_ROM_LDRB_GADGET, &rom_probe, 1) != 1) {
                api_error("ERROR: boot ROM 0x1FFF0550 not readable via SWD (RDP1 walls the ROM "
                          "off the debug port, same as flash) -- gadget unreachable, bypass blocked\r\n");
                goto api_response;
            }
            // Pre-check 2: can the CPU execute a ROM instruction under debug? Step the
            // gadget once and confirm r5 actually post-incremented. If not, the core
            // won't run ROM code when the debugger redirects PC there.
            if (!swd_write_core_reg(5, faddr)) { api_error("ERROR: set r5 failed\r\n"); goto api_response; }
            swd_write_core_reg(15, F401_ROM_LDRB_GADGET);
            swd_step();
            uint32_t r5_chk = faddr;
            swd_read_core_reg(5, &r5_chk);
            if (r5_chk != faddr + 1) {
                uart_cli_printf("ERROR: ROM not executable under debug (r5 stayed 0x%08X after stepping "
                                "the gadget) -- CPU won't run ROM code when PC is set by SWD at RDP1\r\n",
                                (unsigned)r5_chk);
                goto api_response;
            }
            if (!swd_write_core_reg(5, faddr)) { api_error("ERROR: set r5 failed\r\n"); goto api_response; }
            uart_cli_printf("ROMREAD gadget 0x%08X, r5=0x%08X, %lu bytes:\r\n",
                            F401_ROM_LDRB_GADGET, (unsigned)faddr, (unsigned long)flen);
            uint8_t line[16];
            uint32_t got = 0, fails = 0;
            for (got = 0; got < flen; got++) {
                if (!swd_write_core_reg(15, F401_ROM_LDRB_GADGET)) { fails++; }
                if (!swd_step()) { fails++; }
                uint32_t v = 0;
                if (!swd_read_core_reg(0, &v)) { fails++; }
                line[got % 16] = (uint8_t)(v & 0xFF);
                if (got % 16 == 15 || got == flen - 1) {
                    uint32_t nl = (got % 16) + 1;
                    uint32_t base = faddr + got - nl + 1;
                    uart_cli_printf("0x%08X:", (unsigned)base);
                    for (uint32_t j = 0; j < nl; j++) uart_cli_printf(" %02X", line[j]);
                    uart_cli_send("\r\n");
                }
            }
            // Report the gadget's own PC after the last step (should stay in ROM if
            // the reads are permitted; a jump to a fault handler = HW block/lockup).
            uint32_t pc = 0, r5 = 0;
            swd_read_core_reg(15, &pc);
            swd_read_core_reg(5, &r5);
            uart_cli_printf("ROMREAD done: %lu bytes, %lu SWD errs; pc=0x%08X r5=0x%08X\r\n",
                            (unsigned long)flen, (unsigned long)fails, (unsigned)pc, (unsigned)r5);

        } else if (strcmp(parts->parts[1], "REGS") == 0) {
            // Must halt to read registers
            swd_halt();
            sleep_ms(10);
            const char *reg_names[] = {
                "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7",
                "r8", "r9", "r10", "r11", "r12", "sp", "lr", "pc",
                "xPSR", "MSP", "PSP"
            };
            for (int i = 0; i <= 18; i++) {
                uint32_t val;
                if (swd_read_core_reg(i, &val)) {
                    uart_cli_printf("  %-5s = 0x%08X\r\n", reg_names[i], val);
                } else {
                    uart_cli_printf("  %-5s = <read failed>\r\n", reg_names[i]);
                }
            }

        } else if (strcmp(parts->parts[1], "SETREG") == 0) {
            // SWD SETREG <reg> <value> — write core register via DCRSR/DCRDR
            // reg: 0-12=r0-r12, 13=sp, 14=lr, 15=pc, 16=xPSR, 17=MSP, 18=PSP
            // Also accepts names: r0-r12, sp, lr, pc, xpsr, msp, psp
            if (parts->count < 4) {
                api_error("ERROR: Usage: SWD SETREG <reg|name> <value>\r\n");
                goto api_response;
            }
            int reg_num = -1;
            const char *rarg = parts->parts[2];
            // Try register name first
            const char *rnames[] = {"r0","r1","r2","r3","r4","r5","r6","r7",
                                    "r8","r9","r10","r11","r12","sp","lr","pc",
                                    "xpsr","msp","psp"};
            for (int i = 0; i < 19; i++) {
                if (strcasecmp(rarg, rnames[i]) == 0) { reg_num = i; break; }
            }
            if (reg_num < 0) {
                reg_num = (int)strtoul(rarg, NULL, 0);
                if (reg_num > 18) {
                    api_error("ERROR: Register must be 0-18 or name (r0-r12,sp,lr,pc,xpsr,msp,psp)\r\n");
                    goto api_response;
                }
            }
            uint32_t val = strtoul(parts->parts[3], NULL, 16);
            if (swd_write_core_reg(reg_num, val)) {
                uart_cli_printf("OK: %s = 0x%08X\r\n", rnames[reg_num], val);
            } else {
                api_error("ERROR: Failed to write register\r\n");
            }

        } else if (strcmp(parts->parts[1], "READ") == 0) {
            if (parts->count < 3) {
                api_error("ERROR: Usage: SWD READ <addr|AP|BOOTROM|DP|FLASH|MEM|SRAM> [count]\r\n");
                goto api_response;
            }

            // Resolve operation type: DP=0, AP=1, MEM=2
            enum { SWD_DP, SWD_AP, SWD_MEM } op;
            uint32_t addr;
            int count_arg_idx;  // which parts[] index holds the optional count

            uint32_t alias_addr;
            uint32_t alias_size = 0;  // bytes; 0 = not an alias
            if (is_mem_alias(parts->parts[2])) {
                // SWD READ FLASH [count]
                if (!resolve_mem_alias(parts->parts[2], &alias_addr, &alias_size))
                    goto api_response;
                op = SWD_MEM;
                addr = alias_addr;
                count_arg_idx = 3;
            } else if (strcmp(parts->parts[2], "MEM") == 0 && parts->count >= 4
                       && is_mem_alias(parts->parts[3])) {
                // SWD READ MEM FLASH [count]
                if (!resolve_mem_alias(parts->parts[3], &alias_addr, &alias_size))
                    goto api_response;
                op = SWD_MEM;
                addr = alias_addr;
                count_arg_idx = 4;
            } else if (strcmp(parts->parts[2], "DP") == 0) {
                if (parts->count < 4) { api_error("ERROR: Usage: SWD READ DP <addr>\r\n"); goto api_response; }
                op = SWD_DP;
                if (!parse_u32(parts->parts[3], 16, &addr)) {
                    api_error("ERROR: Invalid address. Usage: SWD READ DP <addr>\r\n");
                    goto api_response;
                }
                count_arg_idx = -1;
            } else if (strcmp(parts->parts[2], "AP") == 0) {
                if (parts->count < 4) { api_error("ERROR: Usage: SWD READ AP <addr>\r\n"); goto api_response; }
                op = SWD_AP;
                if (!parse_u32(parts->parts[3], 16, &addr)) {
                    api_error("ERROR: Invalid address. Usage: SWD READ AP <addr>\r\n");
                    goto api_response;
                }
                count_arg_idx = -1;
            } else if (strcmp(parts->parts[2], "MEM") == 0) {
                if (parts->count < 4) { api_error("ERROR: Usage: SWD READ MEM <addr> [count]\r\n"); goto api_response; }
                op = SWD_MEM;
                if (!parse_u32(parts->parts[3], 16, &addr)) {
                    api_error("ERROR: Invalid address. Usage: SWD READ MEM <addr> [count]\r\n");
                    goto api_response;
                }
                count_arg_idx = 4;
            } else {
                // Treat as raw hex address: SWD READ <addr> [count]
                op = SWD_MEM;
                if (!parse_u32(parts->parts[2], 16, &addr)) {
                    api_error("ERROR: Invalid address. Usage: SWD READ <addr|AP|BOOTROM|DP|FLASH|MEM|SRAM> [count]\r\n");
                    goto api_response;
                }
                count_arg_idx = 3;
            }

            switch (op) {
            case SWD_DP: {
                uint32_t value;
                if (swd_read_dp(addr & 0xC, &value))
                    uart_cli_printf("OK: DP[0x%X] = 0x%08X\r\n", addr & 0xC, value);
                else
                    api_error_printf("ERROR: DP read failed (ACK=0x%X)\r\n", swd_get_last_ack());
                break;
            }
            case SWD_AP: {
                uint32_t value;
                if (swd_read_ap(0, addr, &value))
                    uart_cli_printf("OK: AP[0x%02X] = 0x%08X\r\n", addr, value);
                else
                    api_error_printf("ERROR: AP read failed (ACK=0x%X)\r\n", swd_get_last_ack());
                break;
            }
            case SWD_MEM: {
                // Determine byte count
                uint32_t bytes;
                if (count_arg_idx >= 0 && parts->count > (uint32_t)count_arg_idx) {
                    uint32_t cnt;
                    if (!parse_u32(parts->parts[count_arg_idx], 0, &cnt)) {
                        api_error("ERROR: Invalid count\r\n");
                        goto api_response;
                    }
                    bytes = cnt * 4;
                } else if (alias_size > 0) {
                    bytes = alias_size;
                } else {
                    bytes = 4;  // default: 1 word
                }
                uint32_t words = (bytes + 3) / 4;

                uart_cli_printf("Reading %u bytes from 0x%08X:\r\n", bytes, addr);
                uint32_t buf[64];
                bool had_error = false;
                for (uint32_t offset = 0; offset < words; offset += 64) {
                    uint32_t chunk = words - offset;
                    if (chunk > 64) chunk = 64;
                    uint32_t nread = swd_read_mem(addr + offset * 4, buf, chunk);
                    if (nread == 0) {
                        // Try to recover: clear errors and retry once
                        swd_clear_errors();
                        nread = swd_read_mem(addr + offset * 4, buf, chunk);
                    }
                    if (nread == 0) {
                        api_error_printf("ERROR: Read failed at 0x%08X (ACK=0x%X)\r\n",
                                         addr + offset * 4, swd_get_last_ack());
                        had_error = true;
                        break;
                    }
                    // Hex dump: 16 bytes per line with ASCII
                    uint8_t *p = (uint8_t *)buf;
                    for (uint32_t i = 0; i < nread * 4 && (offset * 4 + i) < bytes; i += 16) {
                        uint32_t line_addr = addr + offset * 4 + i;
                        uart_cli_printf("0x%08X:", line_addr);
                        for (uint32_t j = i; j < i + 16 && (offset * 4 + j) < bytes; j++) {
                            if (j < nread * 4)
                                uart_cli_printf(" %02X", p[j]);
                            else
                                uart_cli_send("   ");
                        }
                        uart_cli_send("  ");
                        for (uint32_t j = i; j < i + 16 && (offset * 4 + j) < bytes; j++) {
                            char c = (j < nread * 4) ? p[j] : '.';
                            if (c < 32 || c > 126) c = '.';
                            uart_cli_printf("%c", c);
                        }
                        uart_cli_send("\r\n");
                    }
                }
                if (!had_error)
                    uart_cli_send("OK: Read complete\r\n");
                break;
            }
            }

        } else if (strcmp(parts->parts[1], "WRITE") == 0) {
            if (parts->count < 4) {
                api_error("ERROR: Usage: SWD WRITE <addr|AP|BOOTROM|DP|FLASH|MEM|SRAM> <value>\r\n");
                goto api_response;
            }

            // Resolve operation type
            enum { SWD_WR_DP, SWD_WR_AP, SWD_WR_MEM } op;
            uint32_t addr;
            int val_arg_idx;  // which parts[] index holds the value/data

            uint32_t alias_addr;
            if (is_mem_alias(parts->parts[2])) {
                if (!resolve_mem_alias(parts->parts[2], &alias_addr, NULL))
                    goto api_response;
                op = SWD_WR_MEM;
                addr = alias_addr;
                val_arg_idx = 3;
            } else if (strcmp(parts->parts[2], "MEM") == 0 && parts->count >= 5
                       && is_mem_alias(parts->parts[3])) {
                if (!resolve_mem_alias(parts->parts[3], &alias_addr, NULL))
                    goto api_response;
                op = SWD_WR_MEM;
                addr = alias_addr;
                val_arg_idx = 4;
            } else if (strcmp(parts->parts[2], "DP") == 0) {
                if (parts->count < 5) { api_error("ERROR: Usage: SWD WRITE DP <addr> <value>\r\n"); goto api_response; }
                op = SWD_WR_DP;
                if (!parse_u32(parts->parts[3], 16, &addr)) {
                    api_error("ERROR: Invalid address. Usage: SWD WRITE DP <addr> <value>\r\n");
                    goto api_response;
                }
                val_arg_idx = 4;
            } else if (strcmp(parts->parts[2], "AP") == 0) {
                if (parts->count < 5) { api_error("ERROR: Usage: SWD WRITE AP <addr> <value>\r\n"); goto api_response; }
                op = SWD_WR_AP;
                if (!parse_u32(parts->parts[3], 16, &addr)) {
                    api_error("ERROR: Invalid address. Usage: SWD WRITE AP <addr> <value>\r\n");
                    goto api_response;
                }
                val_arg_idx = 4;
            } else if (strcmp(parts->parts[2], "MEM") == 0) {
                if (parts->count < 5) { api_error("ERROR: Usage: SWD WRITE MEM <addr> <value>\r\n"); goto api_response; }
                op = SWD_WR_MEM;
                if (!parse_u32(parts->parts[3], 16, &addr)) {
                    api_error("ERROR: Invalid address. Usage: SWD WRITE MEM <addr> <value>\r\n");
                    goto api_response;
                }
                val_arg_idx = 4;
            } else {
                // Treat as raw hex address: SWD WRITE <addr> <value>
                op = SWD_WR_MEM;
                if (!parse_u32(parts->parts[2], 16, &addr)) {
                    api_error("ERROR: Invalid address. Usage: SWD WRITE <addr|AP|BOOTROM|DP|FLASH|MEM|SRAM> <value>\r\n");
                    goto api_response;
                }
                val_arg_idx = 3;
            }

            switch (op) {
            case SWD_WR_DP: {
                uint32_t value;
                if (!parse_u32(parts->parts[val_arg_idx], 16, &value)) {
                    api_error("ERROR: Invalid value. Usage: SWD WRITE DP <addr> <value>\r\n");
                    goto api_response;
                }
                uart_cli_printf("Writing DP[0x%X] = 0x%08X\r\n", addr & 0xC, value);
                if (swd_write_dp(addr & 0xC, value))
                    uart_cli_printf("OK: DP[0x%X] = 0x%08X\r\n", addr & 0xC, value);
                else
                    api_error_printf("ERROR: DP write failed (ACK=0x%X)\r\n", swd_get_last_ack());
                break;
            }
            case SWD_WR_AP: {
                uint32_t value;
                if (!parse_u32(parts->parts[val_arg_idx], 16, &value)) {
                    api_error("ERROR: Invalid value. Usage: SWD WRITE AP <addr> <value>\r\n");
                    goto api_response;
                }
                uart_cli_printf("Writing AP[0x%02X] = 0x%08X\r\n", addr, value);
                if (swd_write_ap(0, addr, value))
                    uart_cli_printf("OK: AP[0x%02X] = 0x%08X\r\n", addr, value);
                else
                    api_error_printf("ERROR: AP write failed (ACK=0x%X)\r\n", swd_get_last_ack());
                break;
            }
            case SWD_WR_MEM: {
                uint32_t value;
                if (!parse_u32(parts->parts[val_arg_idx], 16, &value)) {
                    api_error("ERROR: Invalid value (max 8 hex digits). Usage: SWD WRITE <addr> <value>\r\n");
                    goto api_response;
                }
                uart_cli_printf("Writing [0x%08X] = 0x%08X\r\n", addr, value);

                // Auto-detect flash address and use flash controller
                if (addr >= 0x08000000 && addr < 0x08100000) {
                    extern target_type_t target_get_type(void);
                    target_type_t tt = target_get_type();
                    if (!target_is_stm32(tt)) {
                        if (!swd_auto_detect_target()) {
                            api_error("ERROR: Flash write needs TARGET set\r\n");
                            goto api_response;
                        }
                        tt = target_get_type();
                    }
                    const stm32_target_info_t *info = stm32_get_target_info(tt);
                    if (!info) {
                        api_error("ERROR: Flash write to 0x080xxxxx is STM32-only "
                                  "(nRF52840 flash is at 0x0 and needs the NVMC)\r\n");
                        goto api_response;
                    }

                    // Require ERASE keyword for flash writes
                    bool do_erase = false;
                    if ((uint32_t)(val_arg_idx + 1) < parts->count &&
                        strcmp(parts->parts[val_arg_idx + 1], "ERASE") == 0) {
                        do_erase = true;
                    }

                    if (!do_erase) {
                        uint32_t page = (addr - 0x08000000) / info->page_size;
                        uart_cli_printf("Address 0x%08X is flash (page %u, %u bytes).\r\n",
                                        addr, page, info->page_size);
                        uart_cli_send("Flash writes require page erase first.\r\n");
                        uart_cli_send("Append ERASE to confirm: SWD WRITE <addr> <val> ERASE\r\n");
                        goto api_response;
                    }

                    uint32_t page = (addr - 0x08000000) / info->page_size;
                    uart_cli_printf("Erasing page %u...\r\n", page);
                    if (!swd_stm32_flash_erase_page(info, page)) {
                        api_error("ERROR: Flash erase failed\r\n");
                        goto api_response;
                    }

                    if (!swd_stm32_flash_unlock(info)) {
                        api_error("ERROR: Flash unlock failed\r\n");
                        goto api_response;
                    }
                    uint8_t data[4] = { value & 0xFF, (value >> 8) & 0xFF,
                                        (value >> 16) & 0xFF, (value >> 24) & 0xFF };
                    uint32_t written = swd_stm32_flash_write(info, addr, data, 4);
                    swd_clear_errors();
                    uint32_t readback;
                    if (written == 4 && swd_read_mem(addr, &readback, 1) > 0) {
                        if (readback == value)
                            uart_cli_printf("OK: [0x%08X] = 0x%08X (verified)\r\n", addr, value);
                        else
                            api_error_printf("ERROR: Verify failed at 0x%08X: wrote 0x%08X, read 0x%08X\r\n",
                                             addr, value, readback);
                    } else {
                        api_error_printf("ERROR: Flash write failed at 0x%08X\r\n", addr);
                    }
                    break;
                }

                uint32_t written = swd_write_mem(addr, &value, 1);
                // Clear any sticky errors before verify read
                swd_clear_errors();
                uint32_t readback;
                if (written > 0 && swd_read_mem(addr, &readback, 1) > 0) {
                    if (readback == value)
                        uart_cli_printf("OK: [0x%08X] = 0x%08X (verified)\r\n", addr, value);
                    else
                        api_error_printf("ERROR: Verify failed at 0x%08X: wrote 0x%08X, read 0x%08X\r\n",
                                         addr, value, readback);
                } else {
                    api_error_printf("ERROR: Write failed at 0x%08X (ACK=0x%X)\r\n", addr, swd_get_last_ack());
                }
                break;
            }
            }

        } else if (strcmp(parts->parts[1], "FILL") == 0) {
            // SWD FILL <addr|FLASH|SRAM|BOOTROM> <value> [words]
            if (parts->count < 4) {
                api_error("ERROR: Usage: SWD FILL <addr|FLASH|SRAM|BOOTROM> <value> [words]\r\n");
                goto api_response;
            }
            uint32_t addr;
            uint32_t alias_size = 0;
            int val_idx, count_idx;

            if (is_mem_alias(parts->parts[2])) {
                if (!resolve_mem_alias(parts->parts[2], &addr, &alias_size))
                    goto api_response;
                val_idx = 3;
                count_idx = 4;
            } else {
                if (!parse_u32(parts->parts[2], 16, &addr)) {
                    api_error("ERROR: Invalid address. Usage: SWD FILL <addr> <value> <words>\r\n");
                    goto api_response;
                }
                val_idx = 3;
                count_idx = 4;
                if (parts->count < 5) {
                    api_error("ERROR: Usage: SWD FILL <addr> <value> <words>\r\n");
                    goto api_response;
                }
            }

            uint32_t pattern;
            if (!parse_u32(parts->parts[val_idx], 16, &pattern)) {
                api_error("ERROR: Invalid pattern (max 8 hex digits). Usage: SWD FILL <addr> <value> [words]\r\n");
                goto api_response;
            }
            // Parse optional word count — skip ERASE keyword
            uint32_t words = 0;
            bool have_count = false;
            if ((uint32_t)count_idx < parts->count &&
                strcmp(parts->parts[count_idx], "ERASE") != 0) {
                if (!parse_u32(parts->parts[count_idx], 0, &words)) {
                    api_error("ERROR: Invalid word count\r\n");
                    goto api_response;
                }
                have_count = true;
            }
            if (!have_count) {
                if (alias_size > 0)
                    words = alias_size / 4;
                else
                    words = 1;
            }
            if (words == 0) words = 1;

            uart_cli_printf("Filling %u words at 0x%08X with pattern 0x%08X\r\n", words, addr, pattern);

            // Flash fill: needs erase + flash controller
            if (addr >= 0x08000000 && addr < 0x08100000) {
                // Check for ERASE keyword
                bool has_erase = false;
                for (uint32_t i = val_idx + 1; i < parts->count; i++) {
                    if (strcmp(parts->parts[i], "ERASE") == 0) { has_erase = true; break; }
                }
                if (!has_erase) {
                    uint32_t bytes = words * 4;
                    extern target_type_t target_get_type(void);
                    target_type_t tt = target_get_type();
                    if (!target_is_stm32(tt)) swd_auto_detect_target();
                    tt = target_get_type();
                    const stm32_target_info_t *info = stm32_get_target_info(tt);
                    uint32_t pages = info ? (bytes + info->page_size - 1) / info->page_size : 0;
                    uart_cli_printf("Fill covers %u bytes of flash (%u pages).\r\n", bytes, pages);
                    uart_cli_send("Flash fill requires page erase first.\r\n");
                    uart_cli_send("Append ERASE to confirm: SWD FILL <target> <val> [n] ERASE\r\n");
                    goto api_response;
                }

                extern target_type_t target_get_type(void);
                target_type_t tt = target_get_type();
                if (!target_is_stm32(tt)) {
                    if (!swd_auto_detect_target()) {
                        api_error("ERROR: Flash fill needs TARGET set\r\n");
                        goto api_response;
                    }
                    tt = target_get_type();
                }
                const stm32_target_info_t *info = stm32_get_target_info(tt);
                if (!info) {
                    api_error("ERROR: Flash fill to 0x080xxxxx is STM32-only "
                              "(nRF52840 flash is at 0x0 and needs the NVMC)\r\n");
                    goto api_response;
                }

                // Erase all pages covered by the fill
                uint32_t bytes = words * 4;
                uint32_t first_page = (addr - 0x08000000) / info->page_size;
                uint32_t last_page = (addr + bytes - 1 - 0x08000000) / info->page_size;
                for (uint32_t p = first_page; p <= last_page; p++) {
                    uart_cli_printf("Erasing page %u...\r\n", p);
                    if (!swd_stm32_flash_erase_page(info, p)) {
                        api_error_printf("ERROR: Flash erase failed on page %u\r\n", p);
                        goto api_response;
                    }
                }

                // Write pattern via flash controller
                if (!swd_stm32_flash_unlock(info)) {
                    api_error("ERROR: Flash unlock failed\r\n");
                    goto api_response;
                }

                uart_cli_printf("Programming %u words...\r\n", words);
                uint8_t pat_bytes[4] = { pattern & 0xFF, (pattern >> 8) & 0xFF,
                                         (pattern >> 16) & 0xFF, (pattern >> 24) & 0xFF };
                // Build a small page buffer and write page-by-page
                uint8_t page_buf[2048];
                for (uint32_t i = 0; i < sizeof(page_buf); i += 4) {
                    page_buf[i] = pat_bytes[0]; page_buf[i+1] = pat_bytes[1];
                    page_buf[i+2] = pat_bytes[2]; page_buf[i+3] = pat_bytes[3];
                }

                uint32_t written_total = 0;
                bool had_error = false;
                uint32_t remaining = bytes;
                uint32_t cur_addr = addr;
                while (remaining > 0) {
                    uint32_t chunk = remaining;
                    // Cap at the page_buf size, NOT page_size — on F4 page_size is
                    // 16 KB (sector) but page_buf is 2 KB, so chunking by page_size
                    // would over-read the buffer.
                    if (chunk > sizeof(page_buf)) chunk = sizeof(page_buf);
                    uint32_t w = swd_stm32_flash_write(info, cur_addr, page_buf, chunk);
                    written_total += w;
                    if (w < chunk) {
                        api_error_printf("ERROR: Flash write failed at 0x%08X, wrote %u/%u bytes\r\n",
                                         cur_addr + w, written_total, bytes);
                        had_error = true;
                        break;
                    }
                    cur_addr += chunk;
                    remaining -= chunk;
                }
                if (!had_error) {
                    // Spot-check verify
                    swd_clear_errors();
                    uint32_t v0, v1;
                    bool v_ok = true;
                    if (swd_read_mem(addr, &v0, 1) > 0 && v0 != pattern) v_ok = false;
                    if (words > 1 && swd_read_mem(addr + (words - 1) * 4, &v1, 1) > 0 && v1 != pattern) v_ok = false;
                    if (v_ok)
                        uart_cli_printf("OK: Filled %u words (%u bytes) verified\r\n", words, bytes);
                    else
                        api_error_printf("ERROR: Fill verify failed\r\n");
                }
                goto api_response;
            }

            // RAM fill: direct write
            uint32_t buf[64];
            for (uint32_t i = 0; i < 64; i++) buf[i] = pattern;

            uart_cli_printf("Filling %u words at 0x%08X with 0x%08X...\r\n", words, addr, pattern);
            uint32_t written_total = 0;
            bool had_error = false;
            for (uint32_t offset = 0; offset < words; offset += 64) {
                uint32_t chunk = words - offset;
                if (chunk > 64) chunk = 64;
                uint32_t nw = swd_write_mem(addr + offset * 4, buf, chunk);
                if (nw < chunk) {
                    swd_clear_errors();
                    uint32_t nw2 = swd_write_mem(addr + (offset + nw) * 4, buf, chunk - nw);
                    nw += nw2;
                }
                written_total += nw;
                if (nw < chunk) {
                    api_error_printf("ERROR: Write failed at 0x%08X (ACK=0x%X), wrote %u/%u words\r\n",
                                     addr + (offset + nw) * 4, swd_get_last_ack(),
                                     written_total, words);
                    had_error = true;
                    break;
                }
            }
            if (!had_error) {
                swd_clear_errors();
                uint32_t v0, v1;
                bool v_ok = true;
                if (swd_read_mem(addr, &v0, 1) > 0 && v0 != pattern) v_ok = false;
                if (words > 1 && swd_read_mem(addr + (words - 1) * 4, &v1, 1) > 0 && v1 != pattern) v_ok = false;
                if (v_ok)
                    uart_cli_printf("OK: Filled %u words (%u bytes) verified\r\n", written_total, written_total * 4);
                else
                    api_error_printf("ERROR: Fill verify failed (wrote %u words but readback mismatch)\r\n", written_total);
            }

        } else if (strcmp(parts->parts[1], "RDP") == 0) {
            // SWD RDP [SET <0|1>] — STM32-only (nRF uses APPROTECT)
            const stm32_target_info_t *info = swd_require_stm32("RDP");
            if (!info) goto api_response;

            if (parts->count >= 4 && strcmp(parts->parts[2], "SET") == 0) {
                uint8_t level = atoi(parts->parts[3]);
                if (level > 2) {
                    api_error("ERROR: RDP level must be 0, 1, or 2\r\n");
                    goto api_response;
                }
                if (level == 2) {
                    api_error("ERROR: RDP Level 2 is PERMANENT and irreversible. Refusing.\r\n");
                    goto api_response;
                }
                if (level == 0) {
                    // Require safe word "WIPE" to confirm mass erase
                    if (parts->count < 5 || strcmp(parts->parts[4], "WIPE") != 0) {
                        uart_cli_send("WARNING: Setting RDP to 0 triggers MASS ERASE of all flash!\r\n");
                        uart_cli_send("This will PERMANENTLY DESTROY all data on the target.\r\n");
                        uart_cli_send("To confirm, append WIPE: SWD RDP SET 0 WIPE\r\n");
                        goto api_response;
                    }
                }
                uart_cli_printf("Setting RDP to Level %u on %s...\r\n", level, info->name);
                if (swd_stm32_set_rdp(info, level)) {
                    uart_cli_printf("OK: RDP set to Level %u (power cycle target to apply)\r\n", level);
                } else {
                    api_error("ERROR: Failed to set RDP\r\n");
                }
            } else if (parts->count >= 3) {
                // User typed something like "SWD RDP 1" — suggest correct syntax
                uart_cli_send("ERROR: Unknown RDP subcommand. Did you mean:\r\n");
                uart_cli_send("  SWD RDP          - Read current RDP level\r\n");
                uart_cli_send("  SWD RDP SET <0|1> - Set RDP level\r\n");
            } else {
                int rdp = swd_stm32_read_rdp(info);
                if (rdp >= 0) {
                    uart_cli_printf("OK: RDP Level %d on %s\r\n", rdp, info->name);
                } else {
                    api_error("ERROR: Could not read RDP status\r\n");
                }
            }

        } else if (strcmp(parts->parts[1], "OPT") == 0) {
            // SWD OPT - read option bytes — STM32-only (nRF uses APPROTECT)
            const stm32_target_info_t *info = swd_require_stm32("OPT");
            if (!info) goto api_response;
            if (!swd_stm32_read_options(info)) {
                api_error("ERROR: Could not read option bytes\r\n");
            }

        } else if (strcmp(parts->parts[1], "FLASH") == 0) {
            // SWD FLASH <ERASE|TEST> — STM32-only (nRF: TARGET GLITCH ERASE)
            const stm32_target_info_t *info = swd_require_stm32("FLASH");
            if (!info) goto api_response;

            if (parts->count < 3) {
                api_error("ERROR: Usage: SWD FLASH ERASE <page>\r\n");
                goto api_response;
            }

            if (strcmp(parts->parts[2], "ERASE") == 0) {
                if (parts->count < 4) {
                    api_error("ERROR: Usage: SWD FLASH ERASE <page>\r\n");
                    goto api_response;
                }
                uint32_t page;
                if (!parse_u32(parts->parts[3], 0, &page)) {
                    api_error("ERROR: Invalid page number. Usage: SWD FLASH ERASE <page>\r\n");
                    goto api_response;
                }
                uart_cli_printf("Erasing page %u on %s...\r\n", page, info->name);
                if (swd_stm32_flash_erase_page(info, page)) {
                    uart_cli_printf("OK: Page %u erased\r\n", page);
                } else {
                    api_error("ERROR: Page erase failed\r\n");
                }
            } else {
                api_error("ERROR: Usage: SWD FLASH ERASE <page>\r\n");
            }

        } else if (strcmp(parts->parts[1], "RESET") == 0) {
            if (parts->count >= 3 && strcmp(parts->parts[2], "HOLD") == 0) {
                swd_nrst_assert();
                uart_cli_send("OK: nRST asserted (target held in reset)\r\n");
            } else if (parts->count >= 3 && strcmp(parts->parts[2], "RELEASE") == 0) {
                swd_nrst_release();
                uart_cli_send("OK: nRST released\r\n");
            } else {
                uint32_t ms = 100;
                if (parts->count >= 3) {
                    if (!parse_u32(parts->parts[2], 0, &ms)) {
                        api_error("ERROR: Invalid duration. Usage: SWD RESET [ms|HOLD|RELEASE]\r\n");
                        goto api_response;
                    }
                }
                if (ms < 1) ms = 1;
                if (ms > 10000) ms = 10000;
                swd_nrst_pulse(ms);
                uart_cli_printf("OK: nRST pulsed for %u ms\r\n", (unsigned)ms);
            }

        } else if (strcmp(parts->parts[1], "BPTEST") == 0) {
            // Test breakpoints on SRAM code: BKPT instruction, DWT PC-match,
            // and boot ROM equivalent timing with ADC shunt.
            // Strategy: normal connect + halt (not reset) so IWDG doesn't interfere.
            uart_cli_send("=== SWD Breakpoint Test ===\r\n");

            // Helper: connect, halt, freeze watchdogs
            uart_cli_send("[1] Connecting and halting...\r\n");
            if (!swd_connect()) {
                api_error("ERROR: SWD connect failed\r\n");
                goto api_response;
            }
            swd_clear_errors();
            if (!swd_halt()) {
                api_error("ERROR: Halt failed\r\n");
                goto api_response;
            }
            // Freeze watchdogs
            uint32_t dbg_cr;
            swd_read_mem(0xE0042004, &dbg_cr, 1);
            dbg_cr |= (1u << 8) | (1u << 9);
            swd_write_mem(0xE0042004, &dbg_cr, 1);

            uint32_t dhcsr;
            swd_read_mem(0xE000EDF0, &dhcsr, 1);
            uart_cli_printf("    DHCSR = 0x%08X\r\n", dhcsr);

            uint32_t pc_init;
            if (swd_read_core_reg(15, &pc_init))
                uart_cli_printf("    PC = 0x%08X\r\n", pc_init);

            uint32_t pc_check, func0;

            // ============================================================
            // Part 1: Software BKPT instruction test
            // ============================================================
            uart_cli_send("\r\n--- Part 1: Software BKPT instruction ---\r\n");
            {
                // Code at 0x20004000:
                //   mov r0, #0       ; 0x2000
                //   bkpt #0          ; 0xBE00  <- should halt here
                //   add r0, #1       ; 0x3001
                //   b .-4            ; 0xE7FC
                uint32_t bkpt_code[2] = { 0xBE002000, 0xE7FC3001 };
                swd_write_mem(0x20004000, bkpt_code, 2);

                // Verify
                uint32_t readback[2];
                swd_read_mem(0x20004000, readback, 2);
                uart_cli_printf("    Code: %08X %08X %s\r\n",
                               readback[0], readback[1],
                               (readback[0] == 0xBE002000) ? "OK" : "FAIL");

                // Set registers
                swd_write_core_reg(13, 0x20005000);  // SP
                swd_write_core_reg(15, 0x20004001);  // PC (Thumb)
                uint32_t xpsr;
                swd_read_core_reg(16, &xpsr);
                xpsr |= (1u << 24);  // T bit
                swd_write_core_reg(16, xpsr);

                // Enable debug halt on BKPT: C_DEBUGEN must be set (it already is)
                // DEMCR: TRCENA + no vector catch
                uint32_t demcr = (1u << 24);
                swd_write_mem(0xE000EDFC, &demcr, 1);

                // Resume
                swd_resume();
                sleep_ms(50);

                // Check halt
                swd_read_mem(0xE000EDF0, &dhcsr, 1);
                bool halted = (dhcsr & (1u << 17)) != 0;
                swd_read_core_reg(15, &pc_check);
                uart_cli_printf("    DHCSR=0x%08X PC=0x%08X\r\n", dhcsr, pc_check);

                if (halted && pc_check == 0x20004002) {
                    uart_cli_send("*** PASS: Software BKPT works ***\r\n");
                } else if (halted) {
                    uart_cli_printf("    Halted but PC=0x%08X (expected 0x20004002)\r\n", pc_check);
                } else {
                    uart_cli_send("    FAIL: Not halted\r\n");
                    swd_halt();
                }
            }

            // Re-halt for next test
            swd_halt();

            // ============================================================
            // Part 2: DWT PC-match test
            // ============================================================
            uart_cli_send("\r\n--- Part 2: DWT PC-match breakpoint ---\r\n");
            {
                // Code at 0x20004000:
                //   mov r0, #0       ; 0x2000
                //   add r0, #1       ; 0x3001  <- DWT breakpoint here (0x20004002)
                //   b .-2            ; 0xE7FD
                //   nop              ; 0xBF00
                uint32_t dwt_code[2] = { 0x30012000, 0xBF00E7FD };
                swd_write_mem(0x20004000, dwt_code, 2);

                swd_write_core_reg(13, 0x20005000);
                swd_write_core_reg(15, 0x20004001);
                uint32_t xpsr;
                swd_read_core_reg(16, &xpsr);
                xpsr |= (1u << 24);
                swd_write_core_reg(16, xpsr);

                // DWT PC-match
                uint32_t demcr = (1u << 24);
                swd_write_mem(0xE000EDFC, &demcr, 1);
                uint32_t bp_addr = 0x20004002;
                swd_write_mem(0xE0001020, &bp_addr, 1);  // COMP0
                uint32_t zero = 0;
                swd_write_mem(0xE0001024, &zero, 1);      // MASK0
                uint32_t dwt_func = 4;                     // PC match
                swd_write_mem(0xE0001028, &dwt_func, 1);  // FUNCTION0

                swd_resume();
                sleep_ms(50);

                swd_read_mem(0xE000EDF0, &dhcsr, 1);
                bool halted = (dhcsr & (1u << 17)) != 0;
                swd_read_core_reg(15, &pc_check);
                swd_read_mem(0xE0001028, &func0, 1);
                uart_cli_printf("    DHCSR=0x%08X PC=0x%08X FUNC0=0x%08X\r\n",
                               dhcsr, pc_check, func0);

                if (halted && pc_check == 0x20004002 && (func0 & (1u << 24))) {
                    uart_cli_send("*** PASS: DWT PC-match works (MATCHED=1) ***\r\n");
                } else {
                    uart_cli_printf("    FAIL: halted=%d MATCHED=%u\r\n",
                                   halted, (func0 >> 24) & 1);
                    swd_halt();
                }
            }

            // Re-halt for next test
            swd_halt();

            // ============================================================
            // Part 3: Boot ROM equivalent — RDP check code in SRAM
            // with DWT_CYCCNT timing + ADC shunt power trace
            //
            // Replicates boot ROM 0x1FFFF132..0x1FFFF13E:
            //   ldr r1, [pc, #N]   ; r1 = FLASH base (0x40022000)
            //   movs r0, #0        ; r0 = 0 (not protected)
            //   ldr r1, [r1, #28]  ; r1 = FLASH_OBR (0x4002201C)
            //   lsls r1, r1, #30   ; shift bit 1 into N flag
            //   bpl .+2            ; if N=0, skip
            //   movs r0, #1        ; r0 = 1 (protected)
            //   bkpt #0            ; halt here ← software breakpoint
            //   b .-14             ; loop back to start
            // ============================================================
            uart_cli_send("\r\n--- Part 3: Boot ROM RDP equivalent + timing ---\r\n");
            {
                // Enable DWT cycle counter
                uint32_t demcr = (1u << 24);
                swd_write_mem(0xE000EDFC, &demcr, 1);

                // Disable any DWT watchpoints from part 2
                uint32_t zero = 0;
                swd_write_mem(0xE0001028, &zero, 1);  // FUNCTION0=0 (disabled)

                // Zero DWT_CYCCNT and enable counter
                swd_write_mem(0xE0001004, &zero, 1);   // CYCCNT = 0
                uint32_t cyccnt_en = 1;
                swd_write_mem(0xE0001000, &cyccnt_en, 1);  // DWT_CTRL.CYCCNTENA

                // Write boot ROM RDP-check equivalent to SRAM at 0x20004000
                // Thumb-2 encoding, little-endian words:
                //
                // 0x20004000: ldr r1, [pc, #16]   ; 0x4908  → loads from 0x20004024
                // 0x20004002: movs r0, #0          ; 0x2000
                // 0x20004004: ldr r1, [r1, #28]    ; 0x69C9  (FLASH_OBR = base+0x1C)
                // 0x20004006: lsls r1, r1, #30     ; 0x0789
                // 0x20004008: bpl .+2               ; 0xD500
                // 0x2000400A: movs r0, #1           ; 0x2001
                // 0x2000400C: bkpt #0               ; 0xBE00  ← halt here
                // 0x2000400E: b 0x20004000          ; 0xE7F7
                //
                // Literal pool at 0x20004024:
                // 0x20004024: 0x40022000            ; FLASH register base
                //
                // Note: ldr r1, [pc, #16] at addr 0x20004000:
                //   PC-relative load: (PC & ~3) + 4 + 16 = 0x20004000 + 4 + 16 = 0x20004014
                //   Wait, that's wrong. Let me recalculate.
                //   For Thumb: effective PC = (addr + 4) & ~3 = 0x20004004 & ~3 = 0x20004004
                //   Offset = 16 → target = 0x20004004 + 16 = 0x20004014
                //   Hmm, let me just put literal right after code at aligned offset.
                //
                // Simpler: put literal at 0x20004010 (word-aligned, right after code)
                //   ldr r1, [pc, #8] at 0x20004000:
                //     effective PC = 0x20004004 (aligned)
                //     target = 0x20004004 + 8 = 0x2000400C — no, that's the bkpt
                //
                // Even simpler: use mov/movt to load 0x40022000 directly.
                //   movw r1, #0x2000     ; 0xF240 0x1000 → F240 1000
                //   movt r1, #0x4002     ; 0xF2C4 0x0102 → F2C4 0102  (imm16=0x4002)
                //   movs r0, #0          ; 0x2000
                //   ldr r1, [r1, #28]    ; 0x69C9
                //   lsls r1, r1, #30     ; 0x0789
                //   bpl .+2              ; 0xD500
                //   movs r0, #1          ; 0x2001
                //   bkpt #0              ; 0xBE00
                //   b start              ; 0xE7F5 (back to movw, 12 halfwords back)
                //   nop                  ; 0xBF00
                //
                // movw encoding: 0xF240 | (imm4<<16) | (i<<26), 0x(imm3<<12)|(rd<<8)|(imm8)
                // movw r1, #0x2000: imm16=0x2000 → imm4=0x2,i=0,imm3=0,imm8=0x00
                //   = F242 1000
                // movt r1, #0x4002: imm16=0x4002 → imm4=0x4,i=0,imm3=0,imm8=0x02
                //   = F2C4 0102
                //
                // Actually Thumb-2 movw/movt encoding is complex. Let me use a
                // simpler approach: put the constant in SRAM and use a PC-relative load.
                //
                // Better approach: just put code + literal pool contiguously.
                // At 0x20004000:
                //   0x00: movs r0, #0          ; 0x2000
                //   0x02: ldr  r1, [pc, #12]   ; 0x4903  → loads from (0x20004006 & ~3) + 12 = 0x20004010
                //   0x04: ldr  r1, [r1, #28]   ; 0x69C9
                //   0x06: lsls r1, r1, #30     ; 0x0789
                //   0x08: bpl  .+2              ; 0xD500
                //   0x0A: movs r0, #1           ; 0x2001
                //   0x0C: bkpt #0               ; 0xBE00
                //   0x0E: b    .-14             ; 0xE7F7 (back to 0x20004000)
                //   0x10: .word 0x40022000      ; literal pool
                //
                // Check: ldr r1, [pc, #12] at 0x20004002:
                //   effective PC = (0x20004002 + 4) & ~3 = 0x20004004
                //   target = 0x20004004 + 12 = 0x20004010  ✓

                uint32_t rdp_code[] = {
                    0x49032000,  // movs r0, #0; ldr r1, [pc, #12]
                    0x078969C9,  // ldr r1, [r1, #28]; lsls r1, r1, #30
                    0x2001D500,  // bpl .+2; movs r0, #1
                    0xE7F7BE00,  // bkpt #0; b .-14
                    0x40022000,  // literal: FLASH register base
                };
                swd_write_mem(0x20004000, rdp_code, 5);

                // Verify
                uint32_t readback[5];
                swd_read_mem(0x20004000, readback, 5);
                bool code_ok = true;
                for (int i = 0; i < 5; i++) {
                    if (readback[i] != rdp_code[i]) code_ok = false;
                }
                uart_cli_printf("    Code written: %s\r\n", code_ok ? "OK" : "FAIL");
                if (!code_ok) {
                    for (int i = 0; i < 5; i++)
                        uart_cli_printf("    [%d] w:0x%08X r:0x%08X\r\n",
                                       i, rdp_code[i], readback[i]);
                }

                // Set SP and PC
                swd_write_core_reg(13, 0x20005000);
                swd_write_core_reg(15, 0x20004001);  // Thumb
                uint32_t xpsr;
                swd_read_core_reg(16, &xpsr);
                xpsr |= (1u << 24);
                swd_write_core_reg(16, xpsr);

                // Zero cycle counter right before resume
                swd_write_mem(0xE0001004, &zero, 1);

                // Resume — BKPT instruction will halt the core
                uart_cli_send("    Resuming...\r\n");
                swd_resume();
                sleep_ms(50);

                // Check halt
                swd_read_mem(0xE000EDF0, &dhcsr, 1);
                bool halted = (dhcsr & (1u << 17)) != 0;

                if (!halted) {
                    swd_halt();
                    swd_read_mem(0xE000EDF0, &dhcsr, 1);
                }

                // Read results
                swd_read_core_reg(15, &pc_check);
                uint32_t r0_val, r1_val;
                swd_read_core_reg(0, &r0_val);
                swd_read_core_reg(1, &r1_val);
                uint32_t cyccnt;
                swd_read_mem(0xE0001004, &cyccnt, 1);

                uart_cli_printf("    DHCSR=0x%08X PC=0x%08X\r\n", dhcsr, pc_check);
                uart_cli_printf("    R0=%u (RDP: 0=off, 1=on) R1=0x%08X\r\n", r0_val, r1_val);
                uart_cli_printf("    DWT_CYCCNT=%lu cycles (%.2fms @ 8MHz)\r\n",
                               cyccnt, (float)cyccnt / 8000.0f);

                if (halted && pc_check == 0x2000400C) {
                    uart_cli_send("*** PASS: Boot ROM RDP equivalent halted at BKPT ***\r\n");
                } else {
                    uart_cli_printf("    Expected PC=0x2000400C, got 0x%08X\r\n", pc_check);
                }
            }

            uart_cli_send("\r\n=== BPTEST complete ===\r\n");

        } else {
            api_error("ERROR: Unknown SWD command\r\n");
        }

    } else if (strcmp(parts->parts[0], "JTAG") == 0) {
        // JTAG debug interface commands
        if (parts->count < 2) {
            uart_cli_send("ERROR: Usage: JTAG <RESET|IDCODE|SCAN|IR|DR|TEST|DPINIT|PROBE|CTRLSTAT|ABORT|DEVICEEN|APREAD|MEMREAD|MEMWRITE|MEMDUMP|DPRAW>\r\n");
            uart_cli_send("  JTAG RESET             - Reset TAP state machine\r\n");
            uart_cli_send("  JTAG IDCODE            - Read device IDCODE\r\n");
            uart_cli_send("  JTAG SCAN              - Scan chain for devices\r\n");
            uart_cli_send("  JTAG IR <value> [bits] - Shift IR (default 4 bits)\r\n");
            uart_cli_send("  JTAG DR <value> [bits] - Shift DR (default 32 bits)\r\n");
            uart_cli_send("  JTAG TEST              - Test pin connections and RTCK\r\n");
            uart_cli_send("  JTAG DPINIT            - ADIv6 JTAG-DP bring-up + debug power request\r\n");
            uart_cli_send("  JTAG CTRLSTAT          - Read DP CTRL/STAT (power/sticky status)\r\n");
            uart_cli_send("  JTAG ABORT             - Clear DP sticky error flags\r\n");
            uart_cli_send("  JTAG DEVICEEN [ap]     - Read MEM-AP CSW + DeviceEn (bit 6)\r\n");
            uart_cli_send("  JTAG APREAD <ap> <reg> - Read an AP register (ADIv6 full address)\r\n");
            uart_cli_send("  JTAG MEMREAD <addr> [ap] - Read a 32-bit word via MEM-AP\r\n");
            uart_cli_send("  JTAG MEMWRITE <addr> <val> [ap] - Write a 32-bit word via MEM-AP\r\n");
            uart_cli_send("  JTAG MEMDUMP <addr> <nwords> [ap] - Block-read memory via MEM-AP\r\n");
            uart_cli_send("  JTAG DPRAW             - Diagnostic: raw DPACC DPIDR scans (ack+data)\r\n");
            goto api_response;
        }

        // Reclaim GP15/17/18/19/20 before any JTAG op — SWD shares SWCLK/SWDIO/
        // nRST and leaves them high-Z after a disconnect, which otherwise reads a
        // dead TAP (IDCODE 0xFFFFFFFF) until a reboot.
        jtag_ensure_pins();

        if (strcmp(parts->parts[1], "RESET") == 0) {
            jtag_reset();
            uart_cli_send("OK: TAP reset to Test-Logic-Reset state\r\n");

        } else if (strcmp(parts->parts[1], "TEST") == 0) {
            // Debug: test JTAG connection
            uart_cli_send("JTAG pins: TRST=GP15, TCK=GP17, TMS=GP18, TDI=GP19, TDO=GP20, RTCK=GP21\r\n");
            uart_cli_printf("Adaptive clocking: %s\r\n",
                           jtag_rtck_available() ? "enabled" : "disabled");
            uart_cli_printf("Current pin states: TDO=%d RTCK=%d\r\n",
                           gpio_get(JTAG_TDO_PIN), gpio_get(JTAG_RTCK_PIN));

            // Use the actual jtag functions to test
            uart_cli_send("Testing IR shift (4 bits, sending IDCODE=0xE)...\r\n");
            uint32_t ir_out = jtag_ir_shift(0xE, 4);  // IDCODE instruction
            uart_cli_printf("IR out: 0x%X\r\n", ir_out);

            uart_cli_send("Testing DR shift (32 bits, sending 0)...\r\n");
            uint32_t dr_out = jtag_dr_shift(0, 32);
            uart_cli_printf("DR out: 0x%08X\r\n", dr_out);
            uart_cli_send("OK\r\n");

        } else if (strcmp(parts->parts[1], "IDCODE") == 0) {
            uint32_t idcode = jtag_read_idcode();
            if (idcode != 0 && idcode != 0xFFFFFFFF) {
                uart_cli_printf("OK: IDCODE = 0x%08X\r\n", idcode);
                // Decode IDCODE fields
                uint8_t version = (idcode >> 28) & 0xF;
                uint16_t part = (idcode >> 12) & 0xFFFF;
                uint16_t manuf = (idcode >> 1) & 0x7FF;
                uart_cli_printf("  Version: %u, Part: 0x%04X, Manufacturer: 0x%03X\r\n",
                               version, part, manuf);

                // Match against known ARM core / LPC family IDCODEs.
                // Specific LPC chip identification requires reading the Part ID
                // via the bootloader (TARGET BL GID) since LPC2xxx parts all share
                // the same ARM7TDMI-S core IDCODE.
                const char *core_desc = NULL;
                const char *family    = NULL;
                bool auto_lpc = false;
                switch (idcode) {
                    case 0x4F1F0F0F:
                        core_desc = "ARM7TDMI-S (rev 4)";
                        family    = "NXP LPC2xxx (LPC2138/2148/2378/2387/2388/2458/2468/2470/2478, etc.)";
                        auto_lpc  = true;
                        break;
                    case 0x07926F0F:
                        core_desc = "ARM7TDMI (rev 3)";
                        family    = "Older NXP LPC21xx / Atmel AT91SAM7";
                        break;
                    case 0x14900F0F:
                    case 0x15900F0F:
                        core_desc = "ARM968E-S";
                        family    = "NXP LPC2900 / LPC3xxx";
                        break;
                    case 0x4BA00477:
                        core_desc = "ARM Cortex-M3 (generic)";
                        family    = "LPC17xx / LPC13xx / STM32 / many vendors — use SWD IDCODE for chip detail";
                        break;
                    case 0x4BA02477:
                        core_desc = "ARM Cortex-M4";
                        family    = "LPC18xx / LPC43xx / STM32F3/F4 — use SWD IDCODE for chip detail";
                        break;
                    case 0x0BA00477:
                        core_desc = "ARM Cortex-M0 / M0+";
                        family    = "LPC8xx / LPC11xx — use SWD IDCODE for chip detail";
                        break;
                    case 0x4BA01477:
                        core_desc = "ARM Cortex-M7";
                        family    = "i.MX RT / LPC55xx — use SWD IDCODE for chip detail";
                        break;
                    case 0x4BA06477:
                        // TAP IDCODE part 0xBA06 (ARM) = a CoreSight SoC-600 /
                        // ADIv6 JTAG-DP. This names the debug access port, not the
                        // core — enumerate the core via the AP/ROM table.
                        core_desc = "ARM CoreSight ADIv6 JTAG-DP (DAP, part 0xBA06)";
                        family    = "SoC-600-class debug port, not a core ID — bring it up with "
                                    "JTAG DPINIT/PROBE, then read CPUID/ROM via JTAG MEMREAD.";
                        break;
                    default:
                        break;
                }
                if (core_desc) {
                    uart_cli_printf("  Core: %s\r\n", core_desc);
                    uart_cli_printf("  Family: %s\r\n", family);
                } else {
                    uart_cli_send("  Core: unknown IDCODE (not in built-in table)\r\n");
                }

                if (auto_lpc) {
                    target_set_type(TARGET_LPC);
                    uart_cli_send("  TARGET auto-set to LPC2xxx (ARM7, CRP@0x1FC)\r\n");
                    uart_cli_send("  Next: TARGET SYNC, then TARGET BL GID for specific part ID\r\n");
                }
                // Cortex-M IDCODEs (0x4BA00477 etc.) are shared by LPC17xx,
                // STM32, and many other vendors — can't be sure it's an LPC.
                // Hint at the LPC17 path for Cortex-M LPCs.
                if (idcode == 0x4BA00477u || idcode == 0x4BA02477u ||
                    idcode == 0x0BA00477u || idcode == 0x4BA01477u) {
                    uart_cli_send("  Hint: if this is a Cortex-M LPC, use TARGET LPC17 (CRP@0x2FC).\r\n");
                }
            } else {
                api_error_printf("ERROR: No IDCODE (got 0x%08X)\r\n", idcode);
            }

        } else if (strcmp(parts->parts[1], "SCAN") == 0) {
            uint32_t idcodes[8];
            uint8_t count = jtag_scan_chain(idcodes, 8);
            if (count > 0) {
                uart_cli_printf("OK: Found %u device(s):\r\n", count);
                for (uint8_t i = 0; i < count; i++) {
                    uart_cli_printf("  [%u] IDCODE = 0x%08X\r\n", i, idcodes[i]);
                }
            } else {
                api_error("ERROR: No devices found in JTAG chain\r\n");
            }

        } else if (strcmp(parts->parts[1], "IR") == 0) {
            if (parts->count < 3) {
                api_error("ERROR: Usage: JTAG IR <value> [bits]\r\n");
                goto api_response;
            }
            uint32_t value;
            if (!parse_u32(parts->parts[2], 0, &value)) {
                api_error("ERROR: Invalid value. Usage: JTAG IR <value> [bits]\r\n");
                goto api_response;
            }
            uint32_t bits_val = 4;  // Default for ARM7
            if (parts->count >= 4) {
                if (!parse_u32(parts->parts[3], 0, &bits_val)) {
                    api_error("ERROR: Invalid bits. Usage: JTAG IR <value> [bits]\r\n");
                    goto api_response;
                }
            }
            uint8_t bits = (bits_val > 32) ? 32 : (uint8_t)bits_val;

            uint32_t result = jtag_ir_shift(value, bits);
            uart_cli_printf("OK: IR shift: in=0x%X, out=0x%X (%u bits)\r\n", value, result, bits);

        } else if (strcmp(parts->parts[1], "DR") == 0) {
            if (parts->count < 3) {
                api_error("ERROR: Usage: JTAG DR <value> [bits]\r\n");
                goto api_response;
            }
            uint32_t value;
            if (!parse_u32(parts->parts[2], 0, &value)) {
                api_error("ERROR: Invalid value. Usage: JTAG DR <value> [bits]\r\n");
                goto api_response;
            }
            uint32_t bits_val = 32;  // Default
            if (parts->count >= 4) {
                if (!parse_u32(parts->parts[3], 0, &bits_val)) {
                    api_error("ERROR: Invalid bits. Usage: JTAG DR <value> [bits]\r\n");
                    goto api_response;
                }
            }
            uint8_t bits = (bits_val > 32) ? 32 : (uint8_t)bits_val;

            uint32_t result = jtag_dr_shift(value, bits);
            uart_cli_printf("OK: DR shift: in=0x%08X, out=0x%08X (%u bits)\r\n", value, result, bits);

        } else if (strcmp(parts->parts[1], "DPINIT") == 0) {
            // ADIv6 JTAG-DP bring-up: reset the TAP, read TAP IDCODE + DP IDR,
            // and request the debug power domains.
            uint32_t tapid = 0, dpidr = 0, cs = 0;
            if (!jtag_adiv6_dp_init(&tapid, &dpidr, &cs)) {
                if (tapid == 0 || tapid == 0xFFFFFFFF)
                    api_error_printf("ERROR: no TAP (IDCODE 0x%08X) - check wiring/power\r\n", tapid);
                else
                    api_error_printf("ERROR: TAP ok (0x%08X) but DP not responding (DP IDR 0x%08X)\r\n",
                                     tapid, dpidr);
                goto api_response;
            }
            uart_cli_printf("OK: TAP IDCODE = 0x%08X\r\n", tapid);
            uart_cli_printf("  DP IDR    = 0x%08X\r\n", dpidr);
            uart_cli_printf("  CTRL/STAT = 0x%08X %s\r\n", cs,
                            ((cs & 0xA0000000u) == 0xA0000000u) ? "(powered up)"
                                                               : "(POWER DOWN - AP reads will be ROM junk)");

        } else if (strcmp(parts->parts[1], "PROBE") == 0) {
            // Full auto: bring the DP up, find the root CoreSight ROM table via
            // the DP BASEPTR, then walk it and identify the components (incl. the
            // CPU debug block) — so the user doesn't hand-chain DPINIT/MEMREAD.
            uint32_t tapid = 0, dpidr = 0, cs = 0;
            if (!jtag_adiv6_dp_init(&tapid, &dpidr, &cs)) {
                api_error_printf("ERROR: DP init failed (TAP 0x%08X, DP IDR 0x%08X) - check wiring/power\r\n",
                                 tapid, dpidr);
                goto api_response;
            }
            uart_cli_printf("OK: DP TAP 0x%08X  IDR 0x%08X  CTRL/STAT 0x%08X %s\r\n",
                            tapid, dpidr, cs,
                            ((cs & 0xA0000000u) == 0xA0000000u) ? "(powered up)" : "(POWER DOWN)");
            // A power-up request or a stale transfer can leave a sticky error set,
            // which poisons every subsequent read — clear it before we walk.
            jtag_adiv6_clear_sticky();
            uint32_t dpidr1 = 0;
            jtag_adiv6_dpidr1(&dpidr1);
            uint64_t base = 0;
            bool valid = false;
            if (!jtag_adiv6_dp_baseptr(&base, &valid)) {
                api_error("ERROR: BASEPTR read failed (DP not answering) - try JTAG ABORT then PROBE\r\n");
                goto api_response;
            }
            jtag_adiv6_clear_sticky();   // BASEPTR1 may fault on a 32-bit DP
            uart_cli_printf("  DPIDR1 0x%08X (addr %u-bit)  BASEPTR 0x%08llX VALID=%d\r\n",
                            dpidr1, (unsigned)(dpidr1 & 0x7Fu),
                            (unsigned long long)base, valid ? 1 : 0);
            if (!valid || base == 0) {
                uart_cli_send("  No valid root ROM table — the debug subsystem is likely powered "
                              "down or held in reset.\r\n");
                uart_cli_send("  Next: hold the target in reset while connecting, or power its "
                              "application domain, then JTAG PROBE again.\r\n");
                goto api_response;
            }
            uart_cli_send("  Walking CoreSight ROM table:\r\n");
            int budget = 64;
            bool cpu = false;
            cs_walk(0, (uint32_t)base, 0, &budget, &cpu);
            if (!cpu)
                uart_cli_send("  (no CPU-debug component (DEVTYPE 0x15) reached — core subsystem off/held)\r\n");

        } else if (strcmp(parts->parts[1], "DEVICEEN") == 0) {
            // CSW bit 6 (DeviceEn) of a MEM-AP. Defaults to the default MEM-AP;
            // an optional arg overrides the AP base.
            uint32_t ap = ADIV6_AXI_AP;
            if (parts->count >= 3 && !parse_u32(parts->parts[2], 0, &ap)) {
                api_error("ERROR: Invalid AP base. Usage: JTAG DEVICEEN [ap_base]\r\n");
                goto api_response;
            }
            uint32_t csw = 0;
            int de = jtag_adiv6_deviceen(ap, &csw);
            if (de < 0) {
                api_error("ERROR: AP CSW read failed (run JTAG DPINIT first)\r\n");
                goto api_response;
            }
            uart_cli_printf("OK: DEVICEEN=%d CSW=0x%08X AP=0x%08X\r\n", de, csw, ap);

        } else if (strcmp(parts->parts[1], "APREAD") == 0) {
            if (parts->count < 4) {
                api_error("ERROR: Usage: JTAG APREAD <ap_base> <reg_offset>\r\n");
                goto api_response;
            }
            uint32_t ap, reg;
            if (!parse_u32(parts->parts[2], 0, &ap) || !parse_u32(parts->parts[3], 0, &reg)) {
                api_error("ERROR: Invalid args. Usage: JTAG APREAD <ap_base> <reg_offset>\r\n");
                goto api_response;
            }
            uint32_t val = 0;
            if (!jtag_adiv6_ap_read(ap, reg, &val)) {
                api_error("ERROR: AP read failed\r\n");
                goto api_response;
            }
            uart_cli_printf("OK: AP[0x%08X]+0x%X = 0x%08X\r\n", ap, reg, val);

        } else if (strcmp(parts->parts[1], "MEMREAD") == 0) {
            // Read one 32-bit word of target memory via the MEM-AP (TAR + DRW).
            if (parts->count < 3) {
                api_error("ERROR: Usage: JTAG MEMREAD <addr> [ap_base]\r\n");
                goto api_response;
            }
            uint32_t addr, ap = ADIV6_AXI_AP;
            if (!parse_u32(parts->parts[2], 0, &addr)) {
                api_error("ERROR: Invalid addr. Usage: JTAG MEMREAD <addr> [ap_base]\r\n");
                goto api_response;
            }
            if (parts->count >= 4 && !parse_u32(parts->parts[3], 0, &ap)) {
                api_error("ERROR: Invalid ap_base\r\n");
                goto api_response;
            }
            uint32_t val = 0;
            if (!jtag_adiv6_mem_read(ap, addr, &val)) {
                api_error("ERROR: mem read failed (DeviceEn=0, or the bus is wedged)\r\n");
                goto api_response;
            }
            uart_cli_printf("OK: [0x%08X] = 0x%08X\r\n", addr, val);

        } else if (strcmp(parts->parts[1], "CTRLSTAT") == 0) {
            // Read DP CTRL/STAT: power-domain acks (top nibble) and sticky flags.
            uint32_t cs = 0;
            if (!jtag_adiv6_ctrlstat(&cs)) {
                api_error("ERROR: CTRL/STAT read failed (run JTAG DPINIT first)\r\n");
                goto api_response;
            }
            uart_cli_printf("OK: CTRL/STAT = 0x%08X %s%s\r\n", cs,
                            ((cs & 0xA0000000u) == 0xA0000000u) ? "(powered up)"
                                                               : "(POWER DOWN)",
                            jtag_adiv6_ctrlstat_sticky(cs) ? " STICKY!" : "");

        } else if (strcmp(parts->parts[1], "DPRAW") == 0) {
            // Diagnostic: dump raw DPACC DPIDR-read scans (ACK + data).
            uint64_t raw[3] = {0, 0, 0};
            jtag_adiv6_dpraw(raw);
            for (int i = 0; i < 3; i++) {
                uint32_t ack = (uint32_t)(raw[i] & 0x7u);
                uint32_t data = (uint32_t)(raw[i] >> 3);
                uart_cli_printf("OK: scan%d raw=0x%09llX ack=%u data=0x%08X\r\n",
                                i, (unsigned long long)raw[i], ack, data);
            }

        } else if (strcmp(parts->parts[1], "ABORT") == 0) {
            // Clear the DP sticky error flags and re-read CTRL/STAT.
            bool clean = jtag_adiv6_clear_sticky();
            uint32_t cs = 0;
            jtag_adiv6_ctrlstat(&cs);
            uart_cli_printf("OK: ABORT done, CTRL/STAT = 0x%08X %s\r\n", cs,
                            clean ? "(clean)" : "(still sticky)");

        } else if (strcmp(parts->parts[1], "MEMWRITE") == 0) {
            // Write one 32-bit word of target memory via the MEM-AP (TAR + DRW).
            if (parts->count < 4) {
                api_error("ERROR: Usage: JTAG MEMWRITE <addr> <val> [ap_base]\r\n");
                goto api_response;
            }
            uint32_t addr, val, ap = ADIV6_AXI_AP;
            if (!parse_u32(parts->parts[2], 0, &addr) || !parse_u32(parts->parts[3], 0, &val)) {
                api_error("ERROR: Invalid args. Usage: JTAG MEMWRITE <addr> <val> [ap_base]\r\n");
                goto api_response;
            }
            if (parts->count >= 5 && !parse_u32(parts->parts[4], 0, &ap)) {
                api_error("ERROR: Invalid ap_base\r\n");
                goto api_response;
            }
            if (!jtag_adiv6_mem_write(ap, addr, val)) {
                api_error("ERROR: mem write failed (DeviceEn=0, or the bus is wedged)\r\n");
                goto api_response;
            }
            uart_cli_printf("OK: [0x%08X] <- 0x%08X\r\n", addr, val);

        } else if (strcmp(parts->parts[1], "MEMDUMP") == 0) {
            // Block-read memory via the MEM-AP with TAR auto-increment. Capped per
            // call to bound the USB output; chunk larger dumps on the host.
            if (parts->count < 4) {
                api_error("ERROR: Usage: JTAG MEMDUMP <addr> <nwords> [ap_base]\r\n");
                goto api_response;
            }
            uint32_t addr, nwords, ap = ADIV6_AXI_AP;
            if (!parse_u32(parts->parts[2], 0, &addr) || !parse_u32(parts->parts[3], 0, &nwords)) {
                api_error("ERROR: Invalid args. Usage: JTAG MEMDUMP <addr> <nwords> [ap_base]\r\n");
                goto api_response;
            }
            if (parts->count >= 5 && !parse_u32(parts->parts[4], 0, &ap)) {
                api_error("ERROR: Invalid ap_base\r\n");
                goto api_response;
            }
            if (nwords == 0 || nwords > 1024u) {
                api_error("ERROR: nwords must be 1..1024 per call\r\n");
                goto api_response;
            }
            static uint32_t dumpbuf[1024];
            uint32_t got = jtag_adiv6_mem_read_block(ap, addr, dumpbuf, nwords);
            uart_cli_printf("OK: DUMP 0x%08X %u/%u words\r\n", addr, got, nwords);
            for (uint32_t i = 0; i < got; i += 8u) {
                uart_cli_printf("%08X:", addr + i * 4u);
                for (uint32_t j = i; j < i + 8u && j < got; j++)
                    uart_cli_printf(" %08X", dumpbuf[j]);
                uart_cli_send("\r\n");
            }
            uart_cli_send("DUMP_END\r\n");

        } else {
            api_error("ERROR: Unknown JTAG command\r\n");
        }

    } else if (strcmp(parts->parts[0], "ERROR") == 0) {
        // Return last error message
        if (last_error[0] != '\0') {
            uart_cli_send(last_error);
            if (last_error[strlen(last_error)-1] != '\n') {
                uart_cli_send("\r\n");
            }
        } else {
            uart_cli_send("No error recorded\r\n");
        }

    } else if (strcmp(parts->parts[0], "ADC") == 0) {
        // One-shot read of the two ADC inputs. Channels use the official
        // RP2350 numbering, which starts at 0:
        //   ADC          → both channels
        //   ADC 0        → ADC0 / GP26 only  (target VDD monitor)
        //   ADC 1        → ADC1 / GP27 only  (shunt current monitor)
        //
        // NOTE: do NOT call adc_gpio_init() — on RP2350 it leaves the pin
        // in a state that latches HIGH and won't release until the next
        // gpio_init() or reboot. The ADC analog mux still samples the pin
        // correctly even without changing the pin function, since the
        // analog path is independent of the digital function.
        adc_init();

        int which = -1;  // -1 = both
        if (parts->count >= 2) {
            if (strcmp(parts->parts[1], "0") == 0) {
                which = 0;
            } else if (strcmp(parts->parts[1], "1") == 0) {
                which = 1;
            } else {
                api_error("ERROR: Usage: ADC [0|1]   (0=ADC0/GP26 power, 1=ADC1/GP27 shunt)\r\n");
                goto api_response;
            }
        }
        if (which == -1 || which == 0) {
            adc_select_input(0);
            uint16_t raw = adc_read();
            float v = raw * 3.3f / 4095.0f;
            uart_cli_printf("ADC0 (GP26, target VDD): raw=%u  voltage=%.3fV\r\n",
                            raw, v);
        }
        if (which == -1 || which == 1) {
            adc_select_input(1);
            uint16_t raw = adc_read();
            float v = raw * 3.3f / 4095.0f;
            uart_cli_printf("ADC1 (GP27, shunt):      raw=%u  voltage=%.3fV\r\n",
                            raw, v);
        }

    } else if (strcmp(parts->parts[0], "TRACE") == 0) {
        extern void trace_start(uint32_t samples, uint32_t pre_pct);
        extern void trace_stop(void);
        extern void trace_status(void);
        extern void trace_dump(void);

        if (parts->count < 2) {
            trace_status();
        } else if (strcmp(parts->parts[1], "RESET") == 0) {
            trace_stop();
        } else if (strcmp(parts->parts[1], "STATUS") == 0) {
            trace_status();
        } else if (strcmp(parts->parts[1], "DUMP") == 0) {
            trace_dump();
        } else if (strcmp(parts->parts[1], "RATE") == 0) {
            extern void trace_set_clkdiv(uint32_t div);
            if (parts->count >= 3) {
                uint32_t div = 0;
                parse_u32(parts->parts[2], 0, &div);
                trace_set_clkdiv(div);
                uart_cli_printf("OK: ADC clkdiv=%lu (~%.0f us/sample)\r\n", div, (div + 1) * 2.0f / 1000.0f * 1000.0f);
            } else {
                uart_cli_send("Usage: TRACE RATE <clkdiv> (0=2us, 50=100us, 500=1ms)\r\n");
            }
        } else if (strcmp(parts->parts[1], "ARM") == 0) {
            if (glitch_arm_trace()) {
                uart_cli_send("OK: Trace armed\r\n");
            } else {
                uart_cli_send("ERROR: Failed to arm trace\r\n");
            }
        } else {
            // TRACE [START] [samples] [pre%]
            uint32_t samp = 0, pre = 0;
            int i = 1;
            if (strcmp(parts->parts[i], "START") == 0) i++;
            if (i < parts->count) parse_u32(parts->parts[i++], 0, &samp);
            if (i < parts->count) parse_u32(parts->parts[i++], 0, &pre);
            trace_start(samp, pre);
        }

    } else if (strcmp(parts->parts[0], "PSU") == 0) {
        extern void psu_release(void);
        extern bool psu_is_active(void);
        extern bool psu_set_voltage_mv(uint32_t mv);
        extern bool psu_set_current_ma(uint32_t ma);
        extern bool psu_output(bool on);
        extern int  psu_id(char *buf, size_t buflen);
        extern int  psu_read_voltage(char *buf, size_t buflen);
        extern int  psu_read_current(char *buf, size_t buflen);
        extern int  psu_read_setpoint_voltage(char *buf, size_t buflen);
        extern int  psu_read_setpoint_current(char *buf, size_t buflen);
        extern bool psu_read_status(uint8_t *status_out);
        extern uint32_t psu_get_baud(void);
        extern bool psu_set_baud(uint32_t baud);

        if (parts->count < 2) {
            uart_cli_send("Usage: PSU <VOLT <mV>|CURR <mA>|ON|OFF|STATUS|ID|BAUD [rate]|RELEASE>\r\n");
            uart_cli_printf("  UART1 on GP%d/GP%d @ %lu 8N1 (TENMA 72-2540 / Korad); needs a MAX3232 on the DB9\r\n",
                            PSU_UART_TX_PIN, PSU_UART_RX_PIN, (unsigned long)psu_get_baud());
            uart_cli_printf("  Active: %s\r\n", psu_is_active() ? "yes (power group released)" : "no");
        } else if (strcmp(parts->parts[1], "VOLT") == 0) {
            if (parts->count < 3) { api_error("ERROR: Usage: PSU VOLT <millivolts>\r\n"); goto api_response; }
            uint32_t mv;
            if (!parse_u32(parts->parts[2], 10, &mv)) { api_error("ERROR: Invalid voltage (millivolts)\r\n"); goto api_response; }
            if (mv > 30000) { api_error("ERROR: Voltage out of range (0-30000 mV)\r\n"); goto api_response; }
            if (psu_set_voltage_mv(mv))
                uart_cli_printf("OK: PSU VSET %lu.%02lu V\r\n", (unsigned long)(mv/1000), (unsigned long)((mv%1000)/10));
        } else if (strcmp(parts->parts[1], "CURR") == 0) {
            if (parts->count < 3) { api_error("ERROR: Usage: PSU CURR <milliamps>\r\n"); goto api_response; }
            uint32_t ma;
            if (!parse_u32(parts->parts[2], 10, &ma)) { api_error("ERROR: Invalid current (milliamps)\r\n"); goto api_response; }
            if (ma > 5000) { api_error("ERROR: Current out of range (0-5000 mA)\r\n"); goto api_response; }
            if (psu_set_current_ma(ma))
                uart_cli_printf("OK: PSU ISET %lu.%03lu A\r\n", (unsigned long)(ma/1000), (unsigned long)(ma%1000));
        } else if (strcmp(parts->parts[1], "ON") == 0) {
            if (psu_output(true)) uart_cli_send("OK: PSU output ON\r\n");
        } else if (strcmp(parts->parts[1], "OFF") == 0) {
            if (psu_output(false)) uart_cli_send("OK: PSU output OFF\r\n");
        } else if (strcmp(parts->parts[1], "ID") == 0) {
            char buf[64];
            int n = psu_id(buf, sizeof(buf));
            if (n > 0) uart_cli_printf("PSU ID: %s\r\n", buf);
            else if (psu_is_active()) uart_cli_send("ERROR: no response from PSU (check wiring / MAX3232 / baud)\r\n");
        } else if (strcmp(parts->parts[1], "STATUS") == 0) {
            char vs[16], is[16], v[16], i[16]; uint8_t st = 0;
            // Set-points (what's PROGRAMMED) first, then what's being delivered.
            int nvs = psu_read_setpoint_voltage(vs, sizeof(vs));
            int nis = psu_read_setpoint_current(is, sizeof(is));
            int nv  = psu_read_voltage(v, sizeof(v));
            int ni  = psu_read_current(i, sizeof(i));
            bool sok = psu_read_status(&st);
            if (nvs <= 0 && nis <= 0 && nv <= 0 && ni <= 0 && !sok) {
                if (psu_is_active()) uart_cli_send("ERROR: no response from PSU (check wiring / MAX3232 / baud)\r\n");
            } else {
                uart_cli_printf("PSU set:  Vset: %s V  Iset: %s A\r\n", nvs > 0 ? vs : "?", nis > 0 ? is : "?");
                uart_cli_printf("PSU out:  Vout: %s  Iout: %s\r\n", nv > 0 ? v : "?", ni > 0 ? i : "?");
                if (sok) {
                    // STATUS byte, verified on a TENMA 72-2540 V5.9:
                    // bit0 = CH1 CV(1)/CC(0), bit4 = beep, bit5 = lock, bit6 = output on
                    bool out_on = st & 0x40;
                    uart_cli_printf("PSU output: %s  mode: %s  beep: %s%s  (STATUS 0x%02X)\r\n",
                                    out_on ? "ON" : "OFF",
                                    out_on ? ((st & 0x01) ? "CV" : "CC") : "-",
                                    (st & 0x10) ? "on" : "off",
                                    (st & 0x20) ? "  [LOCKED]" : "",
                                    st);
                }
            }
        } else if (strcmp(parts->parts[1], "BAUD") == 0) {
            if (parts->count < 3) {
                uart_cli_printf("PSU baud: %lu 8N1\r\n", (unsigned long)psu_get_baud());
            } else {
                uint32_t baud;
                if (!parse_u32(parts->parts[2], 10, &baud)) {
                    api_error("ERROR: Invalid baud rate\r\n"); goto api_response;
                }
                if (!psu_set_baud(baud)) {
                    api_error("ERROR: Baud out of range (1200-921600)\r\n"); goto api_response;
                }
                uart_cli_printf("OK: PSU baud = %lu%s\r\n", (unsigned long)baud,
                                psu_is_active() ? " (applied to live UART)" : " (applied on next PSU command)");
            }
        } else if (strcmp(parts->parts[1], "RELEASE") == 0) {
            psu_release();
        }

    } else {
        api_error_printf("ERROR: Unknown command '%s' (use HELP)\r\n", parts->parts[0]);
    }

api_response:
    // Send API mode response
    if (api_mode) {
        if (command_failed) {
            uart_cli_send("!");
        } else {
            uart_cli_send("+");
        }
    }
}

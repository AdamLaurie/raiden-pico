#ifndef TARGET_UART_H
#define TARGET_UART_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"

// Initialize target subsystem with defaults
void target_init(void);

// Set target type
void target_set_type(target_type_t type);

// Get target type
target_type_t target_get_type(void);

// Enter bootloader mode with optional baud rate and crystal speed
bool target_enter_bootloader(uint32_t baud, uint32_t crystal_khz);

// Initialize target UART (low-level)
void target_uart_init(uint8_t tx_pin, uint8_t rx_pin, uint32_t baud);

// Send single byte to target
void target_uart_send_byte(uint8_t byte);

// Send ASCII string to target (appends \r automatically)
void target_uart_send_string(const char *str);

// Send hex string to target (appends \r automatically)
void target_uart_send_hex(const char *hex_str);

// Process incoming data (call from main loop)
void target_uart_process(void);

// Get response count
uint16_t target_uart_get_response_count(void);

// Get response data
const char* target_uart_get_response(void);

// Clear response buffer
void target_uart_clear_response(void);

// Print response as hex
void target_uart_print_response_hex(void);

// Configure target reset
void target_reset_config(uint8_t pin, uint32_t period_ms, bool active_high);

// Execute target reset (pulses the STORED config: pin/period/polarity/idle)
void target_reset_execute(void);

// Stored reset-config accessors (so a partial 'TARGET RESET <opt>' updates only
// the named field and a bare 'TARGET RESET' pulses without reconfiguring).
uint8_t  target_reset_get_pin(void);
uint32_t target_reset_get_period_ms(void);
bool     target_reset_get_active_high(void);
bool     target_reset_get_idle_hold(void);

// Check if initialized
bool target_is_initialized(void);

// Check if bootloader is synced
bool target_is_bl_synced(void);

// Debug mode control
void target_set_debug(bool enable);
bool target_get_debug(void);

// Transparent bridge timeout control (milliseconds)
void target_set_timeout(uint32_t timeout_ms);
uint32_t target_get_timeout(void);

// Interactive console: settable line params + persistent terminal bridge.
// TERM forwards host<->target raw until Ctrl-] (0x1D) is pressed on the host.
uint32_t target_uart_get_console_baud(void);
bool target_uart_set_console_baud(uint32_t baud);        // 300..3000000
const char *target_uart_get_console_format(void);        // e.g. "8N1"
bool target_uart_set_console_format(const char *spec);   // "8N1","8E1","7O2",...
// send_autobaud: emit a 0x7F autobaud sync byte on entry (STM32/AN3155) so an
// autobaud target locks to the current console baud.
void target_uart_terminal(bool send_autobaud);

// Target power control. `silent` = bare GPIO toggle only, with NO USB CLI print
// and no PSU routing: for glitch timing-critical paths where uart_cli_send()'s
// printf()+fflush() on USB CDC would block for tens of us and add jitter between
// power-on and the shot. Silent is mode-aware (drives power_active_mask): GP10
// only in EXTERNAL, GP10/11/12 in INTERNAL, and a no-op while the PSU holds
// GP10/11 (PSU power is UART-paced and far too slow to glitch anyway).
void target_power_on(bool silent);
void target_power_off(bool silent);
void target_power_cycle(uint32_t time_ms);
bool target_power_get_state(void);
void target_power_ensure_on(void);  // silent power-on for connect/sync choke points

// GPIO mask the power group actually drives (GP10 in EXTERNAL, GP10/11/12 ganged in
// INTERNAL). Exposed for the nRF GP10 supply-collapse glitch, which pulls this mask
// LOW mid-boot to dip VDD (the pins ARE the supply) then restores it HIGH.
uint32_t target_power_active_mask(void);

// Power mode (GP10/11/12 group: INTERNAL source vs EXTERNAL supply + crowbar gate)
void target_set_power_mode(power_mode_t mode);
power_mode_t target_get_power_mode(void);
void target_set_crowbar_polarity(bool active_high);
bool target_crowbar_gate_active_high(void);
void target_crowbar_gate_idle(void);  // drive GP11 to safe de-asserted idle (GPIO)
// Crowbar bench flag: operator declares a FET on GP12 (TARGET CROWBAR). Session-only.
bool target_crowbar_flagged(void);
psu_source_t target_crowbar_psu_source(void);
void target_set_crowbar_flag(bool on, bool active_high, psu_source_t src);
void target_power_sweep(void);
void target_power_glitch(float voltage, uint32_t count);
// LPC CRP-bypass via ADC-controlled VDD glitch. Reads glitch config VMIN
// (depth, mV) and WIDTH (min-dwell, cycles → us). Each attempt: drop power
// to VMIN, dwell, restore, re-sync ISP, send R 0 4, classify response.
// Prints "[LPC GLITCH] vmin=...V bor=Y/N dur=...us isp=normal|bypass|effect|sync_fail"
// per attempt so a host sweep can parse per-shot results.
void target_power_lpc_glitch(uint32_t count);
void target_power_payload(float voltage, uint32_t max_attempts);
void target_power_bypass(uint32_t max_attempts, uint32_t dump_bytes, uint32_t glitch_mv);
void target_power_halt(uint32_t dump_bytes);
void target_power_cleanwake(void);
void target_power_shadowchar(uint32_t iterations);
// RDP1 ROM-FPB probe (no glitching): FPB-remap the boot ROM's software RDP check
// (0x1FFF0B94 -> bx lr) while the genuine bootloader runs, then exercise gated
// I2C bootloader commands. Answers whether FPB can patch system-memory fetches.
void target_power_romfpb(void);
void target_power_romfpb_control(void);  // control: same flow, no FPB patch
void target_power_romgadget(void);  // SRAM stage2 -> ROM read-loop gadget -> SWD recovery
void target_power_romgadget_variant(uint32_t variant);  // run specific variant (0-4)
void target_power_romgadget_addr(uint32_t addr);        // fetch-probe at specific ROM addr
void target_power_i2cgate(uint32_t attempts, uint32_t vmin_mv);   // glitch the boot-ROM RDP check during I2C command stretch
void target_power_i2cprobe(uint32_t samples, uint32_t delay_us);  // SWD-halt mid-stretch, read PC (window mapping)
void target_power_i2cpulse(uint32_t attempts, uint32_t pause_lo, uint32_t pause_hi,
                           uint32_t pause_step, uint32_t width_cycles);  // PIO ns-resolution pulse sweep
void target_power_literal(void);
void target_power_regdump(void);
void target_power_glitch_regdump(uint32_t max_attempts);
void target_power_resettest(void);

// Ensure UART1 is routed to the target pins (GP4/5), re-claiming it from GRBL
// (GP8/9) if GRBL currently owns it. Called by the target TX/bootloader paths so
// a TARGET SEND / BL command after a GRBL command auto-switches instead of
// bleeding onto the GRBL controller.
void target_uart_ensure_active(void);

// Bring UART1 up for AN3155 bootloader traffic that the CLI drives byte-by-byte
// (TARGET SEND), i.e. the path that does not go through TARGET SYNC: claims
// UART1, takes RX away from the trigger IRQ for the blocking bridge, and (when
// `settle`) inserts the idle-high gap + FIFO flush the autobauding STM32 ROM needs
// before the first sync byte.
void target_uart_prepare_bootloader(bool settle);

// STM32 USART bootloader commands (AN3155)
void stm32_bl_get(void);
void stm32_bl_get_version(void);
void stm32_bl_gid(void);
void stm32_bl_read(uint32_t addr, uint32_t count);
void stm32_bl_write(uint32_t addr, const uint8_t *data, uint32_t len);
void stm32_bl_go(uint32_t addr);
void stm32_bl_erase(int page, bool mass_erase);
void stm32_bl_readout_unprotect(void);
void stm32_bl_readout_protect(void);

// Breakpoint timing measurement via DWT cycle counter + ADC shunt current
// name_or_addr: breakpoint name or "0xADDR", NULL to list breakpoints
// samples: number of ADC samples (0 = default 4096)
// bootloader_mode: true = BOOT0=1 (bootloader), false = BOOT0=0 (flash)
void target_power_timing(const char *name_or_addr, uint32_t samples, bool bootloader_mode);

#endif // TARGET_UART_H

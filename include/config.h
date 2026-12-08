#ifndef CONFIG_H
#define CONFIG_H

#include <stdint.h>
#include <stdbool.h>

// UART Configuration
// Note: CLI uses USB CDC (no GPIO pins required)

#define CHIPSHOT_UART_ID uart0
#define CHIPSHOT_UART_TX_PIN 0
#define CHIPSHOT_UART_RX_PIN 1
#define CHIPSHOT_UART_BAUD 115200

// Reserved GPIO Pins
// GP0/GP1 used for ChipSHOUTER UART0
// GP4/GP5 used for Target UART1
// GP8/GP9 used for Grbl UART1 (alternate)
// GP10/GP11 used for external PSU UART1 (alternate, RP2350 funcsel 0x0b) —
//   mutually exclusive with GP10/11 of the target power group (see psu.h). The
//   EXTERNAL-mode crowbar gate (GP12) is outside that pair, so it coexists.
//   Requires an RS-232 level shifter (e.g. MAX3232) between the PSU DB9 and
//   these 3.3V TTL pins.
#define PSU_UART_ID      uart1
#define PSU_UART_TX_PIN  10    // GP10 -> PSU RX (via MAX3232)
#define PSU_UART_RX_PIN  11    // GP11 <- PSU TX (via MAX3232)
#define PSU_UART_BAUD    9600  // TENMA 72-2540 / Multicomp Pro (8N1); runtime-tunable via PSU BAUD
#define PIN_GLITCH_OUT 2       // Glitch pulse output (normal)
#define PIN_GLITCH_OUT_INV 7   // Glitch pulse output (inverted)
#define PIN_CLOCK 6            // Clock generator output
#define PIN_BOOT0 13           // STM32 BOOT0 control
#define PIN_BOOT1 14           // STM32 BOOT1 control
#define PIN_ARMED 16           // ARMED status (CPU-controlled, HIGH when armed)
#define PIN_GLITCH_FIRED 22    // GLITCH_FIRED signal (PIO0 pulses when glitch fires)

// Power group GP10/11/12 is mode-multiplexed (see power_mode_t):
//   INTERNAL: GP10/11/12 are the ganged target power source/sink (POWER_MASK).
//   EXTERNAL: GP10 = supply ON/OFF, GP11 = reserved spare, GP12 = crowbar gate.
// The gate is on GP12 (not GP11) so it stays usable while the PSU UART holds GP10/11.
#define PIN_CROWBAR_GATE 12    // GP12 — crowbar MOSFET gate in EXTERNAL power mode (= POWER_PIN3)

// Target power mode: how the GP10/11/12 group is driven (mutually exclusive by physics)
typedef enum {
    POWER_MODE_INTERNAL = 0,   // GP10/11/12 ganged as the target power source (default)
    POWER_MODE_EXTERNAL        // GP10 supply enable, GP11 spare, GP12 crowbar gate
} power_mode_t;

// Who drives the external supply on a crowbar bench (declared via TARGET CROWBAR).
// Lets the firmware know whether it controls the rail (so TARGET POWER / the
// SYNC/CONNECT auto-power-on mean something) or must keep hands off a rail the
// host controls over USB.
typedef enum {
    PSU_SRC_LOCAL = 0,   // Pico-driven PSU over UART1 (GP10/11 + MAX3232) — combo mode
    PSU_SRC_EXTERNAL     // host/USB-driven (or a bare bench supply) — Pico does not control it
} psu_source_t;

// Trigger Types
typedef enum {
    TRIGGER_NONE = 0,
    TRIGGER_GPIO,
    TRIGGER_UART,
    TRIGGER_I2C
} trigger_type_t;

// I2C trigger anchor: which point of the bit-banged bootloader command frame
// fires the glitch. The CPU raises IRQ0 from the matching hook phase in
// i2c_bootloader.c; the standard pulse_generator then runs GP2/GP7. PAUSE
// provides the fine offset within the chosen anchor's window.
typedef enum {
    I2C_ANCHOR_CMD_ACK = 0,   // CMD-byte ACK-slot, pre-SCL-rise (t=0, default)
    I2C_ANCHOR_CMD_POSTACK,   // post-CMD-ACK, SCL held high (sampling phase)
    I2C_ANCHOR_CHECKSUM_ACK,  // ~CMD (checksum) byte ACK-slot (one byte later)
    I2C_ANCHOR_STOP           // inline right after STOP (post-command window)
} i2c_anchor_t;

// Edge Types
typedef enum {
    EDGE_RISING = 0,
    EDGE_FALLING
} edge_type_t;

// Target Types
typedef enum {
    TARGET_NONE = 0,
    TARGET_LPC,         // LPC2xxx (ARM7TDMI-S) — CRP word at 0x000001FC
    TARGET_LPC_CM,      // LPC Cortex-M family (LPC17xx/11xx/12xx/13xx/18xx/43xx/54xxx) — CRP word at 0x000002FC
    TARGET_STM32F1,     // STM32F103 etc (Cortex-M3)
    TARGET_STM32F3,     // STM32F334 etc (Cortex-M4)
    TARGET_STM32F4,     // STM32F401/F429 etc (Cortex-M4)
    TARGET_STM32L4,     // STM32L451/L452 etc (Cortex-M4)
    TARGET_NRF52840,    // Nordic nRF52840 (Cortex-M4F) — APPROTECT debug-unlock glitch target
} target_type_t;

// Helper to check if any STM32 family is selected
static inline bool target_is_stm32(target_type_t t) {
    return t >= TARGET_STM32F1 && t <= TARGET_STM32L4;
}

// Helper to check if any LPC family is selected
static inline bool target_is_lpc(target_type_t t) {
    return t == TARGET_LPC || t == TARGET_LPC_CM;
}

// Helper to check if an nRF target is selected
static inline bool target_is_nrf(target_type_t t) {
    return t == TARGET_NRF52840;
}

// STM32 flash controller register map (varies by family)
typedef struct {
    const char *name;           // e.g. "STM32L4"
    uint32_t flash_base;        // Flash controller base
    uint32_t flash_keyr;        // Flash key register
    uint32_t flash_optkeyr;     // Option key register
    uint32_t flash_sr;          // Status register
    uint32_t flash_cr;          // Control register
    uint32_t flash_optr;        // Option register (shadow)
    uint32_t opt_base;          // Raw option byte base in flash
    uint32_t flash_key1;        // Flash unlock key 1
    uint32_t flash_key2;        // Flash unlock key 2
    uint32_t opt_key1;          // Option byte unlock key 1
    uint32_t opt_key2;          // Option byte unlock key 2
    uint8_t  rdp_level0;        // RDP value for Level 0
    uint8_t  rdp_level1;        // RDP value for Level 1
    uint8_t  rdp_level2;        // RDP value for Level 2 (permanent)
    uint32_t flash_size;        // Flash size in bytes
    uint32_t page_size;         // Flash page/sector size
    uint32_t sram_base;         // SRAM base address
    uint32_t sram_size;         // SRAM size in bytes
    uint32_t bootrom_base;      // System bootloader ROM base
    uint32_t bootrom_size;      // Bootloader ROM size
} stm32_target_info_t;

// Get target info for the currently selected STM32 family
const stm32_target_info_t *stm32_get_target_info(target_type_t type);

// DEV_ID (DBGMCU_IDCODE[11:0]) identification — one central table so every call
// site (SWD ID printout, SWD auto-detect, bootloader auto-detect) stays in sync.
const char   *stm32_chip_name_from_dev_id(uint16_t dev_id);   // part name, "Unknown" if unrecognised
target_type_t stm32_family_from_dev_id(uint16_t dev_id);      // driveable family, TARGET_NONE if unported

// System State Flags
typedef struct {
    bool armed;
    bool running;
    bool triggered;
    bool finished;
    bool error;
} system_flags_t;

// Glitch Configuration
typedef struct {
    uint32_t pause_cycles;    // Pause in system clock cycles (150MHz = 6.67ns per cycle)
    uint32_t width_cycles;    // Width in system clock cycles
    uint32_t gap_cycles;      // Gap in system clock cycles
    uint32_t vmin_mv;         // ADC-gated glitch depth threshold (millivolts; 0 = WIDTH-only PIO pulse, !=0 = CPU-side ADC-polling glitch with WIDTH as minimum dwell)
    uint32_t count;
    trigger_type_t trigger;
    uint8_t trigger_pin;
    edge_type_t trigger_edge;
    uint8_t trigger_byte;
    uint8_t trigger_uart_pin;  // GPIO pin for UART trigger snooping (GP4=TX, GP5=RX)
    uint8_t trigger_i2c_cmd;      // I2C trigger: command-byte filter (0 = fire on any command)
    i2c_anchor_t trigger_i2c_anchor; // I2C trigger: frame anchor (default I2C_ANCHOR_CMD_ACK)
    // Output pins are hardwired: PIN_GLITCH_OUT (GP2) and PIN_GLITCH_OUT_INV (GP7)
} glitch_config_t;

// Target UART Configuration
typedef struct {
    uint8_t tx_pin;
    uint8_t rx_pin;
    uint32_t baudrate;
    bool initialized;
} target_uart_config_t;

// Target Reset Configuration
typedef struct {
    uint8_t pin;
    uint32_t period_ms;
    bool active_high;
    bool configured;
} target_reset_config_t;

// Target Power Configuration
typedef struct {
    uint8_t pin;
    uint32_t cycle_time_ms;
    bool configured;
} target_power_config_t;

// Clock Generator Configuration
typedef struct {
    uint8_t pin;
    uint32_t frequency;
    bool enabled;
} clock_config_t;

#endif // CONFIG_H

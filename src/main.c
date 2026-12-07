#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "uart_cli.h"
#include "command_parser.h"
#include "glitch.h"
#include "config.h"
#include "board_config.h"
#include "command_parser.h"
#include <stdio.h>

// Forward declarations for UART modules
extern void chipshot_uart_init(void);
extern void chipshot_uart_process(void);
extern void target_uart_process(void);
extern void target_init(void);

// Board-aware status LED.
// On the base Pico 2 (and XXL) the SDK board header defines PICO_DEFAULT_LED_PIN
// (GP25 on Pico 2) and we drive it directly. On the Pico 2 W the onboard LED
// hangs off the CYW43 wireless chip, so PICO_DEFAULT_LED_PIN is undefined there;
// we no-op instead of driving GP25, which on the W is the CYW43 SPI chip-select
// (WL_CS). This keeps the LED working on Pico 2 / XXL without pulling in the
// wireless stack, and avoids a pin conflict on the Pico 2 W.
#ifdef PICO_DEFAULT_LED_PIN
static inline void status_led_init(void) {
    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
    gpio_put(PICO_DEFAULT_LED_PIN, 1);  // Turn on LED
}
static inline void status_led_set(bool on) { gpio_put(PICO_DEFAULT_LED_PIN, on); }
#else
static inline void status_led_init(void) { }        // Pico 2 W: LED is on CYW43, no GPIO
static inline void status_led_set(bool on) { (void)on; }
#endif

int main() {
    // Load persistent settings FIRST — before USB comes up. The USB product
    // string (iProduct) is built from the stored alias during stdio_init_all(),
    // and glitch_init()/target_init() below seed their state from this store.
    board_config_init();

    // Initialize standard I/O
    stdio_init_all();

    // Small delay for USB serial to stabilize
    sleep_ms(2000);

    // Initialize LED (board-aware; no-op on Pico 2 W)
    status_led_init();

    // Initialize subsystems (quiet — the compact banner below is the only output)
    command_parser_init();
    uart_cli_init();
    glitch_init();
    chipshot_uart_init();
    target_init();

    // Seed the live glitch + crowbar state from the persistent store. glitch_init()
    // and target_init() above installed hard-coded defaults; this overrides them
    // with any saved CONFIG (a fresh board's store == those defaults, so no-op).
    command_parser_apply_saved_config();

    // Blink LED to indicate ready
    for (int i = 0; i < 3; i++) {
        status_led_set(false);
        sleep_ms(100);
        status_led_set(true);
        sleep_ms(100);
    }

    // Compact boot banner: version + a reduced status (which board is this, and
    // the current glitch config). Keeps multi-bench sessions legible.
    {
        const char *serial = board_config_serial();
        const char *alias = board_config_alias();
        glitch_config_t *gc = glitch_get_config();
        printf("\n%s\n", command_parser_version());
        if (alias[0]) {
            // /dev/<alias> is the udev symlink the host rule creates from the
            // alias (the USB product string) — so a named board prints where it
            // appears on the host, not just its hex serial.
            printf("Board:  %s  [%s]  /dev/%s\n", alias, serial, alias);
        } else {
            printf("Board:  (unnamed)  [%s]\n", serial);
        }
        printf("Glitch: PAUSE=%u WIDTH=%u GAP=%u COUNT=%u VMIN=%umV\n",
               gc->pause_cycles, gc->width_cycles, gc->gap_cycles, gc->count, gc->vmin_mv);
        printf("Ready - type HELP\n\n");
        printf("> ");
        fflush(stdout);
    }

    // Main loop
    while (true) {
        // Process UART CLI
        uart_cli_process();

        // Check if command is ready
        if (uart_cli_command_ready()) {
            const char *cmd = uart_cli_get_command();

            // Parse command
            cmd_parts_t parts;
            if (command_parser_parse(cmd, &parts)) {
                // Execute command
                command_parser_execute(&parts);
            }

            // Clear command buffer
            uart_cli_clear_command();
        }

        // Process ChipShouter UART
        chipshot_uart_process();

        // Process Target UART
        target_uart_process();

        // Update glitch flags
        glitch_update_flags();

        // Small delay to prevent busy waiting
        sleep_us(100);
    }

    return 0;
}

/*
 * STM32F4 (F411 Black Pill) — STAGE-2 LAUNCH DIAGNOSTIC payload
 *
 * Purpose: answer — how far does the bypass get (RDP0 vs RDP1)? Observable with
 * NO debugger (SWD would re-latch the debug domain the brownout detached):
 *   stage 1 drives PC13 (blue LED) SOLID as its liveness marker;
 *   stage 2 blinks PC13 at ~4 Hz forever.
 * So the LED alone reports the state: dark = neither ran, SOLID = stage 1 only,
 * BLINKING = the FPB reset-vector redirect landed in stage 2. No UART, no flash
 * read, no FPB reader trick.
 *
 * Same launch contract as rdp_bypass.S, so target_power_bypass() drives it
 * unchanged: upload to 0x20000000, SRAM-boot into the NOP sled -> stage 1
 * configures the FPB -> BOOT0=0 + POR -> FPB remaps the reset vector into
 * stage 2.
 *
 * Load base 0x20000000, SP 0x20005000 (matches the host descriptor load_base).
 * Assemble:
 *   arm-none-eabi-gcc -mcpu=cortex-m4 -mthumb -nostartfiles \
 *       -Wl,--section-start=.text=0x20000000 -o blink.elf rdp_bypass_blink.S
 *   arm-none-eabi-objcopy -O binary blink.elf blink.bin
 */
.syntax unified
.thumb
.cpu cortex-m4

.section .text

/* ========== Vector table (loaded at 0x20000000) ========== */
.word 0x20005000          /* Initial SP (top of 20KB) */
.word nop_sled + 1        /* Reset vector -> NOP sled */

/* NOP sled: covers the SRAM-boot entry. 0x20000020 / 0x20000038 fall inside the
 * sled and are overwritten by stage 1 with the FPB remap slots. */
nop_sled:
.rept 252
    nop
.endr

/* ========== STAGE 1: configure FPB (runs from SRAM boot) ========== */
stage1_start:
    /* Liveness marker 0xB1B1B1B1 -> 0x2000FF00 (host pre-clears + reads over SWD
     * to tell "stage1 ran" from "stage1 never ran"; SRAM survives the warm POR). */
    ldr r0, =0xB1B1B1B1
    ldr r1, =0x2000FF00
    str r0, [r1]

    /* Write stage 2 thumb address into BOTH remap slots:
     *   COMP0 slot = REMAP base 0x20000020 + 0*4 = 0x20000020
     *   COMP6 slot = REMAP base 0x20000020 + 6*4 = 0x20000038
     * The M4 fetches the reset vector as a DCode *data* access, which only the
     * literal comparators (COMP6/COMP7) match — the instruction comparator COMP0
     * alone does NOT catch it, so COMP6 is what actually fires the redirect. */
    ldr r0, =stage2_start + 1
    ldr r1, =0x20000020
    str r0, [r1]
    ldr r1, =0x20000038
    str r0, [r1]

    ldr r0, =0xE0002000    /* FPB base */
    movs r1, #3            /* FP_CTRL: ENABLE + KEY */
    str r1, [r0, #0]
    movs r1, #0x20         /* FP_REMAP: remap base 0x20000020 */
    str r1, [r0, #4]
    movs r1, #0x05         /* FP_COMP0: ENABLE + match reset vector @0x04 */
    str r1, [r0, #8]
    movs r1, #0            /* FP_COMP1: DISABLED (no flash-reader trick) */
    str r1, [r0, #0x0C]
    movs r1, #0x05         /* FP_COMP6: ENABLE + match reset vector @0x04 (literal) */
    str r1, [r0, #0x20]

    /* Stage-1 liveness LED: drive PC13 (blue) SOLID low as the visible "stage 1
     * ran" marker. This is in-band (no debugger): an SWD read re-latches the debug
     * domain the brownout detached and would invalidate the RDP1 test, so the LED
     * is the ONLY safe stage-1 signal. Stage 2 later overrides it with a blink:
     *   dark = neither ran, SOLID = stage 1 only, BLINKING = stage 2 reached. */
    ldr r0, =0x40023830    /* RCC_AHB1ENR */
    ldr r1, [r0]
    orr r1, r1, #0x4       /* GPIOCEN */
    str r1, [r0]
    ldr r0, =0x40020800    /* GPIOC_MODER */
    ldr r1, [r0]
    bic r1, r1, #(0x3 << 26)
    orr r1, r1, #(0x1 << 26)   /* PC13 = general-purpose output */
    str r1, [r0]
    ldr r0, =0x40020818    /* GPIOC_BSRR */
    ldr r1, =(1 << 29)     /* BR13: drive PC13 LOW -> LED ON (solid) */
    str r1, [r0]

stage1_wait:
    b stage1_wait

/* ========== STAGE 2: blink PC13 (blue LED) at ~4 Hz forever ========== */
.align 2
stage2_start:
    ldr sp, =0x20005000
    cpsid i                /* no interrupts; nothing here needs them */

    /* Liveness marker 0xB2B2B2B2 -> 0x2000FF04 (proves stage 2 was entered even
     * if the LED is hard to see; readable over SWD since SRAM is retained). */
    ldr r0, =0xB2B2B2B2
    ldr r1, =0x2000FF04
    str r0, [r1]

    /* Enable GPIOC clock: RCC_AHB1ENR |= (1<<2) */
    ldr r0, =0x40023830    /* RCC_AHB1ENR */
    ldr r1, [r0]
    orr r1, r1, #0x4       /* GPIOCEN */
    str r1, [r0]

    /* PC13 -> general-purpose output: GPIOC_MODER[27:26] = 0b01 */
    ldr r0, =0x40020800    /* GPIOC_MODER */
    ldr r1, [r0]
    bic r1, r1, #(0x3 << 26)
    orr r1, r1, #(0x1 << 26)
    str r1, [r0]

    ldr r4, =0x40020818    /* GPIOC_BSRR */

    /* ~4 Hz blink: toggle every ~125 ms. At the 16 MHz HSI reset clock,
     * 125 ms ~= 2,000,000 cycles; the subs/bne loop is ~3 cycles/iter, so
     * ~666,000 iterations. Frequency is approximate — a visible blink is all
     * this test needs. PC13 is active-low: BR13 (bit 29) = LED on, BS13 (bit 13)
     * = LED off. */
blink_loop:
    ldr r1, =(1 << 29)     /* BR13: drive PC13 LOW  -> LED ON */
    str r1, [r4]
    ldr r2, =666000
1:  subs r2, #1
    bne 1b

    ldr r1, =(1 << 13)     /* BS13: drive PC13 HIGH -> LED OFF */
    str r1, [r4]
    ldr r2, =666000
2:  subs r2, #1
    bne 2b

    b blink_loop

.pool

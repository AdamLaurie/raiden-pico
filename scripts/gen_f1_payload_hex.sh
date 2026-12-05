#!/usr/bin/env bash
# gen_f1_payload_hex.sh [source.S]
#
# Assemble the STM32F103 RDP1 FPB SRAM payload and emit the C array that
# src/target_uart.c compiles in as the inline `f103_rdp_bypass_payload[]`.
#
# Unlike the F4 payload (which is #included as a generated hex.h — see
# gen_f4_payload_hex.sh), the F1 payload is spliced INLINE into target_uart.c,
# so this prints the array to stdout for you to paste over the existing one.
#
# The payload links at 0x20000000 (SRAM base; SP 0x20005000), cortex-m3, bare
# .text, no startup. That load base is baked in here on purpose, so the one
# number you must get right lives in tooling instead of tribal knowledge.
#
# Example:
#   scripts/gen_f1_payload_hex.sh stm32_payloads/f1/rdp_bypass.S
set -euo pipefail

SRC="${1:-stm32_payloads/f1/rdp_bypass.S}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
[ -f "$SRC" ] || SRC="$ROOT/$SRC"

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

arm-none-eabi-gcc -mcpu=cortex-m3 -mthumb -nostartfiles \
    -Wl,--section-start=.text=0x20000000 -o "$TMP/pl.elf" "$SRC"
arm-none-eabi-objcopy -O binary "$TMP/pl.elf" "$TMP/pl.bin"
SZ=$(stat -c%s "$TMP/pl.bin")

{
  echo "// Auto-generated from $(basename "$SRC") ($SZ bytes) by scripts/gen_f1_payload_hex.sh"
  echo "// Links at 0x20000000 (SRAM), cortex-m3. Splice over f103_rdp_bypass_payload[] in src/target_uart.c."
  echo "static const uint8_t f103_rdp_bypass_payload[] = {"
  xxd -i "$TMP/pl.bin" | grep '0x'
  echo "};"
}
echo "gen_f1_payload_hex: $SZ bytes; first8:$(xxd -g1 -l8 "$TMP/pl.bin" | awk '{$1="";print}')" >&2

# Raiden Pico

A versatile glitching control platform built on the Raspberry Pi Pico 2 (RP2350), designed for hardware security research and fault injection experiments, written entirely by AI.

## Overview

Raiden Pico is a high-precision glitching tool that leverages the RP2350's PIO (Programmable I/O) state machines to generate precise glitch pulses for fault injection attacks. It supports multiple glitching methodologies including direct voltage glitching, ChipSHOUTER electromagnetic fault injection (EMFI), and clock glitching.

It was originally created as an experiment to see how useful AI could be in hardware hacking, but the goal has since evolved into making it the cheapest and most efficient glitching controller in order that it can be hardwired into test platforms to allow more reliable setups without having to waste or duplicate more expensive FPGA based controllers. 

All the code and test scripts in this project were written and tested by [Claude](https://www.claude.com/product/claude-code)*

The inspiration for the project came from discussions here: [Prompt||GTFO](https://www.knostic.ai/blog/prompt-gtfo-season-1).

Full story in my [unprompted con talk "AI Go Beep Boop!"](https://www.youtube.com/watch?v=_tqqnkemYsg).

\* Claude had full control of the Pico and a ChipShouter and was able to flash it and run against a real target. The only manual intervention required was validating timings etc. against an oscilloscope. _Update: Claude now performs its own validations by connecting to my Rigol MSO7014, configuring it and capturing and analysing traces. Now the only intervention is wiring up the target... working on it!_ I have not read a single line of code produced, only ran and tested it, so I cannot speak for the quality of the coding! YMMV!

### Key Features

- **Precise timing control**: PIO-based glitch generation with 6.67ns resolution (150 MHz system clock)
- **8 x Hardware UART**: Alternate configs are leveraged to share UART0/1 across multiple pinouts
- **Multiple trigger modes**: GPIO edge, UART byte matching, I2C bootloader-command anchors, or manual (software) triggers — the GPIO/UART/I2C paths are bench-calibrated so the glitch lands exactly `PAUSE` cycles after the GP22 marker (manual `GLITCH`: `PAUSE` + 10 cycles)
- **Glitch outputs**: Manual pulse output (GP2/GP7), ChipSHOUTER EMFI control (`CS` commands), and crowbar voltage glitching (EXTERNAL power mode, GP12)
- **Target support**: Built-in bootloader entry for LPC and STM32 microcontrollers
- **Command-line interface**: USB CDC serial interface with command shortcuts
- **GRBL XYZ support**: Direct UART control of GRBL CNC platform
- **SWD/JTAG debug**: Bit-banged SWD and JTAG for ARM target debugging, flash dumping, and RDP inspection
- **Real-time monitoring**: UART snooping for target debugging

## Hardware Requirements

- **Raspberry Pi Pico 2** (RP2350)
- Target microcontroller
- Optional: ChipSHOUTER or voltage glitching hardware

## Installation

### Building from Source

```bash
# Set Pico SDK path
export PICO_SDK_PATH=/path/to/pico-sdk

# Ensure pico-sdk submodules are initialized
cd $PICO_SDK_PATH && git submodule update --init --recursive && cd -

# Build
./build.sh

# Flash
# 1. Hold BOOTSEL button while plugging in USB
# 2. Copy UF2 file:
cp build/raiden_pico.uf2 /media/$USER/RP2350/
```

Once flashed, for future updates the FLASH target can be used with make:

```
make FLASH
```

### Quick Flash via CLI

Connect to the Pico and reboot to bootloader:
```bash
# Connect to CLI
screen /dev/ttyACM0 115200

# Reboot to bootloader
REBOOT BL

# Then copy the UF2 file to the mounted drive
```

### Hardware Reset via FTDI (optional but recommended)

If the firmware ever hangs and stops responding to `REBOOT BL`, you can
reset the Pico 2 from the host by wiring an FTDI breakout's DTR line to
the Pico 2's `EN` (RUN) pin (share GND too):

```
FTDI DTR  →  Pico 2 EN
FTDI GND  →  Pico 2 GND
```

Then pulse it from the host:
```bash
python3 scripts/reset_pico.py                          # default: /dev/ttyUSB0, 100ms
python3 scripts/reset_pico.py --wait                   # also confirm ttyACM0 comes back
python3 scripts/reset_pico.py --port /dev/ttyUSB1      # use a different FTDI port
python3 scripts/reset_pico.py --ms 200                 # longer reset pulse
python3 scripts/reset_pico.py --port /dev/ttyUSB1 --ms 200 --wait
```

Arguments:

| Flag | Default | Description |
|---|---|---|
| `--port <dev>` | `/dev/ttyUSB0` | FTDI serial device whose DTR pin is wired to EN |
| `--ms <n>`     | `100`          | DTR-low pulse duration in milliseconds |
| `--wait`       | off            | After resetting, wait for `/dev/ttyACM0` to enumerate and confirm with `VERSION` |

`PINS` in the CLI mentions this under "External Reset (suggested)".

## Usage

### Connecting

```bash
screen /dev/ttyACM0 115200
# or
minicom -D /dev/ttyACM0 -b 115200
```

### Command Reference

All commands support non-ambiguous shortcuts (e.g., `STAT` for `STATUS`, `GL` for `GLITCH`, `TARG B` for `TARGET BOOTLOADER`).

#### API Mode (for scripting)

**`API [ON|OFF]`** - Enable/disable/show API mode
- Minimal output for script-friendly parsing
- Response format: `.` = received, `+` = success, `!` = failed

**`ERROR`** - Get last error message
- Returns the last error when a command fails in API mode

#### System Commands

**`HELP`** - Display command reference
- Shows all available commands with usage examples

**`STATUS`** - Show system status
- Displays chip variant, armed state, glitch parameters, trigger mode, and pin configuration

**`PINS`** - Show pin configuration
- Lists current GPIO assignments for glitch output, triggers, and power/target control

**`RESET`** - Reset system to default state
- Clears all configuration and returns to power-on defaults

**`REBOOT [BL]`** - Reboot the Pico
- `REBOOT` - Soft reboot (restart firmware)
- `REBOOT BL` - Reboot to bootloader mode for firmware updates

**`DEBUG [ON|OFF]`** - Toggle/show target UART debug display
- When enabled, displays all data received from target UART in real-time
- Useful for monitoring target behavior during glitching

#### Board Identity

Each board already enumerates with a **unique USB serial number** (the RP2350
chip unique ID), so `/dev/serial/by-id/` is stable per board. On top of that you
can give a board a **human alias** that appears in its USB product name — handy
when several bench targets are plugged in at once and you want to pick one by
name rather than by hex serial.

**`SET NAME <alias>`** - Persist a per-board USB alias
- Stored in the top flash sector; survives reboot/power-cycle. A BOOTSEL UF2
  flash erases the whole device, but **`make flash` preserves it** — it captures
  the board's config (name + glitch defaults + crowbar declaration) before
  rebooting and replays it afterward (reconnecting to the same board by chip
  serial). Only a hand-copied UF2 / BOOTSEL-button flash needs a manual re-set.
  See [Persistent Config](#persistent-config) below.
- Allowed characters: `A-Z a-z 0-9 . _ -`, max 31 chars. Anything else is an ERROR.
- `SET NAME -` (a lone dash) clears the alias.
- **Takes effect on the next reboot/replug** — USB descriptors are read once at
  enumeration and cached by the host. The reply says so.
- The board advertises USB manufacturer `Raiden Pico <version>` (e.g. `Raiden Pico
  v0.30`) and product `<alias>`, so after reboot the by-id port carries both plus
  the firmware version:
  `/dev/serial/by-id/usb-Raiden_Pico_<version>_<alias>_<serial>-if00`, and `lsusb`
  shows `Raiden Pico <version> <alias>` on every board — a quick at-a-glance "is
  this board up to date?" check (`lsusb -v` also reports it as `bcdDevice`). Because
  the version is in the by-id path, that full path changes on every firmware bump —
  prefer the `/dev/<alias>` symlink below as the stable handle.
- **For a bare `/dev/<alias>` symlink** (e.g. `/dev/bench-f4`), install the host
  udev rule — see [udev/README.md](udev/README.md). It mirrors the product string
  (the alias) into `/dev/<alias>` and matches the vendor by glob (`Raiden_Pico*`),
  so it is **version-independent** — `/dev/<alias>` stays put across firmware bumps
  even though the by-id path doesn't. Open a target by name, no serial lookup.
- Blocked while `ARMED` (flash erase must not race the glitch engine) — disarm first.

**`GET NAME`** - Show the current alias and USB product name (unset → `Raiden Pico`).

`STATUS` also prints `USB Alias`, `USB Mfr/Prod`, `USB Serial`, and `USB Device`
(the `/dev/<alias>` symlink for a named board, else the `/dev/serial/by-id/...`
path). The boot banner's `Board:` line shows the same device path, e.g.
`Board:  bench-f4  [2B8606BB0AFCC5D6]  /dev/bench-f4`.

##### Example — four boards on one host

Name each board for the target it drives, and every board stays addressable by
that name no matter which `ttyACM<n>` the kernel assigned this boot:

```
$ ls -l /dev/serial/by-id/
usb-Raiden_Pico_v0.30_bench-f4_2B8606BB0AFCC5D6-if00   -> ../../ttyACM0
usb-Raiden_Pico_v0.30_hackerthon_43D483AE8EAE471A-if00 -> ../../ttyACM1
usb-Raiden_Pico_v0.30_stm32f4_9E20E004EC356976-if00    -> ../../ttyACM2
usb-Raiden_Pico_v0.30_stm32f1_163D667A014879E4-if00    -> ../../ttyACM3
```

The alias is the USB product string and the firmware version is in the
manufacturer string, so `lsusb` shows both (a board on an older build stands out
at a glance; the device numbers are ephemeral):

```
$ lsusb | grep 2e8a
Bus 003 Device 102: ID 2e8a:0009 Raiden Pico v0.30 bench-f4
Bus 003 Device 109: ID 2e8a:0009 Raiden Pico v0.30 hackerthon
Bus 003 Device 107: ID 2e8a:0009 Raiden Pico v0.30 stm32f4
Bus 003 Device 108: ID 2e8a:0009 Raiden Pico v0.29 stm32f1   # <- stale, needs a reflash
```

With the [udev rule](udev/README.md) installed each board also gets a bare
`/dev/<name>` symlink, so you address one by its target — never by hex serial or
a shifting `ttyACM` number:

```
$ ls -l /dev/bench-f4 /dev/hackerthon /dev/stm32f4 /dev/stm32f1
/dev/bench-f4   -> ttyACM0
/dev/hackerthon -> ttyACM1
/dev/stm32f4    -> ttyACM2
/dev/stm32f1    -> ttyACM3
```

```bash
RAIDEN_PORT=/dev/stm32f4 pytest tests/ -v   # drive the F4 board's CLI
RAIDEN_FLASH_PORT=stm32f1 make flash        # flash ONLY the F1 board (by alias)
```

- **`RAIDEN_PORT`** overrides which port the host tools / tests open (default
  `/dev/ttyACM0`).
- **`RAIDEN_FLASH_PORT`** tells `make flash` which board to reboot into the
  bootloader. It accepts a board **alias** (`stm32f1`), a **chip serial**, or a
  `/dev` path — `make flash` resolves it via `/dev/serial/by-id` (no hardcoded
  `ttyACM`). With one Raiden connected it auto-detects it; with several connected
  and `RAIDEN_FLASH_PORT` unset it **refuses rather than guess** (and lists the
  boards). Only the chosen board is flashed; its config is captured and restored
  by chip serial, and the others are left untouched.

#### Persistent Config

The same top-sector store that holds the alias also holds the **default glitch
parameters** (`PAUSE/WIDTH/GAP/VMIN/COUNT`) and the **crowbar bench declaration**
(`TARGET CROWBAR …`). On boot the live subsystems are seeded from this store, so
a board powers up with your saved settings instead of the hard-coded defaults.

**`CONFIG`** - Dump the current *live* settings as a **replayable recipe** — the
exact commands to recreate them (this is what `make flash` captures and replays):

```
> CONFIG
# Raiden config (replayable — paste these back to restore)
SET NAME bench-f4
SET PAUSE 0
SET WIDTH 100
SET GAP 100
SET VMIN 0
SET COUNT 1
TARGET CROWBAR OFF
# saved: matches live
```

The `# saved:` footer says whether the live settings match what a reboot would
restore (i.e. whether you have unsaved changes).

**`CONFIG SAVE`** - Snapshot the current live settings to flash as the power-on
defaults. Blocked while `ARMED` (flash erase must not race the glitch engine).

**`CONFIG RESTORE`** - Reload the saved settings into the live subsystems
immediately — no reboot. Use to discard unsaved live changes.

**`CONFIG WIPE`** - Reset the glitch defaults + crowbar declaration to factory
defaults but **keep the board name**.

**`CONFIG WIPEALL`** - Factory reset **including** the board name (reboot to apply
the USB name change).

Any unrecognized sub-command, or a trailing junk argument, is an explicit `ERROR`.

> **Across `make flash`:** `make flash` reads `CONFIG` before rebooting the board,
> flashes, reconnects to the same board by chip serial, replays the captured
> `SET`/`TARGET CROWBAR` commands, then `CONFIG SAVE`. So a normal `make flash`
> preserves your whole config; only a hand-copied UF2 does not.

#### Glitch Configuration

**`SET [PAUSE|WIDTH|GAP|COUNT] [<cycles>]`** - Set/show glitch parameters
- Values in system clock cycles @ 150MHz (6.67ns per cycle)
- Example: `SET WIDTH 150` = 1µs pulse
- `WIDTH` and `GAP` are the exact pin times (scope-verified on GP2/GP12). The PIO
  minimum is **WIDTH 3** (20 ns) and **GAP 4** (26.7 ns); smaller values are accepted
  (e.g. `SET WIDTH 0` for VMIN mode) but the reply notes the pulse/gap will be the minimum.
- Values must be non-negative integers — `SET WIDTH abc` / `5us` / `-1` is an ERROR.
- GP2 (default pad) rounds the edges of pulses under ~6 cycles; the GP12 crowbar gate
  (12 mA, fast slew) stays exact down to the 3-cycle minimum.
- With no value, shows current settings

**`GET [PAUSE|WIDTH|GAP|COUNT|VMIN]`** - Read current parameter values
- Query individual or all glitch parameters
- Example: `GET WIDTH`

**`SET VMIN <mV>`** - ADC-gated glitch-depth threshold (millivolts)
- **Wiring required:** the target's reference rail (e.g. JTAG `VTref`,
  the chip's VDD pin, or whichever rail you intend to monitor while
  glitching) must be wired to **GP26 (ADC0)**. Without that wire the
  CPU has nothing to gate on and the glitch will never reach its
  threshold. Verify with `ADC 0` — should return the target's idle
  voltage (or a divided version of it).
- `0` (default) = disabled. Glitches use the standard time-based PIO pulse
  defined by WIDTH/GAP/PAUSE/COUNT.
- Non-zero = enables **ADC-gated** glitching: instead of releasing the rail
  after a fixed time, the CPU polls ADC0 (GP26) during the drop and releases
  only once the probed voltage reaches the configured threshold. WIDTH is
  then re-interpreted as the *minimum dwell time past threshold* (in
  cycles ÷ 150 = µs), so the rail is held LOW for at least that long even
  after the ADC trips — useful for letting core decoupling caps drain
  further than the I/O rail.
- Example: `SET VMIN 500` `SET WIDTH 15000` → drop the rail until ADC reads
  ≤ 500 mV (probe-space), then hold for 100 µs before restoring.
- `SET WIDTH 0` → release the rail *immediately* once the ADC hits VMIN,
  no dwell. This is the right default for chips whose protection logic
  sits on a low-capacitance rail where dwell adds nothing useful (and
  for inrush-sensitive setups where the shorter time at LOW is safer
  for the Pico's GPIO sink pads).
- VMIN's depth control applies to commands that route through the
  CPU-side ADC primitive — currently `TARGET GLITCH LPCBYPASS` (and the
  STM32 sweep/test routines that already use ADC gating). PIO-driven
  triggers (UART/GPIO) and the CPU-sourced I2C trigger still use
  WIDTH-only timed pulses until VMIN is wired into that path.
- See [VMIN.md](VMIN.md) for the math (RC time constants vs decoupling
  caps) and the cap-strip experimental procedure used to reach µs-scale
  transients from the GP10/11/12 sink path.

#### Trigger Configuration

**`TRIGGER [NONE|GPIO|UART|I2C]`** - Configure/show trigger

**`TRIGGER NONE`** - Disable all triggers
- Glitches can only be manually fired with `GLITCH` command

**`TRIGGER GPIO <RISING|FALLING>`** - Configure GPIO trigger on GP3
- Trigger on edge detection of GP3 (fixed pin)
- Example: `TRIGGER GPIO RISING`
- Use case: Trigger from external signal or target GPIO

**`TRIGGER UART <byte> [TX|RX]`** - Configure UART byte trigger
- Trigger when specific byte is seen on target UART
- Byte value in hex (0-FF)
- `TX` = sniff Raiden TX (GP4, bytes sent to target)
- `RX` = sniff Raiden RX (GP5, bytes received from target, default)
- Example: `TRIGGER UART 0D` (trigger on '\r' from target)
- Example: `TRIGGER UART EE TX` (trigger on 0xEE sent to target)
- PIO-based decoder works with 8N1, 8E1, or any parity mode

**`TRIGGER I2C [cmd_hex] [CMDACK|POSTACK|CSACK|STOP]`** - Fire the standard glitch (GP2/GP7) off a bit-banged STM32 I2C bootloader command — the I2C analogue of `TRIGGER UART` for doing a bootloader-command-timed glitch over I2C instead of UART. [STM32 only]
- Unlike UART/GPIO (passive PIO decoders that watch a line), the I2C bus is CPU bit-banged and the Pico *is* the master, so this trigger is **CPU-sourced**: when armed, the next `TARGET I2C` bootloader command (`READ`/`GET`/…) forces `IRQ0` from a bit-bang hook at the chosen frame anchor, firing the normal pulse generator (GP2 + inverted GP7, EXT crowbar if enabled). `GLITCH_FIRED` (GP22) is raised as a scope/trace marker.
- `cmd_hex` = fire only when the command byte matches (omit or `0` = any command). e.g. `0x11` = READ.
- Anchor (which frame point fires; `PAUSE` provides the fine offset within it):
  - `CMDACK` *(default)* — command-byte ACK-slot, pre-SCL-rise. The proven t=0: the STM32 ROM ACKs the command *before* it runs the RDP check, then clock-stretches; the pulse lands inside that stretch.
  - `POSTACK` — just after the command-byte ACK rise (SCL held high; sampling phase).
  - `CSACK` — the `~cmd` (checksum) byte's ACK-slot (one byte later).
  - `STOP` — inline immediately after the frame's STOP (post-command window).
- Example workflow:
  ```
  TARGET STM32F4
  SET PAUSE 1000 ; SET WIDTH 40 ; SET GAP 10 ; SET COUNT 1
  TRIGGER I2C 0x11 CMDACK      # fire on the READ command byte's ACK slot
  ARM
  TARGET I2C READ 0x08000000 16   # bit-bang runs; glitch fires at cmd-byte ACK
  ```
- The dedicated `TARGET GLITCH I2CGATE`/`I2CPULSE` experiments remain separate — those drive the target rail on GP10; `TRIGGER I2C` fires the general-purpose GP2/GP7 output.

**Why I2C over UART — jitter and determinism.** The jitter that hurts a UART-triggered glitch mostly comes from the *signal chain*, not the bit decoder:
- **USB-UART converters in the loop.** In most benches a USB-UART bridge (FTDI/CP210x/CH340) carries the bootloader traffic. USB schedules transfers on fixed host micro-frame boundaries (~1 ms) and the converter adds its own buffering / latency-timer flush, so the instant a byte actually appears relative to the target's processing wanders by *microseconds* and is not repeatable shot to shot — orders of magnitude worse than the fault window you are trying to hit.
- **Internal wait states, even driven directly.** Remove the converter and drive the UART straight from an MCU and the problem does not go away: RX FIFO handling, interrupt entry, bus arbitration and wait states quantise the "byte received → commit to processing" transition into coarse multi-cycle windows. At the **nanosecond scale** a voltage/EM glitch needs, that window is large enough to dramatically shift where the pulse lands from one attempt to the next.

In both cases you are triggering on a *proxy* — a byte somewhere in a buffered, quantised path — not on the target's actual commit point.

`TRIGGER I2C` sidesteps this because **the Pico is the bus master driving a bit-banged line directly** — no USB-UART converter anywhere in the path, and the trigger point is a **clock-stretched, hardware-synchronous ACK handshake the Pico itself clocks**: the master physically waits for the slave to release SCL, so the fire is phase-locked to the slave's genuine readiness rather than to a buffered estimate of when a byte went by. The anchor is a point the firmware *produces* (t=0 is known to the instruction, not inferred from sampling an async line). The result is a far tighter, repeatable glitch window and a correspondingly higher hit rate on timing-sensitive faults.

#### Glitch Execution

**`ARM [ON|OFF]`** - Arm/disarm/show glitch system
- Must be armed before glitches will fire on triggers
- Safety feature to prevent accidental glitching
- Example: `ARM ON`

**`GLITCH`** - Manually fire a single glitch
- Immediately generates glitch pulse(s)
- Works regardless of trigger configuration
- Useful for testing glitch parameters

#### Clock Generator

**`CLOCK [<freq>] [ON|OFF]`** - Set/get clock frequency and enable/disable
- Generates clock signal on GP6
- Example: `CLOCK 12000000 ON` (12MHz clock)
- Example: `CLOCK OFF` (disable clock)

#### ADC Trace (Shunt Current Capture)

Capture target power consumption via a shunt resistor on GP27/ADC1. Place a 1-10 ohm resistor in series with the target's VDD supply and connect GP27 across it (high side to ADC, low side to GND). A 10 ohm shunt gives good sensitivity for low-power targets like STM32F1 (~20-50mA); use 1 ohm for higher-current targets to stay within the ADC's 0-3.3V range. The ADC samples at ~500ksps (~2us/sample) into a circular DMA buffer, triggered by the same PIO trigger used for glitching. This allows profiling the target's current draw around security-critical operations like RDP checks.

**`TRACE [samples] [pre%]`** - Start ADC trace
- Default: 4096 samples, 50% pre-trigger
- Example: `TRACE 8192 25` (8192 samples, 25% pre-trigger)

**`TRACE STATUS`** - Check trace state (IDLE/RUNNING/COMPLETE)

**`TRACE DUMP`** - Dump raw ADC samples (hex, repeatable)
- Can be called multiple times without clearing buffer

**`TRACE RESET`** - Discard trace buffer and reset to IDLE

**`TRACE RATE <clkdiv>`** - Set ADC sample rate
- `clkdiv=0` (default): ~2us/sample (~500ksps), best for short captures
- `clkdiv=50`: ~100us/sample, for medium-range captures
- `clkdiv=500`: ~1ms/sample, for long-range captures (~4 seconds with 4096 samples)
- Example: `TRACE RATE 500` then `TRACE 4096 50` captures ~4s of data

**`ARM TRACE`** / **`TRACE ARM`** - Arm trigger for trace-only capture
- Like `ARM ON` but only captures ADC data, no glitch pulse generated
- Trigger fires GP22 which stops DMA capture

##### Workflow

```bash
# Configure trigger (e.g., UART byte match)
TRIGGER UART 79 RX

# Start trace buffer
TRACE 4096 50

# Arm for trace-only (no glitch output)
ARM TRACE

# Send command to target (triggers capture)
TARGET SEND 11EE

# Check and dump
TRACE STATUS
TRACE DUMP

# Clean up
ARM OFF
TRACE RESET
```

##### Dual Trace: Finding the Glitch Window

By running two traces with different trigger bytes, you can measure the exact time window between sending a command and receiving the response — the window during which the target executes security-critical code. Multiple runs with median averaging reject periodic noise (e.g., watchdog resets) while preserving the true power signature.

![Dual Trace Example](examples/dual_trace_stm32f1.png)

*Example: STM32F1 Read Memory command (15-run median). TX trace triggers on 0xEE (last command byte sent), RX trace triggers on 0x79 (ACK after rdp_check). The overlay shows the 98µs glitch window (14,700 Raiden cycles at 150MHz) between command and response — the interval where the RDP check executes. Top axis shows Raiden PIO cycles for direct use as the glitch PAUSE parameter.*

See [`scripts/stm32_dual_trace.py`](scripts/stm32_dual_trace.py) for the full automation script (multi-run median with power cycling), and [`scripts/stm32_single_trace.py`](scripts/stm32_single_trace.py) for single-trigger capture.

##### Periodic Artifact in Single-Run Traces

Single-run traces contain large periodic current dips (~every 4-5 seconds) unrelated to target code execution — they appear identically whether the STM32 core is running or halted via SWD. The source is unknown (possibly IWDG watchdog resets or USB power regulation). These dips corrupt single-run measurements and make cross-correlation alignment unreliable, which is why the dual trace script uses median averaging across multiple power-cycled runs to reject them.

![Periodic Artifact](examples/longrange_periodic_artifact.png)

*Long-range ADC capture (~43 seconds) showing the periodic artifact. These dips are 200-300mV deep and occur regardless of target execution state.*

#### Target Control

Raiden Pico includes built-in support for entering bootloader mode on common microcontrollers.

**`TARGET <LPC|LPC2|LPC17|STM32F1|STM32F3|STM32F4|STM32L4|NRF52840>`** - Set target microcontroller type
- Configures bootloader entry protocol
- `LPC` - NXP LPC series (ISP protocol)
- `STM32` - STMicroelectronics STM32 series
- `NRF52840` - Nordic nRF52840, APPROTECT debug-unlock glitch target (SWD + DEC1 crowbar; see below)

#### nRF52840 — APPROTECT glitch (`TARGET NRF`, `TARGET GLITCH …`)

The nRF52840's APPROTECT (debug readback protection) is bypassed with a voltage
fault on the **DEC1** core-regulator rail (~1.3 V), *not* main VDD. The crowbar
MOSFET across DEC1 is driven by the **EXTERNAL-power-mode crowbar gate on GP12**
(the same gate flagged by `TARGET CROWBAR`); the nRF glitch paths switch the
firmware into EXTERNAL power mode automatically so each shot fires GP12 in step
with the glitch waveform (polarity-aware — defaults to active-HIGH for a low-side
N-FET). SWD is the standard bit-banged interface on **GP17/GP18, nRST GP15**.
Once unlocked, flash and RAM are read back over SWD.

Attack model follows LimitedResults' "nRF52 Debug Resurrection" and
atc1441/ESP32_nRF52_SWD. Lock state is confirmed by a real AHB-AP FICR read (the
CTRL-AP `APPROTECTSTATUS` bit is unreliable on nRF52), and every sweep pre-flights
that the part is actually locked before running.

`TARGET NRF` (or `TARGET NRF52840`) just **selects the nRF52840 target type**, like
`TARGET LPC` — it is not an operations verb. All nRF operations live under
**`TARGET GLITCH`**, alongside the APPROTECT sweeps:

- **`TARGET GLITCH STATUS`** — DPIDR + APPROTECT lock state (CTRL-AP quick probe).
- **`TARGET GLITCH SHOT [delay_us] [width_cyc]`** — one power-cycle crowbar shot, no probe; GP22 pulses as the scope trigger (probe DEC1).
- **`TARGET GLITCH SHOTRST [delay_us] [width_cyc] [hold_us]`** — one warm-nRST crowbar shot; trigger the scope on the GP15 release edge.
- **`TARGET GLITCH VTRIG [thresh_mv] [timeout_us] [offset_us] [width_cyc]`** — GP26 boot-rail profile (width 0 → auto-suggest the sweep window from the app-start droop) or voltage trigger (EXPERIMENTAL). **`TARGET GLITCH SWEEP`** on an nRF target is an alias for `VTRIG 1000 3000 0 0` (the profile).
- **`TARGET GLITCH VMINSWEEP [d0 d1 dstep] [v0 v1 vstep] [off settle tries]`** — ⚠️ EXPERIMENTAL **pass-2 depth scan** (characterisation). With the timing already fixed by the VTRIG/SWEEP droop profile, this sweeps the *depth* of the dip: each shot drives the active power mask LOW and polls GP26/ADC0, releasing the instant VDD reaches the swept **VMIN** threshold (depth-referenced, not duration-referenced like `APPROTECTVDD`). Classifies each shot clean / **CORRUPT** (DPIDR lost) / UNLOCK / NOREACH, and reports the **corruption knee** (shallowest VMIN that corrupts vs deepest clean boot) to hand to the real attack. Keeps the current power mode (INTERNAL ganged / GP10); does **not** switch to the EXTERNAL crowbar path. Defaults: `d 1300..1540 step 40`, `v 2800..1000 mV step 100` (shallow→deep), `off 18`, `settle 100`. **RC caveat:** on stock bulk decoupling the GPIO sink is slow, so the knee is the **brown-out** threshold, not a logic fault — a true fault band appears only once the descent is sub-µs (strip VDD decoupling caps, or use a DEC1 crowbar FET).
- **`TARGET GLITCH ERASE`** — CTRL-AP `ERASEALL` mass-erase + recover (destructive; re-opens a recoverable part).

Generic readout is plain AHB-AP and goes through the **`SWD`** command family, which is
chip-aware for the nRF: `SWD IDCODE` (chip ID — identifies the nRF from its DPIDR and
auto-sets the type), `SWD READ 0x10000100 8` (FICR part/variant/flash size, once
unlocked), `SWD READ FLASH <n>` / `SWD READ 0x0 <n>` / `SWD MEMDUMP` (flash @ 0x0),
`SWD READ SRAM <n>` (RAM @ 0x20000000), `SWD RESET` (nRST). The STM32-only SWD
commands (`SWD RDP` / `OPT` / `FLASH`) report an APPROTECT redirect on an nRF target.

- **`TARGET GLITCH APPROTECT [d0 d1 dstep] [w0 w1 wstep] [off settle tries]`** — 2D delay×width sweep, **power-cycle** entry (drops the switched supply each attempt); delay is measured **from power-on**, so the absolute window tracks the VDD-ramp rate (shifts with the supply). Widths are clamped to the ~67 ns–3 µs safe band (a longer pulse risks latching a mass-erase). All args positional; omit `tries` for one full grid pass.
- **`TARGET GLITCH APPROTECTREL [d0 d1 dstep] [w0 w1 wstep] [off settle tries]`** — same **cold power-cycle** (guaranteed APPROTECT-latch reload), but each shot waits for the target's **nRST (GP15) reset-release edge** and measures `delay` from **that** edge, not from power-on. This removes the power-on→release jitter that tracks the supply ramp, so the window transfers between rigs/supplies. Default delay `0..500 µs` (release → core-start on PCA10059). Reads GP15 as a high-Z input; warns if the release edge is missed (wiring / pull-up). **Prefer this over `APPROTECT`** once the profile (`VTRIG`) reports an `nRST released at …` time.
- **`TARGET GLITCH APPROTECTRST […] [reset_hold_us settle tries]`** — same sweep but **warm reboot via nRST (GP15)**, VDD stays up; delay is measured from the reset-release edge (de-jittered, no rail ramp). A pin reset *does* reload APPROTECT (nRF52840 erratum 249), so this is a valid entry; the practical caveat is that the warm-reset glitch has historically been harder to land than the cold power-cycle — if it never disrupts, fall back to the cold `APPROTECTREL`.
- **`TARGET GLITCH APPROTECTCAP […]`** — same as `APPROTECTRST` but reboots via **CTRL-AP over SWD**, needing no physical nRST pad.
- **`TARGET GLITCH APPROTECTVDD [d0 d1 dstep] [w0 w1 wstep_us] [off settle tries]`** — ⚠️ EXPERIMENTAL, **FET-free** supply-collapse sweep: pulls the active power pin(s) (GP10, ganged GP10/11/12 in INTERNAL mode) LOW for `width` **microseconds** to sink VDD through the GPIO low-side transistor, then releases. Needs **no crowbar FET or GP12 gate** — the power pins are both source and sink. Defaults sweep the single-GP10 droop window (d 1300..1540 step 2, w 1..10 µs step 1, off 18 ms, settle 100 ms). Pre-flights a lock check and a dip probe (reports the VDD dip it achieves). **Characterisation only: proven not to bypass APPROTECT** — the GPIO sink is too slow (τ ≈ 120–150 µs), so even a dip to ~1.4 V is a clean brown-out reset, not an exploitable fault. Use it to measure the board's VDD-collapse curve, not to unlock. A real bypass needs the sub-µs DEC1 crowbar FET (`APPROTECT`).

> ⚠️ The glitch verbs put the board in EXTERNAL power mode and fire the GP12
> crowbar. Confirm your DEC1 crowbar wiring (and that the nRF's supply is the
> GP10-switched rail for the power-cycle variant) before running them.

**`TARGET BOOTLOADER [baud] [crystal_khz]`** - Enter bootloader
- Initialize target UART and enter bootloader mode
- Defaults: 115200 baud, 12000 kHz crystal
- LPC example: `TARGET BOOTLOADER 115200 12000`
- STM32 example: `TARGET BOOTLOADER 115200`

**`TARGET SYNC [baud] [crystal_khz] [reset_delay_ms] [retries]`** - Reset and enter bootloader
- Performs target reset, waits, then enters bootloader
- Includes automatic retry logic for reliability
- Energises the target first, so no separate `TARGET POWER ON` is needed
- Defaults: 115200 baud, 12000 kHz crystal, 500ms reset delay, 5 retries
- Example: `TARGET SYNC 115200 12000 500 5`

**`TARGET I2C <subcommand> [args] [addr7]`** - STM32 bootloader over I2C (AN4221)
- Bit-banged I2C master on **GP4 (SCL) / GP5 (SDA)** — the *same* pins as the
  target UART, reused because the STM32 bootloader locks to a single interface
  (UART-boot and I2C-boot can never co-exist). On the target side these are the
  bootloader's **I2C1 = PB6 (SCL) / PB7 (SDA)** pins (found by reading the ROM's
  GPIO AFR setup over SWD; *not* PB8/PB9). Needs pull-ups to 3V3 on both lines
  (the Pico's internal pull-ups are enabled but weak — external ~2.2k–4.7k is
  better for reliability).
- Default 7-bit slave address **0x39** (`OAR1=0x4072`, decoded from the F401 boot
  ROM); override with the optional trailing `addr7` argument.
- Each command resets the target into the ROM bootloader (BOOT0=1, power-cycle if
  SWD was attached so the debug halt clears) and drives I2C — it never sends a
  USART `0x7F` sync (that would select the UART interface instead).

  | Subcommand | Action |
  |---|---|
  | `SCAN` | probe addresses 0x08–0x77, list responders |
  | `SYNC` | enter bootloader + scan + Get |
  | `GET` | 0x00 Get (version + supported command list) |
  | `GV` | 0x01 Get Version & Read-Protection status |
  | `GID` | 0x02 Get ID (chip PID) |
  | `READ <addr> <len>` | 0x11 Read Memory (len 1–256), hexdump |
  | `WRITE <addr> <hex>` | 0x31 Write Memory (≤256 bytes, e.g. `WRITE 0x20001000 DEADBEEF`) |
  | `GO <addr>` | 0x21 Go (jump to address) |
  | `PROBE <cmd_hex>` | send a command byte only, report ACK/NACK (RDP gate mapping) |
  | `ERASE ALL WIPE` | 0x45 Extended Erase, mass (**destructive**, confirm token) |
  | `RP CONFIRM` | 0x83 Readout Protect → re-lock to RDP1 (**destructive**, confirm token) |
  | `RU WIPE` | 0x93 Readout Unprotect → mass-erase + drop to RDP0 (**destructive**, confirm token) |
  | `STRETCH [n] [cmd_hex]` | *(experimental)* time the SCL clock-stretch at a command-ACK over N reads — RDP decision-time recon, cycle resolution, no scope (default n=100, cmd=0x11) |
  | `DLY [us]` | *(experimental)* set/show the bit-bang master half-bit delay to sweep the I2C clock (0–100000 µs; default 100) |

- **Deterministic timing (no UART jitter).** Unlike the USART bootloader path —
  where sync (`0x7F`), command and verdict traffic jitter by milliseconds
  (host/baud/ROM polling dependent) and every glitch delay must absorb that
  spread — the I2C slave ACKs each byte in hardware and only stretches SCL for
  the actual ROM processing, so the frame boundaries are tight and repeatable.
  Measured command stretch: 17–34 ms (worst case, write-commit); the I2CGATE/
  I2CPULSE campaigns rely on exactly this determinism, using the cmd-byte ACK
  edge as the t=0 reference. Use the I2C bootloader in preference to the UART
  bootloader for any timed glitch against bootloader command processing.

- Purpose: exercise the F401's I2C boot interface and map which bootloader commands the RDP
  level gates. **Bench result (F401):** the interface *is* reachable at 0x39; at
  **RDP1 only Get/GV/GID and the RDP-management pair (RP/RU) are accepted — Read,
  Write, Go, Erase and Write-Protect are all NACK'd**, so there is no command-level
  Write+Go bypass. At RDP0 every command works. See
  `stm32_payloads/f4/stm32f401_bootrom_analysis.md`.

**`TARGET SEND <hex|"text">`** - Send data to target
- Send hex bytes or quoted text to target UART
- Hex: `TARGET SEND 3F` (sends 0x3F)
- Text: `TARGET SEND "hello"` (automatically appends \r)

**`TARGET RESPONSE`** - Display target response buffer
- Shows data received from target UART
- Useful after sending bootloader commands

**`TARGET TERM [<baud>] [AUTO]`** - Persistent interactive console (raw UART bridge)
- Forwards bytes both ways continuously between the host and the target over the
  USB-CDC link, with no turnaround window — a banner or prompt that arrives late
  is not clipped, and you can type at the target's console interactively.
- Unlike `TARGET SEND` (a one-shot that forwards RX only for the bridge timeout),
  the session stays open until you press **Ctrl-]** on the host to return to the
  raiden CLI. The RX trigger IRQ is suspended for the session and restored on exit.
- Raw passthrough: no local echo (the target echoes), no CR/LF translation.
- Uses the console baud + format set by `TARGET BAUD` / `TARGET FORMAT`, applied
  on entry (so a prior bootloader op that forced EVEN parity does not leak in).
- **Optional `<baud>`** sets the console baud for the session before entering
  (equivalent to `TARGET BAUD <baud>` then `TARGET TERM`), e.g. `TARGET TERM 9600`.
- **Optional `AUTO`** sends a single `0x7F` autobaud sync byte on connect. This is
  the STM32/AN3155 autobaud character: an autobaud-capable target measures its
  bit-timing and locks *its* rate to the baud we are sending at. It does not change
  our rate — pick the baud (via `TARGET BAUD` or the `<baud>` arg), then `AUTO`
  makes the target match us. Example: `TARGET TERM 115200 AUTO`.

**`TARGET BAUD [<rate>]`** - Get/set the interactive console baud (default: 115200)
- No arg shows the current rate; with an arg validates (300..3000000) and sets it.
- Applies live if UART1 is currently on the target pins (GP4/5), else on next use.

**`TARGET FORMAT [<fmt>]`** - Get/set the console line format (default: 8N1)
- Format is `<data><parity><stop>`: data bits 5-8, parity N/E/O, stop bits 1-2.
- Examples: `TARGET FORMAT 8N1`, `TARGET FORMAT 8E1`, `TARGET FORMAT 7O2`.
- Independent of the bootloader paths (`SEND`/`SYNC`/ISP set their own parity).

*Worked example* — attach to a target console on GP4(TX)/GP5(RX), set the line
rate, open the terminal, type, and exit with Ctrl-]:
```
> TARGET BAUD 9600
OK: TARGET console baud set to 9600
> TARGET FORMAT 8N1
OK: TARGET console format set to 8N1
> TARGET TERM
OK: TARGET TERM @ 9600 8N1 on GP4/GP5. Press Ctrl-] to exit.
<everything you type now goes to the target; its output streams back>
^]                         (Ctrl-] returns to the raiden CLI)
OK: exited TARGET TERM
>
```
This was verified against a live echoing target: a byte string sent in the
session came back intact. **Tip:** if the echo/output is garbled (e.g. you sent
`RAIDEN-TX-RX` and got back `@AIDEN-PX-@X`), the console baud does not match the
target — exit, set the right `TARGET BAUD`, and re-enter. A clean byte-for-byte
echo confirms the rate.

For an autobaud target (e.g. an STM32 USART bootloader), set your rate and let the
target lock onto it with the `0x7F` sync byte in one command:
```
> TARGET TERM 115200 AUTO
OK: TARGET TERM @ 115200 8N1 on GP4/GP5. Press Ctrl-] to exit.
OK: sent 0x7F autobaud sync at 115200 baud
<target has now locked to 115200; its ACK/banner streams back>
```

**`TARGET RESET`** (bare) - Pulse the reset pin now (execute)
**`TARGET RESET [PERIOD <ms>] [PIN <n>] [HIGH|LOW] [IDLE <FLOAT|HOLD>]`** - Configure only (does NOT pulse)
- Bare `TARGET RESET` executes a pulse with the current config; any parameter switches
  to configure-only — follow with a bare `TARGET RESET` to actually pulse.
- Configuration is sticky and incremental: a partial `TARGET RESET <opt>` updates only
  the field(s) named and keeps the rest, and a bare pulse never resets the config.
- Defaults (until configured): 300ms pulse, GPIO 15, active low, idle FLOAT.
- `IDLE FLOAT` leaves the reset pin high-Z after the pulse (TREF-safe default); `IDLE HOLD`
  keeps driving it to the released level (more reliable nRST on a Nucleo, whose cap + weak
  pull-up make a floated release edge marginal). `IDLE` with no/unknown mode errors.
- Unknown or malformed options are rejected with an error (e.g. `TARGET RESET 400`
  errors — use `TARGET RESET PERIOD 400`). Never silently ignored.
- `PIN` must be a valid GPIO and must not be a UART pin (GP0/1 ChipSHOUTER, GP4/5 Target,
  GP8/9 GRBL, GP10/11 PSU) — reconfiguring one as the reset line would cut that UART off.
- Example: `TARGET RESET PERIOD 500 PIN 16 HIGH` then `TARGET RESET`

**`TARGET POWER [ON|OFF|CYCLE] [ms]`** - Control/show target power on GP10/11/12
- `ON` - Enable power
- `OFF` - Disable power
- `CYCLE` - Power cycle with optional duration (default: 300ms)
- `TARGET REBOOT [ms]` and `TARGET POWER REBOOT [ms]` are aliases for `TARGET POWER CYCLE [ms]`
  (same path, so the PSU routing below applies too). `REBOOT` alone reboots the **Pico**, not the target.
- In `EXTERNAL` mode these drive **GP10 only** (the supply enable); GP11/GP12 are not touched.
- While the PSU UART holds GP10/11 (after any `PSU` command), `ON`/`OFF`/`CYCLE` and the
  auto power-on drive the **PSU output** instead. `CYCLE` waits (up to 5 s) for the
  measured output to fall to ≤300 mV before starting the OFF time, because the PSU's
  output capacitance can hold the rail up long after `OUT0`; it warns if it never gets
  there. `ON` waits for the output to reach 90 % of Vset. A PSU that doesn't answer gives
  `ERROR: PSU did not confirm output ...` — never a false OK.
- **Boot default is OFF** (de-energized) in both modes. The target is powered on demand
  by `TARGET POWER ON`, or automatically by the auto-power-on at the `TARGET SYNC` /
  `SWD CONNECT` choke points. Scripts that drive the target without going through a choke
  point (e.g. `TARGET RESET`-only or JTAG flows) must issue `TARGET POWER ON` first.

#### Power modes

The GP10/11/12 group has four modes. The power mode (`INT`/`EXT`) and whether the PSU
UART is claimed are independent, which gives the two PSU rows.

| Mode | How to enter | GP10 | GP11 | GP12 | Target supply (`TARGET POWER ON/OFF/CYCLE` + auto power-on) | Glitching available |
|---|---|---|---|---|---|---|
| **INTERNAL** (boot default) | `TARGET POWER INT` | Power out | Power out | Power out | GP10/11/12 ganged, 3 × 12 mA, feed the target directly | CPU-side ADC-gated sink: `TARGET GLITCH SWEEP/TEST/PAYLOAD/BYPASS`, LPC bypass, VMIN, I2CPULSE. Slow (RC-limited) — brown-out, not ns faults |
| **EXTERNAL** | `TARGET POWER EXT [AHIGH\|ALOW]` | Supply enable (HIGH = on) → external load switch | Spare (LOW) | **Crowbar gate** | GP10 switches an external load switch | **PIO crowbar on GP12**, fired by any trigger with PAUSE/WIDTH/GAP/COUNT. CPU-side power glitches refused |
| **EXTERNAL + PSU** (combo) | Any `PSU` command, plus `TARGET POWER EXT` (either order) | PSU UART TX | PSU UART RX | **Crowbar gate** | PSU output (OUT1/OUT0), confirmed via STATUS | **PIO crowbar on GP12**. CPU-side power glitches refused |
| **INTERNAL + PSU** (PSU only) | Any `PSU` command while `INT` | PSU UART TX | PSU UART RX | Released (unused) | PSU output | None from the power group (CPU-side glitches refused; no crowbar). GP2/ChipSHOUTER still work |

- `PSU RELEASE` leaves a PSU row and returns GP10/11 to the power group (the supply is then
  GP10 again, and is OFF until `TARGET POWER ON`).
- `TARGET POWER INT` is refused while the PSU is claimed (it needs GP10/11); `EXT` is allowed.
- **⚠ The crowbar is UNTESTED WIP.** The GP12 gate wiring, the `TARGET CROWBAR` flag/interlock
  and the EXTERNAL-mode fire path are **not yet bench-validated against a real FET + target**.
  The command surface and safety interlocks below are in place and safe to configure, but don't
  rely on the crowbar actually glitching a target until it's been proven on the bench.
- **The crowbar is EXTERNAL-only — it cannot coexist with INTERNAL.** GP12 is one pin:
  ganged power in `INT`, the crowbar gate in `EXT`, never both. The gate polarity
  (`AHIGH`/`ALOW`) is an `EXT`-only argument; `TARGET POWER INT AHIGH` is a mode mix-up and
  **errors** rather than silently ignoring the polarity. (The firmware also hard-guards it:
  arming in `INT` never drives GP12 as a gate.)
- Mode changes are refused while armed (`ARM OFF` first).
- GP2/GP7 (glitch output) and the ChipSHOUTER trigger work in every mode.

**`TARGET POWER [INT|EXT [AHIGH|ALOW]]`** - Select how the GP10/11/12 group is driven
- `INT` (default) - GP10/11/12 ganged as the target power source/sink (current behaviour).
  Takes no argument — `AHIGH`/`ALOW` is EXTERNAL-only (there is no gate in INTERNAL), so
  `TARGET POWER INT AHIGH` errors.
- `EXT` - GP10 = supply enable, GP11 = reserved spare, **GP12 = crowbar gate** (PIO-driven,
  emits the same glitch waveform as GP2 for any trigger type). The gate is on GP12 so it
  keeps working while the external PSU holds GP10/11.
- `AHIGH` (default) - crowbar gate asserts HIGH, idle LOW (low-side N-FET).
- `ALOW` - crowbar gate asserts LOW, idle HIGH (high-side P-FET / active-low driver).
- Bare `TARGET POWER` prints the power on/off state, the current mode, and gate polarity. Disarm (`ARM OFF`)
  before switching. The CPU-side power-group glitch routines (`SWEEP`/`GLITCH`/`PAYLOAD`/
  `BYPASS`/LPC bypass) are refused in `EXT` mode — use the PIO crowbar (`ARM` + trigger).

**`TARGET CROWBAR [ON [AHIGH|ALOW] [PSU LOCAL|EXT]|OFF]`** - Flag that a crowbar MOSFET is
wired to GP12, so the firmware keeps the bench safe.
- `ON` forces EXTERNAL mode at the given gate polarity (`AHIGH` default) and idles the gate
  de-asserted — the bench is immediately safe, with no INTERNAL window where GP12 is driven
  as a power output into the gate FET.
- `PSU LOCAL` = the supply is the Pico-driven PSU over UART1 (combo mode); `PSU EXT` = the
  supply is host/USB-driven (or a bare bench supply) and the Pico does not control it. Shown
  in `STATUS` and bare `TARGET CROWBAR`.
- While flagged, **`TARGET POWER INTERNAL` is refused** (`ERROR: crowbar bench flagged …`) —
  clear it with `TARGET CROWBAR OFF` first.
- **Session-only: the flag clears on reboot** (the Pico has no settings persistence yet), so
  re-issue it after every boot before any power-on / `SYNC` / `CONNECT`. See the crowbar
  circuit, polarity, and PSU current-limit guidance under "EXTERNAL Power / Crowbar Mode".

**`TARGET GLITCH SWEEP`** - Calibrate voltage glitch threshold
- Ramps target power down via ADC monitoring to find brown-out reset voltage
- Required before PAYLOAD or BYPASS commands
- **Short-dwell second pass:** the main pass gates with no post-threshold hold, so
  to trip a reset it must gate deep — a slow ramp that lingers below the SRAM
  retention floor and wipes SRAM before the core resets (common on parts where the
  reset trip sits at the retention floor, e.g. BOR off). When the main pass finds no
  reset-with-retention window, a second pass automatically fixes the gate at the
  retention floor and sweeps the **post-threshold dwell** short→long, taking the
  shortest dwell that resets AND fully retains — the brief-overshoot operating point
  the BYPASS launch actually uses. The found dwell is saved and fed to BYPASS.

**`TARGET GLITCH TEST <voltage> [count]`** - Power glitch attack
- Glitch target power to specified voltage threshold
- Default: 10 attempts (`count` clamped 1–1000)

**`TARGET GLITCH PAYLOAD [voltage] [attempts]`** - Glitch with bootloader re-entry
- Power glitch then re-enter bootloader to check for ISP code readout bypass
- Both args optional: `voltage` defaults 1.8 V, `attempts` defaults 20 (clamped 1–100)

**`TARGET GLITCH BYPASS [attempts] [dump_bytes] [voltage_mv]`** - RDP1 flash dump via FPB redirect [STM32F1/F4]
- Two-stage attack: POR glitch → FPB redirect → UART flash dump at 115200 baud
- Default: 20 attempts (clamped 1–100), `dump_bytes` = bytes to dump (0 = full flash size)
- **Flow-controlled full dump:** stage 2 sends `RDP1` + CPUID once, then streams
  the flash one 16-byte chunk per host ACK — the payload blocks between chunks, so
  the host never overruns the FIFO and the complete dump comes out clean (no dropped
  tail past ~256 B as the old free-running stream had). The on-screen hex+ASCII is
  host-paced; a full 512 KB dump takes ~1–2 min. Needs the host→target UART wire
  (Pico GP4 → target USART1 RX / PA10) for the ACK.
- `voltage_mv` (0–3300): use this glitch depth directly and **skip the sweep** —
  establish it once with `TARGET GLITCH SWEEP` (its optimal threshold), then
  re-apply it every run without re-sweeping. Omit (or 0) to auto-sweep as before.
- See [STM32F1 RDP1 Bypass Workflow](#4-stm32f1-rdp1-bypass) below

**`TARGET GLITCH SHADOWBYPASS [attempts] [dump_bytes] [voltage_mv] [off_lo_us] [off_hi_us]`** - RDP1 shadow-load glitch + FPB dump [STM32]
- Brownout→POR then a timed dip during recovery to corrupt the RDP option-byte
  shadow load; sweeps dip offset × dwell.
- Defaults: 2000 attempts, `dump_bytes` 64; `off_lo_us`/`off_hi_us` bound the dip-offset
  sweep (0/0 = full 5–1500 µs sweep).
- `voltage_mv` (0–3300): ADC-gates the recovery dip to that depth (drop rail, poll
  ADC0/GP26 until ≤ threshold, then dwell) instead of the legacy uncontrolled
  fixed-time low pull. Get the value from `TARGET GLITCH SWEEP`.

**`TARGET GLITCH I2CGATE [attempts] [mv]`** - Brownout-dip the boot-ROM RDP check during the I2C command stretch [STM32F401]
- Sends the 0x11 Read command frame with an ADC-gated rail dip fired in one of three rotating windows (after cmd byte / before ~cmd / post-STOP), then polls the verdict and completes a full 16-byte read on ACK.
- Calibration mode (mule at RDP0): NACK-on-dip = corrupted check, ACK + all-FF read = clean data path. RDP0 bench result: post-STOP window corrupts ~47% at 2.10V dips; ≤2.3V never corrupts, ≤2.0V BORs the target (auto re-entry recovers it).
- RDP1 result: 450 shots, zero false-ACKs — a coarse µs rail dip flips pass→fail easily but cannot forge the precise cmp==0xAA00 false-pass.

**`TARGET GLITCH I2CPROBE [samples] [delay_us]`** - SWD-halt mid-stretch timing recon [STM32F401]
- Halts the core `delay_us` after a raw 0x11 command frame (or `delay_us 999999` = control, no command) and dumps PC/xPSR plus the stacked fault frame and CFSR/BFAR.
- Recon-only by design: never call this inside a read path — the halt itself gates the flash read.
- Bench finding (RDP1 mule): the ROM core is ALREADY in HardFault (BFSR.IBUSERR at 0x1FFF03E2, the I2C wait-poll loop) at every sampled delay, even with no command sent — while the I2C slave hardware keeps serving commands autonomously. The gated-command verdict is not CPU-generated during the stretch.

**`TARGET GLITCH I2CPULSE [attempts] [pause_lo] [pause_hi] [pause_step] [width]`** - PIO ns-resolution rail-pulse sweep [STM32F401]
- A dedicated PIO SM drives GP10: idles HIGH (rail up), dips LOW for `width` 6.67ns ticks after `pause` ticks. Pauses are swept lo..hi in `step` increments across the attempts. Internal mode only; requires no SWD and never halts the core.
- Anchor: the pulse fires from INSIDE the cmd byte's ACK slot (before the ACK SCL rise) via `i2c_bl_send_cmd_ackhook` — t=0 of the ROM's ~0.6us dispatch+`rdp_locked()`+verdict sequence. Post-frame hooks run ~400us too late (trailing dly()s).
- Bench findings (RDP1 mule, ~4500 shots total):
  - The gang power pins (GP10/11/12) ARE the rail source. Geometry determines the reachable dip depth: 1 sink vs 1 source (divider) floors at ~2.71V (50us ADC min-probe, width-independent); any zero-source pulse collapses the rail below BOR at ANY width (33ns -> BOR; no bulk capacitance on this board). Neither reaches the 2.1-2.28V corrupting band.
  - Zero ACKs across the full 0-100us post-ACK band at every geometry — consistent with the ROM analysis: the verdict latches ~0.6us after the cmd byte ACK, and at RDP1 a false-pass needs compare/control-flow corruption, which the open-loop PIO sink cannot deliver without ADC feedback (I2CGATE's hook has it, the PIO pulse doesn't).
  - I2CPULSE remains useful as a timing recon primitive; the ADC-feedback CPU hook (I2CGATE) is the depth-accurate primitive.

**`TARGET TIMEOUT [<ms>]`** - Get/set transparent bridge timeout
- Default: 50ms

#### Experimental (research — incomplete / unstable)

Investigation and proof-of-concept commands kept out of the main command list
(and out of the in-firmware `HELP`). They may change, fail, or be removed;
several are concluded research retained for reproducibility. Treat their output
as experimental.

**`TARGET GLITCH SHADOWSCAN [attempts]`** - Fast POR+dip timing pre-screen [STM32F4]
- Glitches POR + a voltage dip, then SWD-reads `FLASH_OPTCR` and logs any change from baseline (watching the RDP byte for `0xAA`).
- `attempts` default 5000 (clamped 1–500000).

**`TARGET GLITCH LPCBYPASS [count]`** - ADC-gated voltage glitch vs CRP-locked LPC [LPC]
- Glitch depth = `SET VMIN` (mV), dwell = `SET WIDTH` (cycles), both read from the glitch config.
- `count` default 1 (clamped 1–10000). Has guardrails added after a v1 bricked a Pico.

**`TARGET GLITCH ETSRECON [phases] [reps]`** - Equivalent-time power recon [STM32F401]
- Reconstructs a sub-ADC-sample power trace of the boot-ROM RDP-check window from many deterministic I2C repeats, to locate the RDP check in time. Fires no glitch.
- `phases` default 80 (1–400), `reps` default 300 (1–5000).

**`TARGET GLITCH ROMFPB`** / **`ROMFPBCTL`** - FPB-patch boot ROM RDP check, then exercise gated I2C bootloader commands [STM32F401]
- Research commands (concluded): bench result = FPB regs are wiped by BOR, so the patch cannot survive debugger detach; control proves halting the bootloader kills its I2C.

**`TARGET GLITCH ROMGADGET [variant | 0xADDR]`** - SRAM-boot stage2 -> boot-ROM gadget -> SWD recovery [STM32F401]
- Research command: uploads stage2 over SWD, brownout-dips (debug domain dies, SRAM survives), stage2 runs debugger-free and tries to read flash via boot-ROM code paths; SWD re-attach recovers markers/registers.
- `variant`: 0=control (ROM loop, SRAM source) 1=flash-plain 2=flash+KEYR-unlock 3=FPB reader-trick 4=fetch-probe 5=data-read. `0xADDR` = run the fetch-probe at that ROM address.
- Unknown variant/address prints `ERROR`. Bench result (RDP1 mule): all ROM/flash fetches and data reads bus-fault from SRAM boot — gadget premise dead; not yet RDP0-controlled.

**`SWD LEAKPROBE <addr>`** - Flash-read-leak probe [STM32]
- MEM-AP read of a (possibly RDP-blocked) address, capturing the raw data phase + RDBUFF + sticky-error state atomically (no `swd_clear_errors()` in between); baselines with a known SRAM read first so a leak is distinguishable from stale pipeline data.
- `addr` required; missing/invalid prints `ERROR: Usage: SWD LEAKPROBE <addr>`. See `RDP1_DEBUG_MATRIX.md`.

#### ChipSHOUTER Control

Built-in UART control for NewAE ChipSHOUTER EMFI tool.

**`CS ARM`** - Arm ChipSHOUTER
- Prepares ChipSHOUTER for firing
- Required before pulses can be generated

**`CS DISARM`** - Disarm ChipSHOUTER
- Safety disarm ChipSHOUTER
- Prevents accidental pulses

**`CS FIRE`** - Manually fire ChipSHOUTER
- Triggers single electromagnetic pulse
- ChipSHOUTER must be armed first

**`CS STATUS`** - Get ChipSHOUTER status
- Queries voltage, armed state, and configuration
- Returns UART response from ChipSHOUTER

**`CS VOLTAGE [<150-500>]`** - Set/get ChipSHOUTER voltage (V)
- Configure pulse voltage; valid range 150-500 V (out-of-range is rejected)
- Example: `CS VOLTAGE 250`

**`CS PULSE [<80-1000>]`** - Set/get ChipSHOUTER pulse width (ns)
- Configure pulse duration in ns; valid range 80-1000 (out-of-range is rejected)
- Ignored in HW-trigger mode (the output follows the GP2 trigger pulse width)
- Example: `CS PULSE 160`

**`CS TRIGGER HW <HIGH|LOW>`** - Set hardware trigger mode
- Configures ChipSHOUTER to trigger on glitch output pin
- `HIGH` - Active high trigger (pin idles low with pull-down)
- `LOW` - Active low trigger (pin idles high with pull-up)
- Example: `CS TRIGGER HW HIGH`

**`CS TRIGGER SW`** - Set software trigger mode
- ChipSHOUTER fires when interrupt routine calls `CS FIRE`
- Disables hardware trigger input

**`CS RESET`** - Reset ChipSHOUTER
- Clears errors and reinitializes ChipSHOUTER
- Verifies error state is cleared

**`CS FAULTS`** - Get ChipSHOUTER fault status
- Query current fault conditions

**`CS HVOUT`** - Get ChipSHOUTER HV output status
- Query high voltage output state

#### SWD Debug Interface

Bit-banged SWD (Serial Wire Debug) for ARM Cortex-M targets. Supports connecting, reading/writing registers and memory, and STM32-specific operations like RDP readout and option byte inspection.

**`SWD CONNECT`** - Connect to target via SWD
- Performs line reset + JTAG-to-SWD switch sequence
- Reads and displays DPIDR on success
- Energises the target first (SWD READ/WRITE/HALT auto-connect and do the same), so no separate `TARGET POWER ON` is needed

**`SWD CONNECTRST`** - Connect under reset
- Holds nRST, connects via SWD, halts core, releases nRST
- Required for modifying option bytes on RDP-protected targets

**`SWD IDCODE`** - Identify connected target
- Reads DPIDR, CPUID, and STM32 debug ID code
- Decodes ARM part number and STM32 device variant
- A failed CPUID/DBG_IDCODE read (e.g. the AP racing the target's bus right
  after a plain connect) now reports `ERROR: Could not read CPUID/debug
  registers` instead of printing blank `0x00000000` values as success

**`SWD DISCONNECT`** - Detach cleanly from target
- Powers down the debug domain and releases SWD pins; preferred cleanup between
  campaigns (leaving debug attached can hold the target's debug domain up)

**`SWD SCAN`** - Enumerate the DAP (Access Ports + CoreSight ROM table)
- Reads each Access Port's IDR, then walks each MEM-AP's CoreSight ROM table and
  names the debug components (SCS, DWT, FPB/BPU, ITM, TPIU, ETM) by their debug
  base address (plus raw part number).
- SWD-only — JTAG is not required; it would only add boundary-scan / multi-TAP.
- Enumerates only **CoreSight debug** blocks; application peripherals (USART/I2C/
  GPIO) have no ID registers and don't appear — those come from the family memory map.
- Works on a **locked (RDP1)** target: the debug topology reads even when flash/SRAM
  MEM access is blocked (verified on STM32F401 at RDP0 and RDP1).

**`SWD HALT`** / **`SWD RESUME`** - Halt/resume target core
- Uses DHCSR debug register to control execution
- Required before register reads or SRAM writes

**`SWD REGS`** - Read core registers
- Displays r0-r15, xPSR, MSP, PSP while halted

**`SWD STEP [n]`** - Single-step n instructions (default 1)
- Core must be halted; masks interrupts during the step. Reports pc/xPSR after.

**`SWD ROMREAD <flash_addr> <len>`** - F401 boot-ROM gadget flash-dump probe
- Attempts to dump flash by single-stepping the F401 boot ROM's own read gadget
  (`0x1FFF0550: ldrb r0,[r5],#1`), which sits *after* the ROM's software RDP check.
- **Bench result: blocked at RDP1.** The boot ROM (0x1FFF0000) is walled off the
  debug port exactly like flash — AHB-AP reads fault and the CPU won't execute ROM
  when PC is redirected there by SWD. The command self-diagnoses this and reports
  it. Only usable where the ROM is debug-accessible (RDP0). The ROM's trusted flash
  read is reachable only via genuine (non-debug) boot flow, i.e. the VCAP glitch.

**`SWD FILL <addr|region> <value> [n] [ERASE]`** - Fill memory with pattern
- Fills n words (default: full region for aliases, 1 for raw address)
- Flash addresses auto-detected — requires ERASE keyword to confirm page erase
- Examples: `SWD FILL SRAM DEADBEEF 16`, `SWD FILL 08000000 CAFEF00D 8 ERASE`

**`SWD FLASH ERASE <page>`** - Erase a flash page

**`SWD OPT`** - Read option bytes
- Displays all option registers for the selected STM32 family

**`SWD RDP`** - Read RDP (readout protection) level
- Requires TARGET set to an STM32 family
- Returns level 0, 1, or 2

**`SWD RDP SET <0|1>`** - Set RDP level
- Setting to 0 triggers mass erase on most families
- Level 2 is refused (permanent and irreversible)

**`SWD READ <addr> [n]`** - Read memory (hex dump format)
**`SWD READ FLASH|SRAM|BOOTROM [n]`** - Read memory region (default: full)
**`SWD READ DP|AP <addr>`** - Read debug/access port register
- Examples: `SWD READ SRAM`, `SWD READ 20000000 16`, `SWD READ FLASH 64`

**`SWD REGS`** - Read core registers
- Displays r0-r15, xPSR, MSP, PSP while halted

**`SWD RESET`** - Pulse nRST for 100ms
**`SWD RESET HOLD`** - Assert nRST (hold target in reset)
**`SWD RESET RELEASE`** - Release nRST

**`SWD WRITE <addr> <value> [ERASE]`** - Write memory with auto-verify
**`SWD WRITE FLASH|SRAM <value> [ERASE]`** - Write to region base address
**`SWD WRITE DP|AP <addr> <value>`** - Write debug/access port register
- All writes read back and verify
- Flash addresses auto-detected — requires ERASE keyword to confirm page erase

**`SWD SNAPSHOT [sram_addr] [sram_len]`** - Diffable state capture
- Captures core regs + SCB fault status + key peripherals + an SRAM window; fault-tolerant (a blocked address prints FAULT and recovers the DP), so it reads identically at RDP0 and RDP1.
- Defaults: `sram_addr` 0x20000000, `sram_len` 256 (clamped to 4096). See `RDP1_DEBUG_MATRIX.md`.

**`SWD BPTEST`** - FPB breakpoint self-test
- Connects + halts (no reset, so IWDG doesn't interfere), freezes watchdogs, then tests the software BKPT instruction, a DWT PC-match hardware breakpoint, and boot-ROM equivalent timing via the ADC shunt.

#### JTAG Debug Interface

Bit-banged JTAG for scanning and identifying devices. Shares clock and data pins with SWD (active one at a time).

**`JTAG RESET`** - Reset TAP state machine
- Drives TMS high for 5+ clocks to reach Test-Logic-Reset

**`JTAG IDCODE`** - Read device IDCODE
- Resets TAP and shifts out 32-bit IDCODE from DR

**`JTAG SCAN`** - Scan chain for devices
- Detects number of devices and reads their IDCODEs

**`JTAG IR <value> [bits]`** - Shift instruction register
- Default: 4 bits

**`JTAG DR <value> [bits]`** - Shift data register
- Default: 32 bits

**`JTAG TEST`** - Diagnostic self-test
- Prints the JTAG pin map (TRST=GP15, TCK=17, TMS=18, TDI=19, TDO=20, RTCK=21), adaptive-clocking (RTCK) availability, and current TDO/RTCK states, then exercises a 4-bit IR shift (IDCODE) and a 32-bit DR shift.

##### ADIv6 JTAG-DP (ARM ADIv6 / DPv3 debug ports)

For ARM targets whose debug port is a JTAG-DP (IR length 4) and does not speak
SWD: bring the DP up, enumerate the APs, and read/write target memory through a
MEM-AP. All transfers use the 35-bit JTAG-DP DPACC/APACC scan with WAIT retry.

**`JTAG DPINIT`** - Reset the TAP, read TAP IDCODE + DP IDR, and request the
debug power domains (writes CTRL/STAT `0x50000000`). Reports whether the power
ACK bits came up — while they are down, AP reads return junk.

**`JTAG PROBE`** - One-shot discovery: run `DPINIT`, read the DP `BASEPTR` to
find the *root* CoreSight ROM table (rather than assuming a fixed MEM-AP base),
then walk it and identify every component — naming trace/debug blocks by
`DEVTYPE` and well-known parts by part number. For each MEM-AP it prints
`DeviceEn` and the debug-ROM pointer, and descends *through* an enabled MEM-AP
(`DeviceEn=1`) into its memory-mapped ROM to reach the CPU debug block
(`DEVTYPE 0x15`). When a MEM-AP reports `DeviceEn=0`, the core subsystem is
powered down or held in reset; release it (connect-under-reset / power its
application domain) and re-probe. Clears sticky errors as it goes.

**`JTAG CTRLSTAT`** - Read DP CTRL/STAT: the power-domain acks (top nibble) and
the sticky error flags.

**`JTAG ABORT`** - Clear the DP sticky error flags to recover after a failed
transfer, then re-read CTRL/STAT.

**`JTAG DEVICEEN [ap_base]`** - Read a MEM-AP CSW and print `DEVICEEN` (bit 6,
which enables memory accesses through the MEM-AP) and the raw CSW. Defaults to
MEM-AP `0x7c004000`. Run `JTAG DPINIT` first.

**`JTAG APREAD <ap_base> <reg_offset>`** - Read any AP register by full ADIv6
address (SELECT carries ADDR[31:4]; the scan's A[3:2] the low bits).

**`JTAG MEMREAD <addr> [ap_base]`** - Read a 32-bit word of target memory via
the MEM-AP (TAR + DRW). Requires CSW DeviceEn = 1.

**`JTAG MEMWRITE <addr> <val> [ap_base]`** - Write a 32-bit word via the MEM-AP.

**`JTAG MEMDUMP <addr> <nwords> [ap_base]`** - Block-read memory via the MEM-AP
with TAR auto-increment (up to 1024 words per call), re-arming TAR at each 1 KB
boundary. Output is hex lines terminated by `DUMP_END`.

**`JTAG DPRAW`** - Diagnostic. Issues three raw DPACC reads of DP IDR and prints
each 35-bit scan's raw value, ACK (bits `[2:0]`) and data (bits `[34:3]`). Use it
to inspect the ACK encoding and the read pipeline when bringing up a new DP — a
read's data appears on the *following* scan, so scan 1/2 should show DP IDR.

#### GRBL XY Platform Control

Built-in UART control for GRBL-based XY positioning platforms (CNC routers, laser cutters, etc.) useful for automated EMFI probe positioning.

**Note**: The system uses UART1 for both Target (GP4/GP5) and GRBL (GP8/GP9). Only one can be active at a time - switching between them reconfigures the UART automatically.

**`GRBL SEND <gcode>`** - Send raw G-code command
- Send any G-code directly to GRBL controller
- Example: `GRBL SEND G0 X10 Y10`

**`GRBL UNLOCK`** - Unlock alarm state
- Sends `$X` to clear GRBL alarm
- Enables movement without requiring homing

**`GRBL SET HOME`** - Set current position as home
- Sets current XY position as origin (0,0,0)
- Sends `G92 X0 Y0 Z0`

**`GRBL HOME [timeout_ms]`** - Move to home position
- Synchronous move to (0,0) coordinates
- Default timeout: 30000ms

**`GRBL AUTOHOME [timeout_ms]`** - Auto-home with limit switches
- Sends `$H` to trigger GRBL's homing cycle
- Requires limit switches configured on GRBL controller
- Default timeout: 60000ms

**`GRBL MOVE <X> <Y> [F] [timeout_ms]`** - Move to absolute position
- Synchronous move to specified XY coordinates
- Optional feed rate in mm/min (default: 300)
- Example: `GRBL MOVE 15 20` or `GRBL MOVE 15 20 500`

**`GRBL STEP <DX> <DY> [F] [timeout_ms]`** - Move relative distance
- Synchronous move by specified offset from current position
- Optional feed rate in mm/min (default: 300)
- Example: `GRBL STEP 5 -3` (move +5mm X, -3mm Y)

**`GRBL POS`** - Get current position
- Query current XYZ coordinates from GRBL
- Returns position in machine coordinates

**`GRBL RESET`** - Soft reset GRBL
- Sends Ctrl-X (0x18) to reset GRBL controller
- Use to recover from error states

##### Z axis (`GRBL Z ...`) — separate, setup-only

The Z axis lives on its own `GRBL Z` sub-command set, deliberately kept apart
from the XY `MOVE`/`STEP` commands (which take no Z argument). Z is only useful
during **initial probe setup** — lowering/raising the EMFI probe or needle over
the DUT — and is never needed during a sweep campaign, so confining it here
keeps a stray Z move from ever creeping into an XY sweep script. Same GRBL
controller, same shared UART1 (GP8/9); the controller's own config must have the
Z axis enabled. Default feedrate is a deliberately slow 100 mm/min for safe
descent.

**`GRBL Z MOVE <Z> [F] [timeout_ms]`** - Move Z to an absolute height
- Example: `GRBL Z MOVE 5` (go to Z=5mm) or `GRBL Z MOVE 2 50` (slow)

**`GRBL Z STEP <DZ> [F] [timeout_ms]`** - Move Z a relative distance
- Example: `GRBL Z STEP -0.5` (lower 0.5mm) / `GRBL Z STEP 1` (raise 1mm)

**`GRBL Z POS`** - Report current Z (and XY for context)

**`GRBL Z ZERO`** - Set the current Z as zero (`G92 Z0`); leaves the XY origin
untouched (unlike `GRBL SET HOME`, which zeroes all three axes)

#### External PSU Control (TENMA / Multicomp Pro 72-2540, Korad protocol)

Control an external programmable bench supply over serial, for precise
programmable target Vout/Iout and current limiting during voltage-sweep
campaigns — beyond what the onboard GP10/11/12 switching can do.

**`PSU VOLT <mV>`** - Set output voltage (0–30000 mV)
**`PSU CURR <mA>`** - Set current limit (0–5000 mA)
**`PSU ON` / `PSU OFF`** - Enable / disable the output
**`PSU STATUS`** - Read back Vout / Iout, CV/CC mode, and output state
**`PSU ID`** - Identify the PSU (connectivity check; sends `*IDN?`)
**`PSU BAUD [rate]`** - Show or set the PSU UART baud (default 9600; 1200–921600)
**`PSU RELEASE`** - Return GP10/11 to the target power group

- **UART:** UART1 routed to GP10 (TX) / GP11 (RX) at 9600 8N1 by default (the
  TENMA/Multicomp Pro native rate), using the RP2350 alternate funcsel — the same
  on-the-fly UART-config switching used for Target/GRBL. The rate is runtime-
  tunable with `PSU BAUD <rate>` (applied live if the UART is already claimed)
  for units set to a different baud.
- **Wiring:** the 72-2540's DB9 is true RS-232 (±12 V), so a **MAX3232** (or
  equivalent) transceiver is required between the DB9 and GP10/11. Alternatively
  use the unit's USB port via a USB-serial adapter.
- **Becomes the target supply when claimed:** a PSU command releases GP10/11 from the
  target power group and claims them. While the PSU holds them, `TARGET POWER
  ON/OFF/CYCLE` and the auto power-on at SYNC/CONNECT drive the PSU output, and
  `TARGET POWER INT` is refused until `PSU RELEASE`. Ensure `TARGET POWER OFF` before
  the first PSU command. See the power-modes table under `TARGET POWER`.
- **Coexists with the crowbar:** `TARGET POWER EXT` still works while the PSU is
  claimed — it only touches the GP12 crowbar gate — so the PSU can supply the target
  while the PIO crowbar glitches it.
- **Verified end-to-end on real hardware** (Pico → YL-97/MAX3232 → RS-232 DB9 →
  72-2540): `PSU ID` returns the unit identity, `VOLT`/`CURR` set and read back,
  `ON`/`OFF` drive the output with the correct STATUS decode, and the mutual-
  exclusion guard fires. Wiring note: the RS-232 DB9 needs **pin-5 GND common**
  to the converter.

## Typical Workflow

### 1. Basic Voltage Glitching

```bash
# Configure glitch parameters
SET PAUSE 1000      # 6.67µs before glitch
SET WIDTH 150       # 1µs glitch pulse
SET COUNT 1         # Single pulse (output on GP2/GP7)

# Set up trigger on GP3
TRIGGER GPIO RISING

# Arm and test
ARM ON
STATUS              # Verify configuration
```

### 2. UART-Triggered Glitching

```bash
# Set target type
TARGET LPC

# Enter bootloader
TARGET SYNC 115200 12000 300

# Configure UART trigger
TRIGGER UART 0D     # Trigger on '\r' (13)

# Configure glitch
SET PAUSE 500
SET WIDTH 100
ARM ON
TARGET SEND "R 0 516096"
```

### 3. ChipSHOUTER EMFI

```bash
# Configure ChipSHOUTER
CS VOLTAGE 250
CS PULSE 160
CS ARM

# Set up hardware trigger
CS TRIGGER HW HIGH

# Configure Raiden timing (output on GP2)
SET PAUSE 2000
SET WIDTH 200

# Trigger from GP3
TRIGGER GPIO RISING
ARM ON
```

### 4. STM32F1 RDP1 Bypass

Extract flash from an RDP Level 1 protected STM32F103 using voltage fault injection and FPB (Flash Patch and Breakpoint) redirect.

This attack is based on the original [stimpik](https://github.com/xobs/stimpik) research by Sean Cross (xobs), which demonstrated STM32F1 RDP bypass via voltage fault injection to achieve SRAM boot with memory retention. Raiden Pico's implementation improves on this by replacing the non-deterministic timing-based glitch (which requires many random attempts to hit the right moment) with a **deterministic approach** based on known ARM Cortex-M brown-out reset (BOR) behaviour at specific voltage thresholds. The `TARGET GLITCH SWEEP` command characterises the target's exact BOR threshold and SRAM retention window, meaning the subsequent attack glitch is calibrated to land in the proven-working voltage range every time — typically succeeding on the first attempt.

#### Tuning

If `TARGET GLITCH SWEEP` shows nRST being triggered at every threshold but no SRAM retention (all reads fail), the power rail capacitance is too low — the voltage drops below the BOR threshold too quickly for SRAM to retain its contents. Add decoupling capacitors (10-100µF) across the target VDD/GND to slow the voltage decay. Conversely, if nRST never triggers, the capacitance is too high and the voltage doesn't drop fast enough — reduce or remove external capacitors on VDD. The goal is a sweep that shows a range of thresholds where nRST fires AND SRAM contents are fully retained.

A healthy sweep on a well-decoupled STM32F103 looks like this — nRST fires at every threshold, SRAM is fully retained down to ~0.81V, and the BOR floor is found at ~0.76V where the first retention failure appears:

```
=== SRAM Retention Sweep Summary ===
Thresh(V)  Vmin(V)  Glitch(us)  NRST  BOR(V)  Retained
---------  ------   ----------  ----  ------  --------
  2.50V     0.76V       24       Y   0.76V  256/256
  2.42V     0.74V       18       Y   0.74V  256/256
  2.34V     0.74V       15       Y   0.74V  256/256
  2.26V     0.75V       15       Y   0.75V  256/256
  2.18V     0.75V       15       Y   0.75V  256/256
  2.10V     0.74V       15       Y   0.74V  256/256
  2.02V     0.75V       16       Y   0.75V  256/256
  1.94V     0.74V       15       Y   0.74V  256/256
  1.86V     0.74V       16       Y   0.74V  256/256
  1.78V     0.75V       16       Y   0.75V  256/256
  1.69V     0.74V       16       Y   0.74V  256/256
  1.61V     0.73V       16       Y   0.73V  256/256
  1.53V     0.75V       15       Y   0.75V  256/256
  1.45V     0.75V       15       Y   0.75V  256/256
  1.37V     0.74V       15       Y   0.74V  256/256
  1.29V     0.74V       15       Y   0.74V  256/256
  1.21V     0.75V       15       Y   0.75V  256/256
  1.13V     0.75V       16       Y   0.75V  256/256
  1.05V     0.75V       14       Y   0.75V  256/256
  0.97V     0.73V       15       Y   0.73V  256/256
  0.89V     0.74V       15       Y   0.74V  256/256
  0.81V     0.75V       14       Y   0.75V  256/256
  0.73V     0.73V       42       Y   0.76V  FAIL

BOR threshold: ~0.76V

Calibration saved: optimal threshold=0.81V
```

The calibration saves **one step up from the lowest still-retaining row** — the brief-overshoot operating point that cold-boots cleanly instead of lingering below the retention floor and wiping SRAM — and passes it automatically to `TARGET GLITCH BYPASS`/`PAYLOAD` for the attack glitch. (The capture above predates the one-step-up change, so it shows the lowest row, 0.81V, selected directly.)

#### Wiring

| Pico GPIO | STM32 Pin | Function |
|-----------|-----------|----------|
| GP4 | PA10 (USART1 RX) | Bootloader/bypass TX |
| GP5 | PA9 (USART1 TX) | Bypass RX (flash dump data) |
| GP10/11/12 | VDD | Target power (ganged for current) |
| GP13 | BOOT0 | Boot mode select |
| GP14 | BOOT1 | Boot mode select |
| GP15 | nRST | Reset control |
| GP17 | SWCLK | SWD clock (payload upload) |
| GP18 | SWDIO | SWD data (payload upload) |
| GP26 | VDD | ADC voltage monitor (via divider) |
| GND | GND | Common ground |

#### How it works

1. **Calibrate**: `TARGET GLITCH SWEEP` ramps power down to find the brown-out reset (BOR) threshold voltage
2. **Upload**: Payload is written to SRAM via SWD — contains a NOP sled, FPB configuration (stage 1), and UART flash dump code (stage 2)
3. **BOOT0=HIGH, POR glitch**: Power is cut below BOR threshold then restored. The glitch causes a power-on reset while BOOT0 is held high, forcing SRAM boot. The NOP sled catches all possible SRAM entry points
4. **Stage 1**: Code configures FPB to redirect the reset vector fetch (address 0x04) to a remap table in SRAM containing stage 2's address, then signals ready via LED
5. **BOOT0=LOW, nRST pulse**: Pico sets BOOT0 low and pulses nRST. CPU resets into flash boot mode — RDP sees flash boot and allows flash reads. But FPB (preserved across reset) redirects the reset vector fetch to stage 2 in SRAM
6. **Stage 2**: Sends `RDP1` header + CPUID once, then streams the flash **one 16-byte chunk per host ACK** over USART1 at 115200 baud — the payload blocks on the host→target wire (GP4 → PA10) between chunks, so the host never overruns the Pico UART FIFO (this is what fixed the dropped tail past ~256 B that the old free-running stream suffered)
7. **Capture**: Pico ACKs until it has the requested number of bytes, then power cycles the target to stop the dump

#### Commands

```bash
# Check RDP level (should show Level 1)
SWD RDP

# Calibrate glitch threshold
TARGET GLITCH SWEEP

# Full flash dump (128KB for F103)
TARGET GLITCH BYPASS

# Partial dump (first 256 bytes, up to 50 attempts)
TARGET GLITCH BYPASS 50 256
```

#### Example output

```
RDP1 bypass: STM32F1, 872 byte payload -> 0x20000000, dumping 131072 bytes
Sweep calibrated threshold: 0.81V

[1] Uploading bypass payload to SRAM...
[SWD] Connected, DPIDR=0x1BA01477
    Payload uploaded and verified
[2] Setting BOOT0=HIGH, BOOT1=HIGH (SRAM boot mode)
[3] Power glitch for POR (threshold: 0.81V, max 20 attempts)...
  [1] Vmin=0.64V glitch=78us nRST=LOW
    POR triggered — stage 1 configuring FPB...
[4] Initializing UART RX (GP5, 115200, 8N1)...
[5] BOOT0=0 + warm nRST pulse to launch stage2 (FPB preserved -> redirect)...
[6] Receiving flash dump via UART...
    Header: RDP1
    CPUID: 0x411FC231 (Cortex-M3 r1p1)

=== RDP1 BYPASS — FLASH DUMP ===
Dumping 131072 bytes from 0x08000000 (ACK-paced)...
0x08000000: 00 50 00 20 09 04 00 08 ...
...
Dump complete: 131072 bytes received
OK: Target UART1 initialized on GP4 (TX), GP5 (RX) at 115200 baud
```

### 5. Finding a Glitch Window by Halting (halt-as-probe recon)

The workflow above injects a fault and searches for a window by trial and error. This campaign inverts that: instead of firing energy and hoping to land near a target instruction, **fire a debug halt and simply look**. A halt is a zero-width "glitch" — it injects nothing, so it can't corrupt the target — but frozen at a chosen offset from a deterministic trigger edge, it answers the one question every glitch campaign has to guess otherwise: *where is the CPU, relative to the instruction I want to corrupt, at each point in the window?*

The example: locating the RDP check that guards the STM32 bootloader's **Read Memory command (0x11)**, delivered over the **I2C boot interface** (see `TARGET GLITCH I2CGATE`/`I2CPROBE` above). On the wire, the sequence is fully deterministic — slave address, command byte, checksum, and the bus clock-stretch while the bootloader evaluates the command — so the edge at the end of the command frame is a trustworthy t=0. The same technique works for any target whose interesting instruction sits at a fixed offset from a repeatable trigger edge (a UART command byte, a GPIO pulse, a clock edge).

#### Phase 1 — Establish the deterministic anchor

The probe and the eventual glitch must share the same t=0, or the window map is meaningless. For the I2C bootloader, t=0 is the ACK of the command byte — the moment the target commits to processing the command:

```bash
# Reset target into the I2C bootloader and confirm the slave answers
TARGET I2C GET          # bootloader version + command list (proves entry + ACK path)
```

If you're mapping a UART target instead, the equivalent anchor is the TX edge of the command byte (see `TRIGGER UART`); the rest of this campaign is identical.

#### Phase 2 — Sweep the halt offset and record PC

Each probe cycle boots the target fresh (a halt wedges the bootloader's I2C slave — one boot per sample is the cost of clean data), sends the raw 0x11 command frame, waits exactly `delay_us`, then SWD-halts and dumps PC / xPSR plus the stacked exception frame:

```bash
# Control first: no command sent — baseline for what the core does idle
TARGET GLITCH I2CPROBE 1 999999

# Sweep the window: where is the PC at t+0us, t+50us, t+200us... after the frame
TARGET GLITCH I2CPROBE 5 0
TARGET GLITCH I2CPROBE 5 50
TARGET GLITCH I2CPROBE 5 200
TARGET GLITCH I2CPROBE 5 1000
TARGET GLITCH I2CPROBE 5 5000
```

Each sample prints `PC` / `xPSR`, or — if the core is in an exception — `EXC_RETURN`, the exception number, and the **stacked fault frame**: the faulted-at PC (the instruction the CPU was executing when the fault hit), LR, CFSR, and BFAR. That distinction is the payoff of halting instead of injecting: a faulted core tells you *both* where execution stopped and why.

Example output from the bench campaign (RDP1 mule):

```
I2CPROBE: halt mid-stretch, sweep PC at 50us after 0x11 cmd frame (5 samples)
  [1] EXC_RETURN=0xFFFFFFFE exc#=3 faulted-at PC=0x1FFF03E2 LR=0x1FFF0487 CFSR=0x00000101 BFAR=0x00000000
  ...
I2CPROBE: 5 samples — halt-fail 0, cmd-fail 0
  PC histogram:
    0xFFFFFFFE x5
```

#### Phase 3 — Read the map (and what it can rule out)

Interpret each bucket against the target's disassembly (the faulted-at PC from the stacked frame, not the live PC, is what you match against instructions):

- **PC = your target instruction or its compare branch** → you have a live window; the glitch (rail dip, EM pulse, clock glitch) must land at exactly that offset. Proceed to Phase 4.
- **PC = exception (`EXC_RETURN`)** everywhere, including the no-command control → the code you wanted to corrupt isn't running at all at any sampled point. On the bench F401 the core was **already HardFaulted at every delay (0µs–5ms), even with no command sent** — faulted on its own instruction fetch (`BFSR.IBUSERR`) inside the ROM's I2C wait loop — while the I2C slave hardware kept serving commands autonomously. The verdict being glitched is produced by slave hardware + pre-fault state, not by a CPU instruction during the window.
- **PC cycles between a small set of addresses** → a polling loop; the instruction of interest executes once per loop iteration, so the real window is (loop period / iterations), not the whole stretch.

This is the campaign's verdict function, and it's why halt-first is cheap: on the bench mule, Phase 3 *ended* the campaign. A rail-dip/EMFI sweep there would have burned thousands of shots corrupting a window with no check running in it. Note the asymmetry the probe exposed that pure glitching would never have surfaced: I2CGATE/I2CPULSE dips *did* change verdicts (47% corruption at RDP0) — but only by disturbing the hardware state machine, never by corrupting an executing instruction, because there wasn't one.

#### Phase 4 — Convert the window map into glitch parameters

If Phase 3 found a live window, the offsets where PC sits on the target instruction become the glitch sweep's pause range. The map is in microseconds from the same anchor the glitch engine fires from, so it transfers 1:1:

```bash
# Example: probe showed PC on the RDP compare at t+1.2us..t+2.1us after the ACK
# (150MHz ticks: 1.2us = 180 ticks, 2.1us = 315 ticks). Sweep that band with
# the ns-resolution I2C pulse engine (pauses in 6.67ns ticks, swept lo..hi):
TARGET GLITCH I2CPULSE 300 180 315 1 20
# ...or, for engines driven by SET PAUSE/WIDTH + ARM/GLITCH, step PAUSE across
# the window manually: SET PAUSE 180 -> GLITCH, SET PAUSE 181 -> GLITCH, ...
```

For the I2C path specifically, the ACK-slot-anchored pulse engine (`I2CPULSE`) and the ADC-feedback depth control (`I2CGATE`) already fire from this exact anchor; a positive Phase-3 result is precisely what would justify re-running those campaigns on a part whose check *is* CPU-executed (e.g. the F205/F427 targets in the Joe Grand/Wouters EMFI work — see TODO.md).

#### Method notes

- **Cost per sample is one boot.** Halting while the slave is clock-stretching wedges the bootloader, so every probe pays a fresh `target_power_cycle` + `i2c_bl_enter` + GET + warm-up. With POR (not nRST!) between samples — `C_DEBUGEN` survives nRST and would leave the core boot-held.
- **The halt itself perturbs nothing you're measuring** — PC, xPSR, and the stacked frame are frozen state — but *attaching* SWD can perturb peripherals; the control sample (no command) exists precisely to separate that from command-driven behavior.
- **Sampling bias is real**: SWD attach takes ~ms, so delays below ~50µs are approximations of "immediately after the frame." The bench sweep still resolved the question because the answer was constant (HardFault) across four orders of magnitude — a narrow live window would need the ns-resolution variant (halt via PIO/DMACC loop or EMFI-based single-shot freeze) instead.
- **Negative results are results.** An all-exception histogram is evidence about *where the verdict is actually computed* (CPU vs dedicated hardware state machine), which redirects the whole attack — on this bench it redirected from CPU-glitching toward slave-hardware state as the only remaining bypass surface.

## Heatmap Visualization Tools

The project includes Python scripts for automated XY scanning with real-time heatmap visualization.

[![Heatmap Screenshot](examples/heatmap_screenshot.png)](examples/heatmap_example.html)

### Live Heatmap (`glitch_heatmap.py`)

Run automated EM-glitch scans of a CRP-protected target with live web-based
visualization. The script drives the XY platform (Grbl), the ChipSHOUTER,
and the Pico glitcher in lockstep — each cell of the grid is hit with one
or more EM pulses while the target attempts an ISP read of flash. Each
shot's response is classified:

- **`normal`** — target replied with `rc=19 / CODE_READ_PROTECTION_ENABLED`.
  CRP held; glitch missed.
- **`effect`** — target perturbed: no reply, garbled reply, or any other
  unexpected error. The target was disrupted but CRP wasn't bypassed.
- **`glitch`** — target replied with real flash content (the BL READ
  succeeded). **CRP bypassed!** In the default dump mode the full flash
  range is saved to `dump_<ts>_x<X>_y<Y>_v<V>.bin` immediately, since the
  bypass may not repeat on the next attempt.

```bash
# Basic scan (25x25 grid, full window, default quickmap mode)
python3 glitch_heatmap.py

# Focused 5x5 window with 10 confirms per voltage
python3 glitch_heatmap.py --start 8 11 --end 12 15 --shots 10

# Reverse spiral starting from center
python3 glitch_heatmap.py --reverse --start-x 12 --start-y 12
```

Open http://localhost:8080 for the live UI:

- **Hit Rate grid**: green (0%) → red (100%), blue cell for any landed
  glitch.
- **Voltage grid**: dark blue (0 V) → red (500 V). In quickmap mode this is
  the settle voltage (lower = chip is more sensitive at this cell).
- **Left side bar**: shot count for the active cell (fills bottom→top).
- **Right side bar**: live CS voltage (fills bottom→top, shrinks if the
  voltage drops during a sweep).
- **Hover any cell** for tested-cell stats or live `IN PROGRESS` numbers
  on the active cell (shots done, running hit rate, current voltage, any
  glitch landings so far).

#### Scan modes

The script supports three scan strategies. Pick the one matching what
you're trying to learn about the target:

| Mode | Flag | What it does | Best for |
|---|---|---|---|
| **Quickmap** | *(default)* | At each position, drop the CS voltage by `CS_VOLTAGE_STEP` on the **first non-normal shot**. Re-test at the lower voltage. Position "settles" once we get `--confirm N` consecutive normals at one voltage, capped by `--shots N` total shots across all voltage levels. Each position always restarts at `CS_VOLTAGE` (500 V) so cells are mapped independently — no neighbour bias. | Quick exploration to find which positions are sensitive and roughly at what voltage. Cheap and fast — most positions resolve in a handful of shots. |
| **Slow sweep** | `--slow-sweep` | At each position, run all `--shots N` shots at the start voltage to get a real hit rate, then binary-search downward through voltage levels to find the threshold. Original legacy behavior. | High-confidence hit-rate maps when you want to know the per-cell rate at multiple voltages, not just the settle voltage. |
| **Fixed voltage** | `--fixed-voltage <V>` | Lock the CS voltage to V for every position. Take `--shots N` shots per cell at that voltage. No optimization, no drop. | Detailed maps at a known-good voltage (e.g. a threshold from a quickmap run). Same flow as the original behavior minus the optimizer. |

`--slow-sweep` and `--fixed-voltage` are mutually exclusive.

#### Output-mode flags

| Flag | Default | Effect |
|---|---|---|
| `--shots N` | 15 | Per-cell shot budget. Quickmap: total shots across all voltage levels (cap). Slow: shots per voltage level. Fixed: total shots per cell. |
| `--confirm N` | 5 | **Quickmap only** — consecutive `normal` results at one voltage needed to declare the cell settled. Smaller = faster but noisier; larger = more confident the voltage is safe. |
| `--no-dump` | off | Each shot only does a 4-byte test read instead of the full flash dump. Faster (`~0.5 s` per shot vs. `~2 s`) but you don't capture flash content on a successful glitch. Useful for discovery scans where finding *where* a glitch lands matters more than capturing the data. |
| `--dump-size <bytes>` | `0x7E000` (504 KB, LPC2468 user flash) | Bytes to attempt to dump on a successful glitch. The remaining 8 KB at the top of LPC2468 flash is the boot block and returns `rc=14`. |
| `--always-sync` | off | Re-`TARGET SYNC` before every shot (strict cycling). By default the script skips re-sync after a clean `normal` since the LPC bootloader stays in ISP-ready state — ~3× faster but assumes the previous shot didn't leave the chip in an unknown state. |

#### Window / position flags

| Flag | Default | Effect |
|---|---|---|
| `--start X Y` | `0 0` corner | Bottom-left corner of the scan window AND the spiral start point. |
| `--end X Y` | `24 24` corner | Top-right corner of the scan window. |
| `--start-x X` / `--start-y Y` | from `--start` | Override the spiral start point independently of the window. |
| `--x-min N` / `--x-max N` / `--y-min N` / `--y-max N` | from `--start`/`--end` | Restrict individual axes. |
| `--reverse` / `--forward` | forward | Direction of the spiral within the window. |
| `--trigger-byte HH` | `0D` | UART byte the PIO glitch trigger fires on. Default is `0x0D` (CR) — fires on the LPC echoing the `\r` at the end of our `R` command. |

#### Result classification on the UI

| CLI ticker | Result | Meaning |
|---|---|---|
| `.` | normal | rc=19 returned, CRP held |
| `!` | effect | Target perturbed, no clean rc |
| `+` | glitch | Read succeeded — bypass! Dump saved (unless `--no-dump`) |
| `S` | sync_fail | TARGET SYNC could not re-attach |
| `R` | cs_error | ChipSHOUTER fault; shot retried, doesn't count |
| `[NNNV]` | voltage drop | Quickmap mode dropped CS voltage to NNNV after a non-normal |

### CSV to Heatmap (`csv_to_heatmap.py`)

Regenerate heatmaps from CSV log files:

```bash
python3 csv_to_heatmap.py glitch_log_20251227.csv
```

### Example Output

See [examples/heatmap_example.html](examples/heatmap_example.html) for an interactive example heatmap with dual grids showing hit rate and threshold voltage across a 25x25mm scan area.

## Pin Configuration

### Default Pinout

- **GPIO 2** - Glitch output (default)
- **GPIO 4** - Target UART TX (bootloader/bypass)
- **GPIO 5** - Target UART RX (bootloader/bypass, also PIO monitored for UART triggers)
- **GPIO 15** - Target reset / nRST (active low)
- **GPIO 22** - `GLITCH_FIRED` — a **LOGIC marker that asserts at the trigger instant,
  *before* the PAUSE** (not the glitch itself). The glitch output (GP2/GP7) follows one
  `PAUSE` later, so **scoping GP22 → the glitch edge measures the actual PAUSE delay**.
  Every `ARM ON` / `ARM TRACE` drives it LOW. For the GPIO, I2C and manual (`GLITCH`)
  triggers it then **latches HIGH at the fire until the next ARM**. For the UART trigger it
  is a ~667 ns pulse per match. `STATUS` shows its level (`Fired (GP22): HIGH|LOW`).
  (The real fault injection is GP2/GP7 / the crowbar; GP22 is a monitor/trace signal.)

### Status LED (board-aware)

The heartbeat LED uses the SDK's `PICO_DEFAULT_LED_PIN`, so it follows the board:

- **Pico 2** (`BOARD=pico2`) - GP25 (onboard LED)
- **Pico 2 W** (`BOARD=pico2_w`) - no GPIO LED. The onboard LED is on the CYW43
  wireless chip, and GP25 is the CYW43 chip-select (WL_CS), so the firmware
  **no-ops the LED** rather than driving GP25. All glitching functions are
  unaffected; no wireless stack is pulled in.
- **Olimex RP2350-XXL** (`BOARD=xxl`) - whatever LED pin the board header defines.

Build for the W with `cmake -S . -B build -DBOARD=pico2_w`.

### ChipSHOUTER Connection

- **GPIO 0** - ChipSHOUTER UART TX
- **GPIO 1** - ChipSHOUTER UART RX
- **GPIO 2** - Hardware trigger output (connects to ChipSHOUTER trigger input)

### GRBL XY Platform Connection

- **GPIO 8** - GRBL UART TX (UART1 alternate function)
- **GPIO 9** - GRBL UART RX (UART1 alternate function)

**Note**: GRBL uses UART1, shared with the Target UART (GP4/GP5) and the PSU (GP10/11) — see
[Hardware UART sharing](#hardware-uart-sharing). Commands auto-switch in both directions: a
Target/bootloader command after a GRBL command auto-reclaims UART1 to GP4/5 and prints
`OK: UART1 reclaimed from GRBL for Target (GP4/5)`. No manual `TARGET SYNC` is needed after GRBL.

### Hardware UART sharing

The RP2350 has two UART peripherals; Raiden routes each to several pin pairs:

| UART | Owner | Pins | Line settings | Takes the UART |
|---|---|---|---|---|
| UART0 | ChipSHOUTER | GP0/GP1 | 115200 8N1 | always (only owner) |
| UART1 | Target | GP4/GP5 | SYNC baud, 8E1 (STM32) / 8N1; console via `TARGET BAUD/FORMAT` | any target UART command |
| UART1 | GRBL | GP8/GP9 | 115200 8N1 | any `GRBL` command |
| UART1 | PSU | GP10/GP11 | `PSU BAUD` (9600) 8N1 | **borrowed** per PSU transaction, then handed back |

One peripheral has one baud/format/FIFO, so ownership is arbitrated (`src/uart_mux.c`):
- Claiming a UART detaches the previous owner and **parks its pins** — they are never left
  selected to the UART (a selected TX keeps transmitting; a selected RX keeps feeding the
  shared receiver). Target/GRBL pins park as inputs; the PSU TX parks driven HIGH (idle)
  into the MAX3232.
- Each owner's line settings are stored and re-applied whenever it gets the UART back.
- The PSU only **borrows** UART1 for each command/query and hands it back with the previous
  owner's settings and IRQ restored, so `TARGET POWER` routed to the PSU in the middle of a
  target session (e.g. the power cycle in `TARGET SYNC`) is invisible to the target link.
- `STATUS` shows the current owner of each UART (`== UARTs ==`).
- The I2C bootloader (bit-banged on GP4/5) releases UART1 from the target first.
- Adding another owner or alternate pair: see `include/uart_mux.h`. Several RP2350 UART
  alternates collide with pins in use (GP12 crowbar gate, GP13/14 BOOT0/1, GP16 ARMED,
  GP17 SWCLK).

**CNC3018 Woodpecker controller wiring** (offline controller 8-pin header):
- Pico GND → controller pin 3 or 4 (GND)
- Pico GP8 (TX) → controller pin 8 (RX)
- Pico GP9 (RX) → controller pin 6 (TX)

### STM32 Attack / RDP Bypass

- **GPIO 10/11/12** - Target Power (ganged, **boot default OFF**, 12mA drive each) — *INTERNAL power mode*
  - GP10/11 double as the **external PSU UART1** (via `PSU` commands, needs a MAX3232); exclusive with the power group, but the EXTERNAL-mode GP12 crowbar gate coexists
- **GPIO 13** - BOOT0 control
- **GPIO 14** - BOOT1 control
- **GPIO 15** - nRST (shared with Target Reset)
- **GPIO 22** - Glitch fired / trace trigger signal (PIO output)
- **GPIO 26** - ADC power monitor (voltage sense for glitch detection)
- **GPIO 27** - ADC shunt current monitor (trace capture via ADC1)

#### Target wiring — STM32F407 "F4VE" board (JL-32), 20-pin ARM JTAG

Bench wiring for the SRAM-boot FPB RDP1 bypass against an STM32F407VET6 F4VE board.
SWDIO/SWCLK/**nRST**/GND all come off the board's **20-pin ARM JTAG header** (pin 1 is
marked); USART1, BOOT0/1 and power come off the GPIO headers. The payload is F4-generic
(USART1 **PA9** TX, HSI 16 MHz, load `0x20000000`, SP `0x20005000`) — identical to the
F411 Black Pill flow, only the target pin access differs.

```
  Raiden Pico (RP2350)                 STM32F407VET6  "F4VE"
  ────────────────────                 ─────────────────────
  GP18  SWDIO  ──────────────────────▶ JTAG pin 7   (TMS/SWDIO = PA13)
  GP17  SWCLK  ──────────────────────▶ JTAG pin 9   (TCK/SWCLK = PA14)
  GP15  nRST   ──────────────────────▶ JTAG pin 15  (nSRST)        ← warm-reset launch
  GND          ══════════════════════  JTAG pin 20  (any even pin = GND)

  GP5   UART RX ◀───────────────────── PA9   (USART1_TX)   GPIO header  ← stage-2 exfil
  GP4   UART TX ─────────────────────▶ PA10  (USART1_RX)   GPIO header  ← bootloader cmds
  GP13  BOOT0  ──────────────────────▶ BOOT0  (pull the B0 jumper, drive the MCU side)
  GP14  BOOT1  ──────────────────────▶ PB2    (BOOT1)      GPIO header
  GP10 ┐
  GP11 ┤ 3V3  ──────────────────────▶ 3V3 rail  (ganged supply/brownout — USB DISCONNECTED)
  GP12 ┘       (POWER_MASK, INTERNAL mode: 3×12 mA, tied together at the target rail)
  GP26  sense  ──────────────────────▶ 3V3 rail  (ADC dip sense)
```

Standard 20-pin ARM JTAG pinout (odd row): `1` VTref(3V3) · `3` nTRST · `5` TDI ·
`7` SWDIO · `9` SWCLK · `11` RTCK · `13` SWO · `15` **nSRST** · `17` NC · `19` VCC.
All even pins (`4`–`20`) are GND; `2` is VCC.

Board-specific notes (differ from the F411 Black Pill):

- **Power is the ganged GP10/11/12 group** (INTERNAL mode, `POWER_MASK`, 3×12 mA) — tie all
  three together into the 3V3 net; GP10 alone can't source/sink the rail and the PIO dip
  expects the full group. Inject with **USB disconnected**: the onboard AMS1117 regulator (and
  USB-5V) will hold the rail up and defeat the brownout POR. Do **not** power through JTAG
  pin 1 (VTref) — keep the brownout on the real 3V3 net.
- **VDDA + two VCAP caps add rail capacitance**, so the sweep threshold/off-time will not
  match the F411's 1.29 V / ~98 µs — let the sweep auto-calibrate (allow a wider range).
- **Keep both VCAP caps** (2.2 µF each, LQFP100 F407) — BYPASS needs large VCAP for SRAM
  retention through the launch POR.
- **No PC13 LED** on this board (LEDs are elsewhere), so there is no blink tell — the liveness
  signal is the in-band `STAGE1/STAGE2-DETECT` UART markers on PA9, which is all the attack needs.
- **No onboard ST-LINK** — nothing to isolate; the Pico is the only debugger.

Verify `GP15→nRST` is live before touching RDP: `TARGET REBOOT` / `TARGET SYNC` must *actually
sync* the bootloader, not merely print "reset executed" (the firmware prints that even when nRST
is unwired — a known trap).

### EXTERNAL Power / Crowbar Mode

When the GP10/11/12 group is switched to EXTERNAL mode (`TARGET POWER EXT`), the
three pins are re-tasked (they are mutually exclusive with INTERNAL power-source use):

- **GPIO 10** - Supply enable (driven by `TARGET POWER ON/OFF/CYCLE`; active HIGH)
- **GPIO 11** - Reserved spare (driven LOW)
- **GPIO 12** - **Crowbar gate** — PIO-driven, emits the same glitch waveform as GP2 (same
  WIDTH/GAP/COUNT timing) for any trigger type, generated by a second pulse-generator state
  machine fired from the same trigger as GP2.
  Polarity is selectable: `AHIGH` = assert HIGH / idle LOW (low-side N-FET, default);
  `ALOW` = assert LOW / idle HIGH (high-side P-FET). The gate sits at its de-asserted idle
  level at boot, while disarmed, and on disarm — so a wrong/floating idle can't clamp the rail.
  Driven at 12mA with fast slew for clean ns-scale edges into the gate driver.

With the external PSU in use, GP10/11 carry its UART instead (the PSU is then the
supply, switched with `PSU ON/OFF`); the GP12 crowbar gate is unaffected.

#### Crowbar switch (recommended starting circuit — not yet bench-verified)

A GPIO cannot charge a power-MOSFET gate fast enough for the ~25–35 ns pulses that
core-rail crowbar glitching uses (an AO3400-class FET needs ~6 nC; a pin gives
>100 ns edges). Put a gate driver between GP12 and the FET:

```
             +5V (Pico VBUS, pin 40)
                │
             1µF + 100nF to GND (at the driver)
                │
GP12 ──100Ω──┬──IN+ ┌───────────┐
(pin 16)     │      │ UCC27517A │ OUT ──4.7Ω──┬── G ┐
            10k  ┌─ IN−         │             │     │ Q1 AO3400A / IRLML6344 (N-FET)
             │   │  └─────┬─────┘            10k    D ── target rail (e.g. VCAP)  ≤1 cm
            GND GND      GND                  │     S ── target GND               ≤1 cm
                                             GND
Pico GND ══════ target GND   (short, heavy — crowbar current return path)
```

- Non-inverting driver → use `TARGET POWER EXT AHIGH`.
- The 10k on the driver input holds the FET off while the Pico resets (GP12 floats);
  the 10k on the gate holds it off if the driver is unpowered. 4.7Ω (0–10Ω) damps ringing.
- Mount driver + FET on the target, at the rail pin and its ground pad. Only the GP12
  signal wire may be long. No breadboard in the drain/source loop.
- Verify on a scope with the drain disconnected first (`scripts/crowbar_scope_test.py`),
  then with the rail connected — see the probe plan in the script header.

GP2 stays the polarity-aware glitch/trigger output throughout, so an external glitcher
(e.g. ChipSHOUTER) and the crowbar gate can be driven from the same trigger.

#### The crowbar requires EXTERNAL mode — INTERNAL is prohibited (Pico/FET protection)

A crowbar shorts the rail to ground. That is only safe when the rail is powered by an
**external** supply (bench PSU / load switch), which EXTERNAL mode assumes. **Never run a
crowbar in INTERNAL mode:**

- **GP2-driven crowbar in INTERNAL** shorts the rail *while GP10/11/12 are sourcing it* —
  a dead short straight through the RP2350 output drivers (≈ tens of mA per pin, bounded
  only by the pins' on-resistance). A single short pulse survives; a stuck-on gate, a
  reset-while-armed, or a tight burst makes it a sustained short that damages the pins.
  The firmware gives GP2 **no interlock** (GP2 fires in every mode), so this is prohibited
  by rule, not by code — **do not wire a crowbar to GP2.**
- **GP12-driven crowbar in INTERNAL** is also unsafe: INTERNAL re-tasks GP12 as a ganged
  power output driven HIGH, which latches a non-inverting gate **on** → sustained short of
  the external rail. The firmware already refuses to *fire* the GP12 crowbar outside
  EXTERNAL, but it cannot know a FET is attached, so switching to INTERNAL on a
  crowbar-wired bench is an operator error to avoid.

Keep a crowbar bench in **EXTERNAL** at all times; rest it de-energized (`TARGET POWER OFF`,
which idles the GP12 gate de-asserted), never in INTERNAL.

#### PSU current limit — set it before firing (backstop protection)

Set the external supply's current limit *below the FET's safe sustained current and above
the target's real draw*, so a stuck-on short folds the PSU back to CC (harmless) instead of
feeding a dead short. The PSU is too slow to source the nanosecond crowbar peak anyway (that
comes from the rail/output capacitance), so a modest limit does not weaken the glitch — it
only caps the sustained-fault case. When the PSU is Pico-driven, `PSU VOLT <mV>` + `PSU CURR
<mA>` set it; when it's USB-driven, dial the same limit in by hand.

Rule of thumb: `ILIM ≈ 1.5–3 × measured idle draw`, capped at the FET's safe sustained
current, and never so low the rail can't recharge between shots at your rep rate. Examples
(3.3 V STM32 target, AO3400-class FET):

| Target powered | `PSU VOLT` | `PSU CURR` | Why |
|---|---|---|---|
| Bare F401 MCU VDD (isolated) | `3300` | `100` | ~20–40 mA draw; 100 mA stuck-on short ≈ 0 W in the FET |
| Whole Nucleo board at 3V3 | `3300` | `250` | board + LEDs + regulator quiescent |
| Larger / higher-draw target | match rail | `1.5–3×` idle | keep ≤ FET safe sustained (e.g. ≤ ~500 mA for SOT-23) |

Note the **crowbar node vs the supplied node** can differ: on an F401 you feed **VDD at
3.3 V** (so `PSU VOLT 3300`) but may crowbar **VCAP** (the internal ~1.2 V core LDO output).
Then the PSU limit protects the VDD feed, and the VCAP short is additionally bounded by the
F401's own internal LDO. `SET WIDTH` small and a low rep rate keep both the FET and the
average PSU current comfortable.

### SWD/JTAG Debug Interface

- **GPIO 15** - nRST / TRST (shared with Target Reset)
- **GPIO 17** - SWCLK / TCK
- **GPIO 18** - SWDIO / TMS
- **GPIO 19** - TDI (JTAG only)
- **GPIO 20** - TDO (JTAG only)
- **GPIO 21** - RTCK (JTAG adaptive clocking, optional)

**Note**: SWD and JTAG share GP17/GP18. Use one interface at a time.

## Architecture

### PIO State Machines

Raiden Pico uses the RP2350's PIO for precise timing-critical operations only:

- **PIO0 SM0** - GPIO edge detection for trigger input
- **PIO0 SM1** - Glitch pulse generation (GP2 normal / GP7 inverted), cycle-accurate
- **PIO0 SM2** - UART RX decoder for byte-matching triggers (GP5); also the IRQ-trigger helper for manual `GLITCH`
- **PIO0 SM3** - Crowbar gate pulse generator (EXTERNAL mode, GP12) — a second copy of the glitch pulse program, fired from the same trigger as GP2
- **PIO1 SM0** - Clock generator (manual clock output / clock-boost)

### Hardware Peripherals

Non-timing-critical communications use standard hardware peripherals which can be shared by using alternate pin configs, 
effictively increasing the hardware UART capability from 2 to 8:

- **UART0** (GP0/GP1) - ChipSHOUTER communication (115200 baud)
- **UART1** (GP4/GP5) - Target device communication (configurable baud)
- **UART1** (GP8/GP9) - GRBL XYZ platform control

### Interrupt-Driven Design

- Target UART triggers are detected by PIO and generate IRQs
- Glitch execution happens in interrupt context for minimal latency
- Non-blocking UART reads prevent missed triggers

## Troubleshooting

### Target bootloader sync fails

LPC ISP sync typically requires 1-2 retries. Use `TARGET SYNC` which includes automatic retry logic:
```bash
TARGET LPC
TARGET SYNC 115200 12000 300
```

### No glitches generated

Check the following:
1. Is system armed? (`ARM ON`)
2. Is trigger configured? (`STATUS` to verify)
3. For GPIO triggers, is signal connected?
4. For UART triggers, is target sending data? (`DEBUG ON` to monitor)

### ChipSHOUTER not responding

1. Verify UART connection (GPIO 0/1)
2. Check baud rate (should be 115200)
3. Use `CS RESET` to reinitialize
4. Check with `CS STATUS`

### Serial device doesn't appear after flashing

If `/dev/ttyACM0` (or similar) doesn't appear after flashing, the pico-sdk may not have been installed correctly. This typically happens when git submodules weren't initialized after cloning:

```bash
cd /path/to/pico-sdk
git submodule update --init --recursive
```

Then rebuild and reflash the firmware.

## Technical Details

- **System Clock**: 150 MHz
- **Timing Resolution**: 6.67 ns (1 clock cycle)
- **UART Baud Rates**: Up to 921600 (configurable)
- **Glitch Width Range**: 3 cycles to 2^32 cycles (20ns to 28.6 seconds); gap minimum 4 cycles
- **Trigger→glitch pipeline offset**: per-trigger-path, bench-calibrated so the glitch
  fires exactly `PAUSE` cycles after the GLITCH_FIRED (GP22) marker on every path.
  - Offsets (cycles, signed): I2C `+14`, GPIO `+10`, UART `-152`. A positive offset is
    subtracted from PAUSE (compensates pipeline lag); a negative offset is added (the
    PIO-decoder GP22 marker lags the countdown start on that path).
  - All three bench-verified on a Rigol MSO7014 (RAW samples + interpolated 1.5V crossing)
    against an F401: GP22→first-edge lands within ~1 cycle of `PAUSE` on every path —
    I2C +0.6ns, GPIO +0.8ns, UART +2.0ns (flat across PAUSE 300/600/900).
  - Manual `GLITCH` (TRIGGER NONE) is not offset-compensated: GP22→first edge = `PAUSE` + 10
    cycles (scope-measured).
  - **`PAUSE 0` = no pause**: fires at minimum latency; the offset is not applied.
  - **A non-zero `PAUSE` below a positive offset is rejected** (ERROR) at `SET PAUSE` and
    at `ARM ON` — it could not be compensated and would silently clamp to minimum latency.
    Use `PAUSE 0` or `PAUSE >=` the offset (e.g. for the I2C path, `PAUSE >= 14`).
  - Example (I2C, offset 14): `SET PAUSE 300` → glitch at 300 cycles (2.00µs) after GP22.

> ⚠️ **PAUSE TIMING CHANGED vs v0.23 — existing scripts may be affected.** v0.23 (and
> earlier) applied a single flat 18-cycle compensation (`PAUSE − 18`) to **every** trigger
> path, so the glitch did **not** land exactly `PAUSE` cycles after GP22. This release
> calibrates each path individually. **For the same `SET PAUSE` value, the glitch now fires
> LATER by:** I2C **+4 cyc (+27ns)**, GPIO **+8 cyc (+53ns)**, UART **+170 cyc (+1134ns)**.
> To reproduce your old v0.23 timing exactly, **reduce `PAUSE`** by `18 − offset`: subtract
> **4** (I2C), **8** (GPIO), or **170** (UART) cycles. New scripts need no adjustment — just
> set `PAUSE` to the delay you actually want after GP22. (Also note the new lower-bound
> rejection above: UART is unaffected — its negative offset has no lower bound — but a tiny
> non-zero I2C/GPIO `PAUSE` below the offset now errors instead of silently clamping.)

## Safety Considerations

⚠️ **WARNING**: Fault injection can permanently damage hardware.

- Always verify glitch parameters before arming
- Start with conservative settings (longer pause, shorter width)
- Use `GLITCH` command to test before enabling triggers
- Keep target voltage within safe operating range
- ChipSHOUTER can generate high electromagnetic fields - follow device safety guidelines

## Development

### Building

```bash
export PICO_SDK_PATH=/path/to/pico-sdk
mkdir build && cd build
cmake ..
make -j4
```

### Project Structure

```
raiden-pico/
├── src/           - C source files
├── include/       - Header files
├── build/         - Build artifacts
├── CMakeLists.txt - Build configuration
└── *.md          - Documentation
```

## License

This project is for hardware security research and educational purposes. Use responsibly and only on hardware you own or have permission to test.

## References

- [Stimpik](https://github.com/xobs/stimpik) by Sean Cross (xobs) - Original STM32 RDP bypass via voltage fault injection. The SRAM retention sweep, power glitch approach, and BOR detection techniques in Raiden Pico are based on stimpik's pioneering research. See [STM32F1 RDP1 Bypass](#4-stm32f1-rdp1-bypass) for details on how Raiden Pico extends this with deterministic glitch calibration.
- [RP2350 Datasheet](https://datasheets.raspberrypi.com/rp2350/rp2350-datasheet.pdf)
- [ChipSHOUTER Documentation](https://chipshouter.readthedocs.io/)
- [Pico SDK Documentation](https://www.raspberrypi.com/documentation/pico-sdk/)

## Contributing

Contributions welcome! This project is maintained at https://github.com/AdamLaurie/raiden-pico

---

**Raiden Pico** - Precision fault injection for hardware security research

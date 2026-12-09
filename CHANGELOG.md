## [0.31] — 2026-12-09 — nRF52840 APPROTECT glitch target

### Added
- **New target: Nordic nRF52840** (`TARGET NRF52840`). APPROTECT (debug readback
  protection) bypass via voltage fault injection on the DEC1 core rail, then SWD
  flash/RAM readout once the part unlocks. Attack model follows LimitedResults /
  atc1441. Built on the existing vendor-neutral `swd_*` API — CTRL-AP (AP 1) for
  APPROTECTSTATUS / RESET / ERASEALL, AHB-AP (AP 0) for FICR/UICR/flash.
  - **Crowbar on GP12.** The DEC1 crowbar MOSFET is driven by the existing
    EXTERNAL-power-mode crowbar gate (GP12, polarity-aware) — the same gate used
    by `TARGET CROWBAR`. The nRF glitch paths switch the firmware into EXTERNAL
    power mode so `glitch_arm()`'s crowbar pulse SM carries each shot; they never
    drive the GP2 trigger output directly.
  - **CLI:** `TARGET NRF` (alias of `TARGET NRF52840`) only **selects the type**,
    like `TARGET LPC` — it is not an operations verb. All nRF operations live under
    `TARGET GLITCH`: `STATUS` (APPROTECT lock probe), `SHOT` / `SHOTRST` (scope
    single-shots), `VTRIG` (GP26 profile/trigger), `ERASE` (mass-erase recovery),
    and the `APPROTECT` / `APPROTECTRST` (warm nRST reboot) / `APPROTECTCAP` (warm
    CTRL-AP reboot over SWD, no nRST pad) delay×width sweeps. Keeping `NRF` an ops
    verb had masked the intuitive type-selector (`TARGET NRF` ran a probe instead of
    selecting the part, unlike every other `TARGET <type>`). The module stays lean —
    it owns only the Nordic-specific attack and CTRL-AP (AP1) ops; generic readout
    (chip ID, FICR, flash, nRST reset) goes through the existing `SWD` command family.
  - **`SWD` command family made chip-aware for the nRF:** `SWD READ FLASH` / `MEMDUMP`
    resolve nRF flash at `0x0` (1 MB) and `SWD READ SRAM` resolves RAM at `0x20000000`
    (256 KB); `swd_auto_detect_target()` now recognises the nRF from its DPIDR (not
    just STM32 DBGMCU); and the STM32-only `SWD RDP` / `OPT` / `FLASH` give an
    APPROTECT redirect on an nRF target instead of a misleading "auto-detect STM32"
    error (and no longer NULL-deref `stm32_get_target_info()` for a non-STM32 part).
  - **EXPERIMENTAL `TARGET GLITCH VTRIG`** — GP26/ADC0 boot-rail profiling + voltage-referenced
    trigger. PROFILE mode (`width_cyc 0`) cold power-cycles, captures the rail (1024 samples),
    **detects the app-start load-step droop**, and prints a ready-to-paste `TARGET GLITCH
    APPROTECT` window (the APPROTECT read precedes the droop) — so the sweep window is found
    automatically instead of blind. TRIGGER mode (`width_cyc >0`) fires the glitch on the
    first up-crossing of a threshold. Keeps the current power mode (runs on the INTERNAL
    ganged-pin supply, no FET). On the dongle GP26 is tapped on VDD (DEC1 unreachable).
    `TARGET GLITCH SWEEP` on an nRF target is an alias for `VTRIG 1000 3000 0 0` (the
    profile); on other targets it is unchanged (the SRAM-retention voltage sweep).
    PROFILE mode also **timestamps the nRST (GP15) reset-release edge** — it watches GP15
    as a high-Z input through the power-cycle and reports the POR→reset-release time, the
    EARLY bound of the APPROTECT-read window (the droop is the LATE bound). When both are
    seen it prints the bounded `[reset-release..droop]` interval and a ready-to-paste
    release-anchored `APPROTECTREL` command. Preserves an active `SWD RESET HOLD` (does not
    reconfigure GP15 when it is being driven low), so the boot-droop differential still works.
  - **EXPERIMENTAL `TARGET GLITCH APPROTECTREL`** — cold power-cycle APPROTECT sweep (same as
    `APPROTECT`, so the latch is reloaded each shot) but each shot waits for the target's
    **nRST (GP15) reset-release edge** and measures `delay` from that edge instead of from
    power-on. Removes the power-on→release jitter that tracks the VDD-ramp rate, so the window
    transfers between supplies/rigs; the measured reset-release (~450 µs on PCA10059) sits well
    before the ~940 µs core-start droop, so the power-on-anchored droop window was ~250–480 µs
    too late. Warns if the release edge is missed (wiring / pull-up). Default delay `0..500 µs`
    from release. `APPROTECTRST` remains the warm (VDD-up) alternative — a pin reset reloads
    APPROTECT (erratum 249), so it is valid; the warm glitch has just been harder to land.
  - **EXPERIMENTAL `TARGET GLITCH APPROTECTVDD`** — FET-free supply-collapse sweep
    (`[d0 d1 dstep] [w0 w1 wstep_us] [off settle tries]`, width in **microseconds**).
    Pulls the active power pin(s) (GP10, or ganged GP10/11/12 in INTERNAL mode) LOW
    to sink VDD through the GPIO low-side transistor, needing **no crowbar FET or GP12
    gate**. Pre-flights a lock check and a dip probe (reports the achieved VDD dip).
    **Characterisation tool, not a bypass:** bench-proven on a locked PCA10059 to dip
    VDD to ~1.4 V across the whole boot window yet give **0 disrupts / 0 unlocks** — the
    GPIO sink (τ ≈ 120–150 µs) collapses the rail too slowly, so the brown-out detector
    resets the core cleanly before any logic fault. Use it to measure the board's
    VDD-collapse curve; a real APPROTECT bypass needs the sub-µs DEC1 crowbar FET.
  - **EXPERIMENTAL `TARGET GLITCH VMINSWEEP`** — pass-2 **depth scan** to complement the
    VTRIG/SWEEP timing profile (`[d0 d1 dstep] [v0 v1 vstep] [off settle tries]`). With
    the timing fixed, it sweeps the dip **depth**: each shot drives the active power mask
    LOW and polls GP26/ADC0, releasing the instant VDD reaches the swept **VMIN** threshold
    (depth-referenced, far more repeatable across the boot ramp than a fixed-µs width).
    Classifies each shot clean / **CORRUPT** (DPIDR lost) / UNLOCK / NOREACH and reports the
    **corruption knee** (shallowest VMIN that corrupts vs deepest clean boot) to feed the
    attack. Keeps the current power mode (INTERNAL ganged / GP10) — does not switch to the
    EXTERNAL crowbar path. **RC caveat:** on stock bulk decoupling the sink is slow, so the
    knee is the brown-out threshold, not a logic fault; a true fault band needs a sub-µs
    descent (stripped VDD caps / crowbar FET). Characterisation tool — not itself a bypass.
  - **`TARGET GLITCH APPROTECT` defaults retuned** to the SOLVED PCA10059 rev-2
    operating point (cold power-cycle): delay `1050..1350 µs` (was 2000..30000),
    width `225..265 cyc` (was 150..450), off-time `18 ms` (was 50). The old defaults
    started the delay sweep at 2000 µs and would have *missed* the proven ~1065–1170 µs
    window. Absolute delay tracks the VDD ramp, so re-find per rig with the boot marker.
  - **`SWD IDCODE` now recognises the nRF52 from its DPIDR** (`0x2BA01477`) and
    auto-sets `TARGET` to NRF52840. This DPIDR-based hint needs no AHB-AP, so it
    identifies the part even while APPROTECT is locked (when CPUID/ROM-table reads
    are blocked and read back as junk) — closing the gap where a locked nRF showed
    only "Chip: Unknown". The STM32 DEV_ID auto-set is skipped for a DPIDR-matched
    nRF so the junk DEV_ID can't clobber the type.
  - Lock state uses a real AHB FICR read as ground truth (the CTRL-AP
    APPROTECTSTATUS bit is unreliable on nRF52), and each sweep pre-flights that
    the part is actually locked before running.
- **`target_power_on(silent)` / `target_power_off(silent)`** gained a `silent`
  argument — a bare, mode-aware GPIO toggle with no USB CLI print (and a no-op
  under the PSU), for glitch timing-critical paths where `uart_cli_send()`'s USB
  blocking would offset and jitter the fire time.

### Fixed
- **`SWD RESET HOLD/RELEASE/pulse` now works on an APPROTECT-locked part.** `SWD
  RESET` was running the generic SWD auto-connect preamble first; on a locked nRF
  that falls into connect-under-reset, times out on the core halt, and aborted the
  command **before the nRST toggle ran** — so you could never hold or release reset
  on a locked part. `RESET` is a pure GPIO toggle (`swd_nrst_assert/release/pulse`)
  and no longer requires a live SWD link (excluded from the auto-connect preamble,
  alongside `CONNECT`/`CONNECTRST`/`DISCONNECT`).
- **`TARGET RESET` no longer clobbers its stored config.** A bare `TARGET RESET`
  (and any partial `TARGET RESET <opt>`) re-ran `target_reset_config()` with
  hard-coded parse defaults, so `TARGET RESET PERIOD 1000 HIGH` followed by a bare
  `TARGET RESET` pulsed 300 ms active-LOW instead of the configured 1000 ms HIGH.
  Parse vars now seed from the stored config (each option updates only the field it
  names), and a bare `TARGET RESET` pulses the stored config without reconfiguring.

## [0.30] — 2026-12-07 — Alphabetical HELP; doc/code sync fixes; board device path; version in USB name

### Changed
- **Firmware version now shows in the USB identity**, as an at-a-glance "is this
  board up to date?" reminder. The USB **manufacturer** string is now
  `Raiden Pico <version>` (e.g. `Raiden Pico v0.30`), so plain `lsusb` reads
  `Raiden Pico v0.30 <alias>`; the version is also set as `bcdDevice` (`lsusb -v`).
  The version is defined once in the new `include/version.h` (`RAIDEN_FW_VERSION`
  + `RAIDEN_FW_BCD`) and drives the `VERSION` command, boot banner, STATUS/GET/SET
  NAME `(USB: …)` lines, the manufacturer string, and `bcdDevice`.
  - The version now appears in the `/dev/serial/by-id/` path too
    (`usb-Raiden_Pico_<version>_<alias>_<serial>-if00`), so that full path changes
    each bump — use the `/dev/<alias>` symlink as the stable handle.
  - The host udev rule (`udev/99-raiden-pico.rules`) now matches the vendor by glob
    (`Raiden_Pico*`) so `/dev/<alias>` keeps working across versions. **Reinstall
    the rule once** after upgrading (`sudo cp … && sudo udevadm control --reload &&
    sudo udevadm trigger`).
- **`HELP` is now alphabetical**: sections are ordered A→Z by title, commands are
  ordered A→Z within each section, and sub-commands are ordered A→Z within each
  command. (Functional section grouping is kept — the titles carry wiring context.)
- **Board identity now shows the host device path.** The boot banner's `Board:`
  line and `STATUS` append `/dev/<alias>` for a named board — e.g.
  `Board:  bench-f4  [2B8606BB0AFCC5D6]  /dev/bench-f4` and `USB Device: /dev/bench-f4`.
  `/dev/<alias>` is the udev symlink the host rule creates from the alias, so you
  see where the board appears on the host, not just its hex serial. An unnamed board
  shows `(unnamed)` / the `/dev/serial/by-id/...` path instead (no symlink without
  an alias).
- **New `== Experimental ==` section** in `HELP` (and a matching *Experimental*
  section in the README) collects the research / proof-of-concept commands that
  were previously undocumented in `HELP`: `TARGET GLITCH SHADOWSCAN`, `LPCBYPASS`,
  `ETSRECON`, `ROMFPB`, `ROMFPBCTL`, `ROMGADGET`, and `SWD LEAKPROBE`. The README's
  `ROMFPB`/`ROMFPBCTL`/`ROMGADGET` entries moved here from Target Control.

### Added (docs match code)
- The stable diagnostics that were missing from `HELP`/README are now listed in
  their normal sections: `SWD BPTEST`, `SWD SNAPSHOT`, and `JTAG TEST` (the GRBL
  loopback/FIFO diagnostics were already listed).

### Fixed (docs match code)
- README glitch-command signatures corrected to match the parser:
  - `TARGET GLITCH TEST` default is **10** attempts, not 1.
  - `TARGET GLITCH PAYLOAD [voltage] [attempts]` — voltage is optional (default 1.8 V).
  - `TARGET GLITCH BYPASS … [dump_bytes] …` — the 2nd arg is dump bytes (was mislabelled `count`).
  - `TARGET GLITCH SHADOWBYPASS … [off_lo_us] [off_hi_us]` — documents the two
    trailing dip-offset-sweep args the parser accepts.

## [0.29] — 2026-12-06 — Shared board-serial helper; SET NAME shows the real by-id path

### Fixed
- The `SET NAME` confirmation printed a literal `<serial>` placeholder in its
  `by-id:` line instead of the board's actual chip serial, so the path it showed
  could not be copy-pasted. It now prints the real 16-hex serial, e.g.
  `/dev/serial/by-id/usb-Raiden_Pico_<alias>_43D483AE8EAE471A-if00`.

### Changed
- Added `board_config_serial()` — one shared accessor for the chip unique ID as
  an uppercase hex string. It is now the **single** caller of
  `pico_get_unique_board_id_string` in the firmware; the boot banner, `STATUS`
  (`USB Serial`), the `SET NAME` by-id line and the USB iSerial descriptor all
  read from it, so they can never disagree. Covered by
  `tests/test_config_none.py::TestBoardIdentity::test_set_name_reports_real_serial`.

## [0.28] — 2026-12-06 — Full persistent config (CONFIG) + preserved across make flash

The settings store added in 0.27 held only the alias; its reserved glitch-default
and crowbar fields are now wired, and a `CONFIG` command manages the whole record.

### Added
- **`CONFIG` command** (`src/command_parser.c`):
  - `CONFIG` — dump the live settings as a **replayable recipe** (the exact
    `SET …` / `TARGET CROWBAR …` commands to recreate them), with a `# saved:`
    footer noting whether live differs from what a reboot would restore.
  - `CONFIG SAVE` — snapshot live glitch params + crowbar into flash as the
    power-on defaults (blocked while `ARMED`).
  - `CONFIG RESTORE` — reload the saved record into the live subsystems with no
    reboot.
  - `CONFIG WIPE` — factory-reset glitch + crowbar but **keep the board name**.
  - `CONFIG WIPEALL` — factory reset **including** the name.
  - Unknown sub-command / trailing junk arg → explicit `ERROR` (routed through
    `match_and_replace`). Covered by `tests/test_config_none.py::TestConfigStore`.
- **Boot seeding** — `command_parser_apply_saved_config()` seeds the live glitch
  engine + crowbar declaration from the store after `glitch_init()`/`target_init()`,
  so a board powers up with its saved settings. A fresh board's store equals the
  hard-coded defaults, so behaviour is unchanged there.
- **`make flash` now preserves the whole config**, not just the alias
  (`scripts/flash.sh`): it captures `CONFIG` (plus `GET NAME`, which also works on
  pre-`CONFIG` firmware) before rebooting, and after flashing + reconnecting by
  chip serial it replays the recipe and `CONFIG SAVE`s it.

### Changed
- `board_config_t` v2: added `crowbar_active_high` (gate polarity) so the full
  crowbar declaration (flag + PSU source + polarity) round-trips. Version guard
  bumped; an older v1 record reads as defaults (forward-compat by design).

## [0.27] — 2026-12-06 — Per-board USB alias (tell multiple bench targets apart)

Multiple Raiden Picos on one host used to enumerate as indistinguishable
`Raspberry_Pi_Pico_<serial>` ports. You can now name each board and pick it by
name.

### Added
- **Persistent settings store** (`src/board_config.c`, `include/board_config.h`) —
  a versioned, CRC-32-checked record in the top flash sector
  (`PICO_FLASH_SIZE_BYTES - 4K`). Survives reboot/power-cycle. Note: a BOOTSEL
  UF2-drive reflash erases the whole device, so the record itself does NOT
  survive one — but `make flash` now captures the alias before rebooting and
  re-applies it after flashing (reconnecting to the same board by chip serial),
  so the alias is preserved across a normal `make flash`. Only a hand-copied UF2
  or a BOOTSEL-button flash needs a manual `SET NAME` afterward. This is the
  long-standing `project_todo_settings_persistence` store; the alias below is its
  first consumer. The record also reserves fields for the crowbar declaration and
  the default glitch params — scaffolded but **not yet wired** to those subsystems.
- **Custom USB descriptors** (`src/usb_descriptors.c`) replacing the SDK's
  built-in `pico_stdio_usb` set (`PICO_STDIO_USB_USE_DEFAULT_DESCRIPTORS=0`).
  Byte-identical to the SDK's — same VID/PID (`2e8a:0009`), CDC config and
  reset-via-baud / picotool vendor reset interface — **except** the string
  descriptors. The brand moves to `iManufacturer` (`Raiden Pico`) so `iProduct`
  can be the bare alias (`Raiden Pico` when unset); `iSerialNumber` is still the
  RP2350 chip unique ID. Net effect: udev `ID_VENDOR=Raiden_Pico`,
  `ID_MODEL=<alias>`, so the by-id port is `usb-Raiden_Pico_<alias>_<serial>-if00`
  (brand + name) and `lsusb` shows `Raiden Pico` on every board.
- **`SET NAME <alias>` / `GET NAME`** — set/clear/show the per-board alias
  (`A-Z a-z 0-9 . _ -`, max 31 chars; `-` clears). Takes effect on next
  reboot/replug (USB descriptors are host-cached); blocked while `ARMED`.
- **Host udev rule** (`udev/99-raiden-pico.rules`) — a single *static* rule
  (`SYMLINK+="$env{ID_MODEL}"`, no helper script, since the alias is the product
  string) that creates a bare `/dev/<alias>` symlink — open a bench target by
  name (`/dev/bench-f4`) instead of by serial. See `udev/README.md`.
- `STATUS` now prints `USB Alias`, `USB Mfr/Prod` and `USB Serial`.
- `cmd_parts_t` gained `raw_parts[]` (original-case tokens) so case-sensitive
  arguments like the alias survive the parser's uppercasing.

### Notes
- Default product string is now `Raiden Pico` (was the SDK's `Pico`) even with no
  alias set — so a flashed board is already distinguishable from a stock Pico.
- Tests: `tests/test_config_none.py::TestBoardIdentity` (happy + error paths);
  verified on the bench against two Picos (v0.27 aliased vs. v0.25 plain).

## [0.26] — 2026-12-05 — RDP1 flash dump: flow control + stage-1 verification

Improvements to the existing `TARGET GLITCH BYPASS` two-stage FPB flash dumper
(STM32F4 + STM32F103); the dumper itself shipped earlier.

### Changed
- **The full dump is now flow-controlled (ACK-paced)** — the headline change.
  Stage 2 sends `RDP1` + CPUID once, then streams the flash one 16-byte chunk per
  host ACK and blocks on the host→target UART wire (Pico GP4 → target USART1 RX /
  F1 PA10) between chunks, so the host never overruns the Pico UART FIFO. This
  fixes the dropped tail past ~256 B that the old free-running stream lost — a full
  dump now comes out clean. Both the F4 and F103 payloads. Validated: F407 512 KB
  dumped 5× byte-identical; F103 full 128 KB with zero corruption.
- **Stage-1 verification** — the bypass now reports whether stage 1 actually ran
  (`STAGE1-DETECT … stage1 RAN/did-NOT-run`, from the UART/LED marker), so a failed
  dump can be told apart from a stage 1 that never executed. Part of confirming the
  payload reaches stage 2 at genuine RDP1.
- `TARGET GLITCH SWEEP` brown-out calibration now selects one step up from the
  lowest still-retaining row, for retention margin.

### Added
- **RDP1 post-SWD sync hint** — after a failed STM32 bootloader auto-sync, the CLI
  notes that touching the debug port (SWD) at RDP1 latches the ROM bootloader out
  until a power-cycle (POR). Chip behaviour, not a wiring fault.
- `scripts/gen_f1_payload_hex.sh` — assemble/regenerate the F103 SRAM payload
  (cortex-m3, links at 0x20000000), mirroring `gen_f4_payload_hex.sh`.

### Removed
- Stray `PIO0 init: …` line printed to the CLI at every startup (debug noise).

### Notes
- **Silicon finding:** STM32F407 and STM32F103 **permit** SRAM-executed flash
  reads at RDP1 (the dump succeeds); STM32F411 **blocks** them — the wall is
  silicon-specific, not a firmware limitation. See `RDP1_FPB_INVESTIGATION.md`.

## [0.25] — 2026-11-08 — Crowbar gate moved to GP12; PSU + crowbar combo mode

### Added
- **`TARGET RESET … IDLE <FLOAT|HOLD>`** — choose the reset pin's post-pulse state.
  `FLOAT` leaves it high-Z (TREF-safe, default); `HOLD` keeps driving it to the released
  level, which is more reliable nRST on a Nucleo (its VCAP cap + weak pull-up make a floated
  release edge marginal). `IDLE` with a missing/unknown mode errors.
- **`swd_clear_debug()` on the sync path** — when SWD was attached, `TARGET SYNC` now clears
  the Cortex-M debug state *over SWD* (resume + disable halting-debug) before releasing the
  port, instead of relying on a power-cycle. This is power-agnostic, so the first
  `TARGET SYNC` after an `SWD ID` connects cleanly on the first try even on an externally
  powered target (verified 6/6 at RDP0). Note: at RDP1 the debug port is walled, so a stuck
  RDP1 target still needs a real `TARGET POWER CYCLE`.
- **`[RX ERR]` diagnostic on `TARGET BL READ`** — reports the PL011 UART framing/parity/
  break/overrun error counts (and first bad-byte index) seen while receiving the data phase.
  `[RX ERR] none` with corrupt data means the bytes were received cleanly but are wrong (a
  target-side fault), vs. FE/PE/OE which indicate a reception/signal problem. (This is how
  the VCAP-cap read-corruption was pinned to the target, not the link.)
- **`TARGET I2C STRETCH [n] [cmd_hex]` / `TARGET I2C DLY [us]`** *(experimental)* — STRETCH
  times the SCL clock-stretch at a command-ACK over N reads (RDP decision-time recon, cycle
  resolution, no scope); DLY sets/shows the bit-bang master half-bit delay (0–100000 µs) to
  sweep the I2C clock. Both validate their arguments and error on bad input.

### Changed
- **EXTERNAL-mode crowbar gate moved GP11 → GP12** (GP11 is now the reserved spare,
  driven LOW). The PSU UART owns GP10/11, so on GP11 the crowbar and PSU could never
  be used together. **Rewire:** gate driver input from Pico pin 15 (GP11) to pin 16 (GP12).
- The gate pad is driven at 12mA with fast slew (was the 4mA/slow-slew default), for
  clean ns-scale edges into a gate driver.
- **Docs reconciled + crowbar safety rule made explicit.** The crowbar requires EXTERNAL
  mode — INTERNAL is prohibited for Pico/FET protection (a crowbar short in INTERNAL goes
  through the RP2350 source drivers, and INTERNAL drives GP12 HIGH as a power output,
  latching the gate on). VMIN.md still said to drive the crowbar from GP2; it now points to
  the interlocked GP12 gate with the INT-prohibition note, and README's crowbar section adds
  the rule plus PSU current-limit guidance + examples. `scripts/crowbar_scope_test.py` now
  sets PSU VOLT/CURR protection (`--psu --volts --ilimit-ma`), rests the bench de-energized
  in EXTERNAL (was INTERNAL — unsafe with a FET on GP12), and gates the INTERNAL baseline
  behind `--allow-int`.
- **⚠ The crowbar is UNTESTED WIP.** The GP12 gate wiring, the `TARGET CROWBAR` flag/interlock,
  and the EXTERNAL-mode fire path have **not been bench-validated against a real FET + target**.
  The command surface, safety interlock (INTERNAL refused) and PIO gate are in place, but do not
  rely on the crowbar actually glitching a target until it's been proven on the bench.
- **`TARGET CROWBAR [ON [AHIGH|ALOW] [PSU LOCAL|EXT]|OFF]`** — the operator flags a crowbar
  FET on GP12. `ON` forces EXTERNAL at the given gate polarity, idles the gate de-asserted
  (immediately safe), records whether the supply is Pico-driven (`PSU LOCAL`) or host/USB
  (`PSU EXT`), and makes `TARGET POWER INTERNAL` **refuse** (INTERNAL would drive GP12 as a
  power output into the gate FET = sustained short). Bare `TARGET CROWBAR` queries; `STATUS`
  shows the flag. **Session-only — clears on reboot** (no config persistence yet; see the
  settings-store TODO), so re-flag after every boot.
- **PSU + crowbar combo mode.** `TARGET POWER EXT [AHIGH|ALOW]` now works while the PSU
  is claimed (it only touches GP12), and the PSU becomes the target supply:
  `TARGET POWER ON/OFF/CYCLE` and the auto power-on at SYNC/CONNECT/I2C entry drive the
  PSU output (OUT1/OUT0, confirmed via STATUS? bit6) instead of being refused, so
  campaign scripts work unchanged. `CYCLE` waits (≤5 s) for VOUT ≤300 mV before the
  OFF time and warns if it never gets there; `ON` waits for VOUT ≥90 % of Vset. Bare
  `TARGET POWER` / `STATUS` report the PSU output. Only `TARGET POWER INT` is refused
  while claimed. An unknown sub-command now reports "Unknown" instead of the PSU error.
- README: power-modes table (INTERNAL / EXTERNAL / EXTERNAL+PSU / INTERNAL+PSU).
- New aliases `TARGET REBOOT [ms]` and `TARGET POWER REBOOT [ms]` = `TARGET POWER CYCLE [ms]`
  (same path, including PSU routing). `TARGET POWER CYCLE` now rejects extra arguments
  instead of ignoring them.
- **`WIDTH` / `GAP` are now the exact pin times** (scope-verified on GP2 + GP12, WIDTH
  3/4/5/6/10/100, GAP 4/10). The pulse program's fixed cost is 3 cycles per pulse and 4
  per gap, but the firmware subtracted a flat 5 (and nothing at all for values ≤ 5), so
  every pulse was WIDTH−2 and every gap GAP−1, and the bottom end was non-monotonic.
  **Recorded campaign values change meaning** — to reproduce an old setting:

  | old `SET WIDTH` | old actual pulse | new `SET WIDTH` for the same pulse |
  |---|---|---|
  | 0–5 | WIDTH+3 cycles (0→3 … 5→8) | WIDTH+3 |
  | ≥ 6 | WIDTH−2 cycles (6→4, 10→8, 100→98) | WIDTH−2 |

  Old GAP g (COUNT > 1): ≥ 6 → g−1; ≤ 5 → g+4. Minimums are WIDTH 3 (20 ns) and GAP 4;
  smaller values are accepted (`SET WIDTH 0` is documented for VMIN) and the reply notes
  the minimum. The F401 "33 ns ≈ WIDTH 5, sweep 4–6" recipe really produced 47/53/27 ns
  before this fix; it is now 27/33/40 ns as intended. I2CPULSE (its own program) and
  PAUSE timing are unchanged.
- `SET <param> <value>` rejects non-integers and negatives (`abc`, `5us`, `1.5`, `-1`)
  with an ERROR; `atoi()` used to turn them silently into 0 or a truncated number.
  (`parse_u32` now rejects a leading `-`, which `strtoul` wrapped to 0xFFFFFFFF.)
- `STATUS` shows the GP22 fired-marker level (`Fired (GP22): HIGH|LOW`).

### Fixed
- **I2C bootloader entry — same nRST-float regression on the SWD reset path.** The sync
  fix below only touched `target_reset_execute()` (UART/power path). The I2C bootloader
  entry (`i2c_bl_enter` → `swd_nrst_pulse` in `swd.c`) used a separate reset that still
  floated nRST immediately on release, so a Nucleo (nRST cap + weak pull-up) never latched
  BOOT0 and `TARGET I2C SCAN/GET` returned **no ACK** on correct PB6/PB7 wiring.
  `swd_nrst_pulse()` now drives the release edge HIGH for ~5 ms before high-Z (mirrors
  `RESET_RELEASE_SETTLE_MS`). Verified F401: SCAN → `I2C ACK at 0x39`, GET → bootloader
  v1.1 / 17 commands, 6/6 reliable. (Also benefits the `SWD`-nrst CLI pulse.)
- **Bootloader sync regression (nRST left floating on release).** Since v0.6
  (`a2a98d0`, "reset float"), `target_reset_execute()` drove nRST during the active
  pulse and then went straight to high-Z, relying on the target's own pull-up to
  bring the line back up. That keeps 3.3 V off a JTAG TREF probe on the glitch bench,
  but on a board with an nRST capacitor and only a weak (~40 kΩ) internal pull-up (e.g.
  a Nucleo) the release edge rose too slowly/softly for the target to latch boot mode,
  so `TARGET SYNC` (and the STM32/LPC UART bootloaders downstream) failed with "No
  response from bootloader" on otherwise-good wiring. The reset now **drives the
  inactive (release) edge actively for `RESET_RELEASE_SETTLE_MS` (5 ms), then returns
  to high-Z** — a clean, fast rising edge for latching, with the idle state still
  floating so TREF stays clean between shots. Bisected good `600d4c0` → bad `a2a98d0`;
  verified on an STM32F401 Nucleo (8/8 UART syncs, SWD unaffected).
- `STATUS`, bare `TARGET POWER`, the `ARM ON` power warning, and the auto power-on
  at `TARGET SYNC` / `SWD CONNECT` / I2C entry no longer re-initialise GP10/11 while
  the PSU UART holds them (this silently broke the PSU link). `ARM ON` warns
  "PSU not responding" instead of a misleading "power is OFF" when the PSU is silent. CPU-side power-group
  glitch routines refuse while the PSU is claimed.
- After `PSU RELEASE` in EXTERNAL mode, lazy re-init of the power pins no longer
  drives the crowbar gate LOW (= asserted in `ALOW` polarity).
- **GP22 (GLITCH_FIRED) stuck HIGH.** `ARM` cleared GP22 with a SIO `gpio_put`, which
  can't touch a PIO-owned pin, and PIO0's latch for GP22 was never cleared. After a
  manual `GLITCH` GP22 stayed HIGH through the next ARM (no rising edge for a scope or
  `TRACE`, clock boost active from arm), and a later UART arm or `ARM TRACE` picked up
  the stale HIGH. Every ARM / ARM TRACE now clears the PIO latch and drives GP22 LOW.
- Manual `GLITCH` is a one-shot: IRQ0 raised once, GP22 latched HIGH until the next
  ARM (same as the GPIO and I2C triggers). It used to loop for several µs, re-raising
  IRQ0 and dipping GP22 every 99 cycles (extra rising edges). Scope-verified: GP2 and
  GP12 both fire on the single IRQ, and GP22→GP2 is unchanged (PAUSE + 10 cycles on
  this path).
- PSU tests no longer drive GP10/11 into the MAX3232: the claim check doesn't
  initialise the power pins, and `TestPsuCrowbarCombo` claims and releases once.

- **Hardware-UART ownership arbiter (`uart_mux`).** UART1 is one peripheral with three
  pin alternates (Target GP4/5, GRBL GP8/9, PSU GP10/11), but each subsystem called
  `uart_init()` on it independently and kept its own "active" flag, and nothing un-routed
  the previous owner's pins. So `TARGET TERM`/`BAUD`, bootloader commands or GRBL taking
  UART1 silently killed a claimed PSU link (re-programmed baud, PSU still "claimed") and
  sent their traffic out of GP10 to the PSU as well; after `PSU ID` the target/STM32/LPC
  paths talked to the PSU; GRBL could send G-code to the PSU; the I2C bootloader left the
  target thinking it still owned an unrouted UART; `PSU RELEASE` deinit'd UART1 even when
  the target held it; eight glitch/payload routines re-initialised UART1 behind everyone's
  back. Now every user claims/borrows through `uart_mux`: claiming detaches the previous
  owner and parks its pins (never left selected to UART; PSU TX parked HIGH into the
  MAX3232), stored line settings are re-applied on every hand-over, and each PSU
  transaction borrows UART1 and hands it back with the previous owner's settings and IRQ
  restored. UART0 (ChipSHOUTER) goes through the same arbiter. `STATUS` shows the owner
  of each UART. Bench-verified with a real PSU: it keeps answering across target
  `SEND`/`BAUD`/`FORMAT 8E1` and GRBL, and UART1 returns to whoever had it.
- `TARGET RESET PIN` validates the GPIO (number, range) and refuses UART pins — `PIN 0/1`
  used to silently cut ChipSHOUTER off UART0.
- **`TARGET POWER INT` now rejects a crowbar-polarity argument.** The gate is EXTERNAL-only
  (GP12 is ganged power in INTERNAL), but `TARGET POWER INT AHIGH|ALOW` silently swallowed
  the token and reported `OK: Power mode INTERNAL`, implying a crowbar was configured when
  none was — a "crowbar + INT" mix-up. It (and any trailing token) now errors; `TARGET
  POWER EXT …` likewise rejects a token after the polarity. The crowbar can never be
  armed in INTERNAL (hard-guarded in `crowbar_pulse_start()`); this closes the CLI gap.

### Known issues (not fixed here)
- At boot GP10/11/12 are driven LOW (INTERNAL default), which fights a MAX3232 on GP11
  until the PSU is claimed. Leaving them undriven needs ~10 CPU-side glitch routines
  that skip `power_ensure_init()` fixed first.

### Tests
- New `--config=psu` wiring marker. `TestPsuCrowbarCombo`: EXT allowed while claimed;
  INT refused; ON/OFF/CYCLE route to the PSU (OK with a PSU attached, `ERROR: PSU did
  not confirm` without one — never a false OK); query/STATUS leave the PSU claimed;
  crowbar fires with the PSU claimed (also needs `--config=power-ext`).
- PSU-routed power verbs bench-tested against a real Multicomp Pro 72-2540 driving a
  12.6 V target (combo class + `TARGET POWER ON/CYCLE` / `TARGET REBOOT` via the PSU).
- `TestGlitchFiredMarker`: GP22 LOW after every ARM and HIGH after every GLITCH (3×), and
  cleared when re-arming on UART / GPIO / I2C with `ARM ON` and `ARM TRACE`.
- `SET` garbage/negative values error; WIDTH < 3 / GAP < 4 accepted with a NOTE.
- `tests/test_uart_mux.py`: UART0/UART1 ownership in STATUS, Target↔GRBL hand-over, STM32
  8E1 re-init, live `TARGET BAUD`, `TARGET RESET PIN` guards (config_none); PSU borrow /
  restore across target SEND/BAUD/FORMAT and GRBL, power verbs after a target session
  (`--config=psu`).

## [0.22] — 2026-11-03 — Interactive target console (TARGET TERM + settable line params)

### Added
- **`TARGET TERM` — a persistent, interactive UART console.** `TARGET SEND` was a
  one-shot bridge that forwarded target→host RX only for the 50 ms bridge window
  (resetting per byte) before returning, so a console banner/prompt that arrived
  late was clipped and you could never *type* at the target. `TARGET TERM` opens
  a continuous bidirectional raw bridge over the USB-CDC link that stays up until
  you press **Ctrl-]** (0x1D) on the host. It suspends the RX trigger IRQ for the
  session (polling the FIFO directly) and restores it on exit. Raw passthrough: no
  local echo (the target echoes), no CR/LF translation. New `target_uart_terminal()`.
- **Settable console line parameters, independent of the bootloader paths:**
  - `TARGET BAUD [<rate>]` — show/set the console baud (300..3000000, default
    115200); applied live if UART1 is on the target pins.
  - `TARGET FORMAT [<fmt>]` — show/set `<data><parity><stop>`, e.g. `8N1`, `8E1`,
    `7O2` (data 5-8, parity N/E/O, stop 1-2; default 8N1).
  - Both are re-applied on `TARGET TERM` entry, so a prior bootloader op that
    forced EVEN parity does not leak into the console session. Bootloader flows
    (`SEND`/`SYNC`/ISP) keep their own format via `target_uart_init()`. New driver
    helpers `target_uart_{get,set}_console_baud()` / `..._console_format()`.
- Verified on hardware against a live echoing target: a byte string sent inside a
  `TARGET TERM` session returned byte-for-byte at the matched baud (9600), while a
  mismatched 115200 produced the expected garbage — confirming both the raw
  bidirectional forwarding and that `TARGET BAUD` takes effect for the session.
- **`TARGET TERM` now accepts optional `[<baud>] [AUTO]` args.** `<baud>` sets the
  console baud for the session before entering; `AUTO` sends a single `0x7F`
  autobaud sync byte on connect (STM32/AN3155), so an autobaud-capable target locks
  *its* rate to the baud we are sending at. Chosen as a per-session `TERM` arg
  rather than a persistent `TARGET BAUD AUTO` mode because the `0x7F` handshake is a
  one-shot connect action, not a stored rate.

## [0.21] — 2026-10-17 — PSU set-points, GRBL Z axis, JTAG PROBE + pin-reclaim fix

### Added
- **`PSU STATUS` now reports the configured set-points, not just the delivered
  output.** The TENMA/Korad controller keeps no local record of values pushed
  with `PSU VOLT` / `PSU CURR`, so there was previously no way to read back what
  the PSU was *told* to do. STATUS now queries `VSET1?`/`ISET1?` (configured
  voltage and current limit) and prints them above the measured `VOUT1?`/`IOUT1?`:
  ```
  PSU set:  Vset: 3.30 V  Iset: 0.500 A
  PSU out:  Vout: 3.30  Iout: 0.012
  ```
- New driver queries `psu_read_setpoint_voltage()` / `psu_read_setpoint_current()`.
- **PSU UART baud is now runtime-tunable via a new `PSU BAUD [rate]` command**
  that shows or sets the rate (1200–921600) without a reflash — applied live if
  the UART is already claimed, otherwise on the next PSU command. New driver
  helpers `psu_get_baud()` / `psu_set_baud()`. The compiled-in default stays at
  9600 (the verified TENMA 72-2540 / Multicomp Pro native rate); the command
  earns its keep as a diagnostic — a baud-independent echo on every rate is how
  we fingerprinted a dead MAX3232's TX→RX leak rather than a baud mismatch.
- **GRBL Z axis on its own `GRBL Z ...` sub-command set.** The Z axis is only
  needed during initial probe setup (lowering/raising the EMFI probe over the
  DUT), never during a sweep campaign, so it is kept deliberately separate from
  the XY `MOVE`/`STEP` commands — those still take X/Y only, so a Z move can
  never creep into a sweep script. New commands: `GRBL Z MOVE <Z>` (absolute),
  `GRBL Z STEP <DZ>` (relative), `GRBL Z POS`, and `GRBL Z ZERO` (set current Z
  as zero via `G92 Z0`, leaving the X/Y origin untouched). Z moves default to a
  slow 100 mm/min for safe descent. Same GRBL controller / shared UART1 (GP8/9);
  new driver helpers `grbl_move_absolute_z_sync()` / `grbl_move_relative_z_sync()`.

### Fixed
- **JTAG commands now reclaim the shared debug GPIOs before each operation**, so
  a JTAG command issued after SWD no longer reads a dead TAP (`IDCODE
  0xFFFFFFFF`). SWD shares SWCLK/SWDIO (GP17/18) and nRST (GP15) with JTAG;
  `SWD CONNECT` then `SWD DISCONNECT` leaves GP17/18 as high-Z inputs, but
  `jtag_init()` latched `initialized=true` at boot and never re-asserted the
  pins, so the bit-bang drove floating pins and the TAP never clocked (only a
  reboot recovered it). New `jtag_ensure_pins()` re-drives GP15/17/18/19/20 to
  their JTAG idle levels (idempotent, no clocking) and runs at the head of every
  JTAG command — same class of latched-ownership bug as the documented UART1
  bleed fix. Found by a full `config_none` test run leaving the target TAP
  unresponsive; bisected to the `SWD CONNECT`→`DISCONNECT` pair.
- **`JTAG IDCODE` now identifies TAP IDCODE `0x4BA06477`** (ARM part `0xBA06`) as a
  CoreSight SoC-600 / ADIv6 JTAG-DP rather than reporting "unknown". The decode
  notes this is the debug access port (not a core ID) and points at `JTAG PROBE`
  (below) to identify the core behind it.
- **New `JTAG PROBE`** — one-shot ADIv6 discovery that automates the manual
  `DPINIT` → `MEMREAD` dance: it brings the DP up, reads the DP `BASEPTR` to find
  the *root* CoreSight ROM table (instead of assuming a fixed MEM-AP base), walks
  it, and identifies each component (trace/debug blocks by `DEVTYPE`, well-known
  parts by part number). For each MEM-AP it prints `DeviceEn` + the debug-ROM
  pointer and descends *through* an enabled MEM-AP into its memory-mapped ROM to
  reach the CPU debug block (`DEVTYPE 0x15`); when a MEM-AP is `DeviceEn=0` it
  reports that the core subsystem is powered down / held in reset and says to
  release it and re-probe. Clears DP sticky errors as it walks. New driver
  helpers `jtag_adiv6_dp_baseptr()` / `jtag_adiv6_dpidr1()`.
  - Validated live against a real ADIv6 JTAG-DP target: brings the DP up, reads
    `BASEPTR`, enumerates the root ROM table's APs/components, and correctly
    reports a gated MEM-AP (`DeviceEn=0`) when the core subsystem is held off.

## [0.20] — 2026-10-15 — ADIv6 JTAG-DP debug access (memory read/write)

### Added
- **ARM ADIv6 / DPv3 JTAG-DP support**, for debug ports that are a JTAG-DP
  (IR length 4) and do not speak SWD: bring the DP up, enumerate the APs, and
  read/write target memory through a MEM-AP. New CLI commands:
  - `JTAG DPINIT` — reset the TAP, read TAP IDCODE and DP IDR, and request the
    debug power domains (CTRL/STAT `0x50000000`; reports whether the ACK bits
    came up, since AP reads return junk while the domains are down).
  - `JTAG CTRLSTAT` — read DP CTRL/STAT (power-domain acks and sticky flags).
  - `JTAG ABORT` — clear the DP sticky error flags to recover after a failed
    transfer.
  - `JTAG DEVICEEN [ap]` — read a MEM-AP CSW and print `DEVICEEN` (bit 6, which
    enables memory accesses) and the raw CSW. Defaults to MEM-AP `0x7c004000`.
  - `JTAG APREAD <ap_base> <reg_offset>` — read any AP register by its full
    ADIv6 address (SELECT carries ADDR[31:4], the scan's A[3:2] the low bits).
  - `JTAG MEMREAD <addr> [ap]` — read a 32-bit word via the MEM-AP (TAR + DRW).
  - `JTAG MEMWRITE <addr> <val> [ap]` — write a 32-bit word via the MEM-AP.
  - `JTAG MEMDUMP <addr> <nwords> [ap]` — block-read memory with TAR
    auto-increment (up to 1024 words/call), re-arming TAR at each 1 KB boundary.
  - `JTAG DPRAW` — diagnostic: three raw DPACC DP IDR scans, printing each scan's
    raw value, ACK and data, for inspecting a new DP's ACK encoding and pipeline.
- All transfers use the standard 35-bit JTAG-DP DPACC/APACC scan with WAIT retry.
- The OK/FAULT ACK check accepts both `0b010` and `0b100`, since some ADI
  JTAG-DP implementations report the OK ACK as `0b100`.

## [0.19] — 2026-10-06 — Lock TARGET I2C to STM32 + robust post-SWD I2C POR

### Fixed
- **`TARGET I2C` now requires a set STM32 target type**, mirroring the UART
  `TARGET BL` discipline. The I2C ROM bootloader is STM32-only (LPC has no I2C
  ISP), but the I2C path previously ran with no target type set — so destructive
  commands (`ERASE ALL WIPE`, `RP CONFIRM`, `RU WIPE`, `WRITE`) could fire on an
  unknown or non-STM32 part. Now rejects `TARGET_NONE` ("set a type / SWD ID
  first") and non-STM32 types up front.
- **`i2c_bl_enter()` now does a full POR *and* an nRST pulse after SWD.** After
  `SWD ID`, `TARGET I2C SYNC` needed a manual `TARGET POWER CYCLE` first: the
  was-SWD path did only a power-cycle (no nRST), which left the SWJ-DP in SWD mode
  / debug-held, so the ROM never re-ran its I2C interface detection (no ACK) — and
  a longer power-cycle alone did not fix it. It now power-cycles (POR, 300ms, to
  clear the debug domain) **then pulses nRST** so the SWJ-DP drops SWD mode and the
  bootloader comes up clean — mirroring the UART `TARGET SYNC` path (power-cycle +
  reset), which already worked after `SWD ID`.

## [0.18] — 2026-10-06 — Bootloader sync fixes + SHADOWTRACE POR characterisation

### Fixed — bootloader sync
- **`TARGET BL` auto-sync now runs the exact same sequence as explicit `TARGET SYNC`.**
  The two had diverged: the inline auto-sync copy **omitted `target_power_ensure_on()`**,
  so `TARGET BL GV/GET/GID` would NACK ("No response — run TARGET SYNC first") where an
  explicit `TARGET SYNC` beforehand succeeded. Both paths now call one shared
  `target_bl_sync_sequence()` helper, so they cannot drift apart again.
- **Stale `bootloader_synced` latch.** The flag was only cleared on a target-type
  change — never on a reset or power-cycle. So after any reset/power-cycle (including
  the ones SHADOWTRACE/SHADOWBYPASS perform) the Pico still believed it was synced,
  **skipped auto-sync**, and `TARGET BL` failed with "No response" without even trying.
  Now cleared in both `target_reset_execute()` and `target_power_cycle()`.
- **`TARGET I2C SYNC` desync.** The bus scan's bare address probe (address + STOP, no
  command frame) desynced the freshly-reset STM32 I2C bootloader, so SYNC's confirming
  Get then NACKed (while `TARGET I2C GET`, which skips the scan, worked). SYNC now
  re-enters the bootloader (clean reset) after the scan, before the Get.

### Added — SHADOWTRACE POR characterisation (`TARGET GLITCH SHADOWTRACE [samples] [reps] [hold_nrst]`)
- **`hold_nrst=1`** drives nRST low throughout the capture (core held in reset), to
  classify a trace feature as chip reset-exit activity vs a rig/rail/analog artifact.
  (Used to identify the dominant ~1.4ms POR dip as the reset-INDEPENDENT internal
  regulator/VCAP inrush — NOT the option-byte load.)
- **nRST-referenced output**: detects the GP15 nRST rising edge during capture and
  reports every row relative to it (`n=` column + `SHADOWTRACE_NRST_US:` line).
- **Un-clipped visualisation**: ASCII bars auto-zoom to the settled band (the rail-
  charge ramp no longer squashes plateau detail), plus a full-sample `SHADOWTRACE_CSV:`
  line for external plotting at arbitrary scale.

## [0.17] — 2026-10-05 — Fix RDP-campaign test apparatus + trustworthy I2CPROBE catch-state

### Added
- **I2CPROBE now reports catch-state** so its PC histogram is interpretable
  (audit gap): it reads **DHCSR before halting** (S_HALT/S_SLEEP → core was
  already stopped/waiting, PC is NOT a freshly-caught running addr) and **DFSR
  after** (HALTED bit → our halt caught it). Summary tallies clean-caught vs
  pre-HALTED vs pre-SLEEP vs EXC/faulted. Only clean-caught PCs locate running
  code; a histogram dominated by pre-HALT/SLEEP/EXC means the halt cannot catch
  the core there (and the earlier "core already in HardFault during I2C service"
  reading was a halt-intrusion artifact, not a target property).

### Fixed (test-validity bugs found in an audit of the v0.15 campaigns)
- **I2CPULSE PIO one-shot ignored BOTH sweep parameters.** `i2c_pulse_oneshot`
  (`glitch.pio`) read PAUSE via `out x,32` with autopull DISABLED, so `out`
  shifted stale OSR (= WIDTH) instead of the FIFO PAUSE, and the post-fire
  `mov x,osr` read an emptied OSR (= 0). Net: the LOW dip was a fixed ~1–2 cycles
  (~13 ns) at an offset tied to the WIDTH value, and the swept PAUSE/WIDTH did
  nothing. The ~4500-shot RDP1 result ("open-loop PIO sink cannot reach the
  corrupting band") therefore characterised a degenerate 13 ns pulse, not the
  intended window — **that negative is void.** Fixed: PAUSE is now pulled from the
  TX FIFO each shot (`pull block; out x,32`) and WIDTH is taken from Y (loaded once
  at start via `mov x,y`), so both parameters are live.
- **I2CGATE / I2CPULSE did not re-fire the warm-up frame after an in-loop
  re-entry.** The pre-loop ungated `0x02` warm-up (the first frame after a fresh
  entry always NACKs on a cold slave) was not repeated after the in-loop
  `i2c_bl_enter()` re-boots that follow a BOR/bus-dead. In an aggressive dip
  campaign (frequent BORs) the attempt right after each re-entry ate a guaranteed
  cold-slave NACK, which — with the rail dipped — was tallied as a "corrupted
  check HIT". Since RDP0 timing is calibrated by requiring corruption-rate > 0,
  this could validate the WRONG window and send the RDP1 search off-target. Fixed:
  a warm-up `0x02` frame is now fired after every re-entry in both campaigns.

### Changed — honest read classification (rdp-payload-check discipline)
- I2CGATE/I2CPULSE no longer count an **all-0xFF read as a "clean read / data path
  proven"** success. A blank/erased chip, a blocked read, and a poison return are
  indistinguishable at 0xFF, so all-FF is now reported as **INCONCLUSIVE**; only a
  **non-FF** read is meaningful (at RDP0 it must recover the known marker to prove
  the path; at RDP1 it is a dump). Summaries now split `non-FF/real` vs
  `all-FF/inconclusive` vs `read-fail`, warn when zero non-FF reads were seen
  (data path unproven), and no longer imply an RDP1 gated-NACK is a bypass.

## [0.16] — 2026-10-05 — SWD auto-attach-under-reset for sleeping targets

### Fixed
- **SWD now attaches to a running target that sleeps, without a manual `CONNECTRST`.**
  On a target whose firmware enters a low-power loop (`WFI`/`WFE`/STOP), the AHB
  bus clock is gated, so every AHB-AP *memory* access WAITs forever (ACK=0x2)
  even though the DP link and AP *register* access (IDR/CSW/TAR) stay alive. A
  plain `SWD CONNECT` therefore reported success while `IDCODE`/`READ`/`FLASH`/
  `HALT` all failed with "Could not read CPUID/debug registers". `swd_ensure_connected()`
  (the auto-connect used by every memory-touching SWD command) now probes real
  memory access with a DHCSR read after connecting; if it WAITs out, it escalates
  to connect-under-reset — vector-catching the core at the reset vector before
  firmware can re-enter the sleep loop — and re-checks. Verified on an
  STM32F103RB (Nucleo MB1136) whose firmware sleeps: plain `SWD IDCODE` now
  returns CPUID `0x411FC231` / STM32F1 Medium-density where it previously needed
  a hand-typed `SWD CONNECTRST`. The escalation is generic (any sleeping Cortex-M),
  only triggers when memory is otherwise unreachable, and prints a one-line notice
  when it halts the core under reset.
- **`SWD HALT` no longer resumes an already-halted core.** Its first step cleared
  C_HALT (enable-debug-without-halt) before requesting the halt; on a target that
  is only reachable while halted (sleeping/blank core caught under reset), that
  resume made it inaccessible and the re-halt timed out. `swd_halt()` now returns
  success immediately when the core is already halted (S_HALT + C_DEBUGEN set),
  which is also the correct answer for halt-when-already-halted. No change for a
  normally running target (it still falls through to the robust halt loop).

## [0.15] — 2026-09-30 — ROMGADGET: SRAM-boot ROM-gadget experiment (gate-2 mechanism)

### Added
- `TARGET GLITCH ROMGADGET [variant | 0xADDR]` — SRAM-boot stage2 -> boot-ROM gadget -> SWD recovery [F401]. Variants: 0=control (ROM read loop, SRAM source), 1=flash-plain, 2=flash+KEYR-unlock, 3=FPB reader-trick (stage2 programs FPB itself), 4=fetch-probe (blx a host-supplied ROM/flash address; `0xADDR` form), 5=data-read (stage2 loads from flash+ROM directly). Fault forensics in recovery: stacked-exception PC/LR, CFSR/HFSR/BFAR decode.
- `TARGET GLITCH ROMFPB` / `ROMFPBCTL` — FPB-remap of the boot-ROM RDP checker + gated I2C command exercise, and its no-patch control (concluded: FPB regs wiped by BOR; halt kills bootloader I2C).

### Changed
- `TARGET I2C GET` now enumerates each supported command with its AN4221 name (`00 GET | 01 GETVER | ... | 93 RU`) instead of a bare hex list; unknown codes print `?`.
- I2C bootloader timing property documented and bench-confirmed: the hardware-slave byte ACKs remove the USART path's milliseconds of sync/command/verdict jitter — frame boundaries are deterministic, which is what the I2CGATE/I2CPULSE campaigns use (STOP edge = t=0).
- ROMGADGET argument validation: non-numeric/garbage args and unknown variants emit explicit `ERROR:` lines (cli-errors rule).
- **`TARGET GLITCH I2CGATE [attempts] [mv]`** — brownout-dip the boot-ROM RDP check during the I2C command stretch, three rotating windows (cmd-byte / pre-STOP / post-STOP), verdict poll + full 16-byte read on ACK. Calibration mode at RDP0: NACK-on-dip = corrupted check, ACK + FF read = clean data path.
- **`TARGET GLITCH I2CPROBE [samples] [delay_us]`** — SWD-halt mid-stretch timing recon; dumps PC/xPSR + stacked fault frame + CFSR/BFAR. `delay_us 999999` = control (no 0x11 sent). Recon-only: a halt inside the read path gates the read.
- **`TARGET GLITCH I2CPULSE [attempts] [pause_lo] [pause_hi] [pause_step] [width]`** — PIO one-shot rail pulse (new `i2c_pulse_oneshot` program on the crowbar SM slot, INTERNAL mode): GP10 idles HIGH, dips LOW for `width` 6.67ns ticks after `pause` ticks; ns-resolution sweep. Re-anchored mid-campaign from the STOP edge to the cmd byte's ACK-slot SCL rise (new `i2c_bl_send_cmd_ackhook` primitive) — the verdict latches ~0.6us after that edge; post-frame hooks are ~400us too late.

### Findings (bench)
- I2CGATE calibration at RDP0 (200-shot run, 2.10V dips): post-STOP window corrupts the check ~47% (28 NACK / 31 ACK+clean-read); ≤2.3V never corrupts, ≤2.0V BORs (re-entry recovers). Data path proven: every ACK shot completed a clean read.
- I2CGATE at RDP1: 450 shots across 1.95–2.25V, zero false-ACKs — a µs rail dip flips pass→fail easily but cannot forge the precise `cmp == 0xAA00` false-pass. Rail-dip primitive ruled out for RDP1 bypass.
- I2CPROBE recon (RDP1 mule): the ROM core is ALREADY in HardFault (BFSR.IBUSERR at 0x1FFF03E2, the I2C wait-poll loop; timeout seed 0xAAAA via the 0x1FFF0C1C accept-helper) at every sampled delay 0µs–5ms — and even with no command sent — while the I2C slave hardware serves GET/GID/PROBE/verdicts autonomously. The gated-command verdict is NOT CPU-generated during the stretch; the "glitch the running rdp_locked() check" model was wrong for the I2C boot path.
- I2CPROBE operational notes: C_DEBUGEN survives nRST, so each probe sample must POR (power-cycle) before re-entering the bootloader; the first command frame after entry+GET always NACKs (warm-up frame fixes it); `delay_us` is capped at 1e6 (a huge delay busy-waits the whole main loop).
- I2CPULSE at RDP1 (~4500 shots, ACK-slot anchor, all geometries): zero ACKs, near-zero disturbance. Rail-depth map (50us ADC min-probe): divider geometry (1 sink vs 1 source) floors at ~2.71V width-independent — above the 2.1-2.28V corrupting band; zero-source geometry collapses the rail below BOR at ANY width (33ns suffices — no bulk holdup on this board). The open-loop PIO sink cannot reach the corrupting band; ADC feedback (the I2CGATE hook) is what makes a dip depth-controllable. A raw 0x02 liveness probe between shots wedges the slave's write path (alternating bus-dead) unless the full GETID response is drained — removed in favor of per-shot bus-dead logging.
- I2CPULSE operational notes: the gang pins must be re-released AFTER the entry sequence (power_drive() re-drives all three as SIO outputs), and re-ganged BEFORE i2c_bl_enter (its power-up uses gpio_set_mask, a no-op on input-released pins — released pins during re-entry left the target unpowered, a 100/100 bus-dead cascade).

# Changelog

All notable changes to the Raiden Pico firmware. The version is the string the
`VERSION` CLI command prints (defined in `src/command_parser.c`); bump it in the
same change (see the `version-bump` skill) and add an entry here.

Format loosely follows [Keep a Changelog](https://keepachangelog.com/). This file
was started at v0.7, so pre-0.6 entries are summarized from git history.

## [0.14.1] — 2026-10-01 — Fix SWD IDCODE zero-masking + unreachable SWD DISCONNECT

### Fixed
- **`swd_detect()` no longer masks failed CPUID/DBG_IDCODE reads as success.** It
  discarded the return value of `mem_read32()` for both reads, so a transient
  AHB-AP read failure right after a plain (un-halted) `SWD CONNECT` — the AP can
  race the target's own bus activity immediately after debug-power-domain
  power-up — still returned `true` with the caller's zero-initialized values.
  `SWD IDCODE` then printed `CPUID: 0x00000000` / `Chip: Unknown` as if that were
  real (but blank) silicon, which reads as "target not enumerating" even though
  the DP/AP link is fine. Now propagates the read failure so the CLI reports
  `ERROR: Could not read CPUID/debug registers` instead. `SWD CONNECTRST` was
  never affected (it halts the core first, avoiding the race).
- **`SWD DISCONNECT` was unreachable.** Its handler existed
  (`command_parser.c`), but the `swd_subcmds[]` allow-list used for
  sub-command matching didn't include `"DISCONNECT"`, so every call was
  rejected as `ERROR: Unknown SWD sub-command 'DISCONNECT'` before reaching
  the handler — including the cleanup calls used throughout the SWD test
  suite, which never asserted on the response and so never caught it.

## [0.14] — 2026-09-29 — STM32 bootloader over I2C (bit-banged)

### Added
- **`SWD STEP [n]`** — single-step the target core (ARMv7-M mask-interrupts-then-step
  DHCSR sequence). **`SWD ROMREAD <addr> <len>`** — F401 boot-ROM gadget flash-dump
  probe (single-steps the ROM's own `ldrb` read gadget past its software RDP check).
- **`TARGET I2C <SCAN|SYNC|GET|GV|GID|READ|WRITE|GO|PROBE|ERASE|RP|RU>`** — talks to
  the STM32 system bootloader over a bit-banged I2C master (AN4221), to test the I2C
  boot interface the F401 boot ROM initialises but AN2606 doesn't document. Reuses
  the target UART1 pins (**GP4=SCL, GP5=SDA**) since the bootloader locks to one
  interface, so UART-boot and I2C-boot can never co-exist; on the target these are
  the ROM's **I2C1 = PB6/PB7** (not PB8/PB9). Default 7-bit slave address **0x39**
  (decoded from the ROM: `OAR1=0x4072`), overridable per command. Handles clock-
  stretching (80 ms budget; measured worst case ~34 ms on write-commit) and the
  AN4221 command/ACK framing. Full command set: `SCAN` (probe 0x08..0x77), `SYNC`
  (enter+scan+Get), `GET`/`GV`/`GID`, `READ <addr> <len>`, `WRITE <addr> <hex>`,
  `GO <addr>`, `PROBE <cmd_hex>` (gate mapping), and destructive `ERASE ALL WIPE` /
  `RP CONFIRM` / `RU WIPE` (confirm tokens). New `src/i2c_bootloader.c`.
- Config_none tests cover the argument-validation paths.

### Verified (bench, F401 DEV_ID 0x433)
- I2C boot interface **is reachable** on the F401 at slave 0x39. At RDP0 the full
  command set works (Write DEADBEEF → READ-back verified).
- **RDP1 command gating mapped** (via `PROBE`): only **Get (0x00), GV (0x01),
  GID (0x02)** and the RDP-management pair **RP/RU** are accepted; **Read (0x11),
  Go (0x21), Write (0x31), Erase (0x44), Write-Protect (0x63) are all NACK'd**.
  Corrects an earlier hypothesis — there is **no command-level Write+Go bypass** at
  RDP1; the only remaining flash-read route stays the VCAP glitch of the ROM's
  Read-Memory RDP check.
- **Debugger-jump-to-ROM-gadget bypass tested and blocked.** At RDP1 the boot ROM
  (0x1FFF0000) is walled off the SWD debug port exactly like flash: AHB-AP reads
  fault (ACK=0x4) and the CPU won't execute ROM when PC is redirected there by the
  debugger (single-step retires nothing; SRAM steps fine as control). The 30 KB
  bootrom dump was only possible at RDP0, confirming ROM debug-access is RDP-gated.
  So the ROM's trusted flash read is reachable only via genuine boot flow — the
  glitch stays necessary.

## [0.13] — 2026-09-29 — SWD LEAKPROBE + flash-leak experiment (negative)

### Added
- **`SWD LEAKPROBE <addr>`** — atomic flash-read-leak probe: does a MEM-AP read of
  a (possibly RDP-blocked) address and captures the raw DRW data phase, RDBUFF, and
  sticky-error state with **no intervening error-clear**, so the per-command
  auto-clear can't wipe transient residue. Baselines with a known SRAM read to
  distinguish stale pipeline data from a real leak.

### Findings
- **Flash-read-leak experiment: NO LEAK (clean block).** Programmed an
  address-encoding pattern to flash at RDP0, re-locked to RDP1, and probed the CPU
  `ldr` path (HardFault, no data) and the debug MEM-AP path (`LEAKPROBE`: stale
  baseline + STICKYERR, no flash data). Flash data never leaves the flash-controller
  boundary. Recorded in `RDP1_DEBUG_MATRIX.md`.

## [0.12] — 2026-09-29 — SWD SCAN (DAP / CoreSight enumeration)

Feature branch (version tag distinguishes it from the parallel I2C branch; the
final number is assigned at merge).

### Added
- **`SWD SCAN`** — enumerates the ADIv5 DAP over SWD: Access Ports (reads each
  `AP_IDR`) and, for each MEM-AP, walks the CoreSight ROM table (`BASE` → entries
  → per-component `PIDR`/`CIDR`), naming components by their ARMv7-M debug base
  (SCS, DWT, FPB/BPU, ITM, TPIU, ETM). SWD-only — no JTAG needed. Powers up the
  debug/system domains first so AP reads work before any mem access.
  Bench-verified on STM32F401 at **both RDP0 and RDP1**: the debug topology
  enumerates identically when locked (PPB/ROM-table stays readable) even though
  application flash/SRAM MEM reads fault (ACK=0x4). Registered in the SWD matcher.

## [0.11] — 2026-09-28 — Explicit glitch-voltage arg + robust auto-detect

### Added
- **`[voltage_mv]` argument on `TARGET GLITCH BYPASS` and `SHADOWBYPASS`.** Establish
  the glitch depth once with `TARGET GLITCH SWEEP`, then pass it (millivolts, 0–3300)
  to skip re-sweeping every run. On BYPASS it sets the calibrated threshold directly
  and skips the sweep; on SHADOWBYPASS it ADC-gates the recovery dip to that depth
  instead of the legacy uncontrolled fixed-time low pull. Invalid/out-of-range values
  error at parse time (config_none regression tests added).

### Changed
- **`ensure_target_type()` now auto-detects the robust way `SWD IDCODE` does** —
  `target_power_ensure_on()` + `swd_ensure_connected()` + `swd_clear_errors()` before
  reading DEV_ID. The old bare `swd_connect()` path faulted (ACK=0x7) when a preceding
  glitch left the target mid-boot, so `SWEEP`/`BYPASS`/`SHADOWBYPASS` could no longer
  self-set the target. Now they recover and detect on their own.

## [0.10] — 2026-09-28 — STM32F4 RDP1 BYPASS + F4 flash-controller support

### Added
- **STM32F4 RDP1 BYPASS payload.** `TARGET GLITCH BYPASS` is now per-family via a
  `get_rdp_bypass_payload()` selector: F1 unchanged, **F4 added** (F4 peripheral
  map — RCC 0x40023800, GPIOA AHB1, USART1 PA9/AF7 @115200 — plus the FPB reader
  trick F4 needs to read flash from SRAM-executing code under RDP1). F2/F3 return
  an explicit error. Payload `stm32_payloads/f4/rdp_bypass.S`.
- **`TARGET GLITCH SHADOWCHAR [n]`** — M1 of the deterministic POR option-byte
  shadow-load glitch plan. Power-cycles the target and timestamps `t_vdd` (VDD
  rising through ~2.0 V on ADC GP26) and `t_nrst` (nRST/GP15 release after POR)
  over N iterations, reporting the `[t_vdd, t_nrst]` window (where the option-byte
  shadow load happens) plus nRST jitter — i.e. how lockable a timed glitch delay
  can be. Non-destructive; runs at RDP0 or RDP1.
- `rdp-payload-check` skill (prove an RDP flash payload reads real flash at RDP0
  before trusting any RDP1 result) and `tty-contention-check` skill (`fuser` the
  serial port before use — empty CLI reads usually mean a second terminal, not a
  dead device).

### Fixed
- **F4 flash-controller support** — SWD flash erase/write/fill worked on F1 but
  failed on F4. Fixed in `swd.c`: `flash_wait` reads BSY at **bit 16** (F4/L4), not
  bit 0; F4 erase/program clear the sticky SR error/EOP flags first; `flash_unlock`
  is **idempotent** (on F4, re-writing KEYR while already unlocked re-locks it — the
  double-unlock that broke erase+write). `SWD FILL` flash chunk capped at the 2 KB
  buffer (F4's 16 KB sector `page_size` over-read it). All 16 SWD subcommands now
  verified on an F401 (SRAM full 96 KB, flash, system memory, peripherals, regs).

## [0.9.1] — 2026-09-27 — RDP1 deep-sleep control test (research/diagnostic)

### Added
- **`TARGET GLITCH CLEANWAKE`** — a glitch-free control test for the STM32F1 RDP1
  investigation. Uploads an SRAM payload, resumes with `C_DEBUGEN=1`, detaches
  SWD, and lets the payload run autonomously: it announces itself (`CLN0`), enters
  STOP, self-wakes via RTC (~2 ms, `WAKE`), reports its own `DHCSR` + `FLASH_OBR`,
  then attempts a direct flash read. Payload: `stm32_payloads/f1/rdp_cleanwake.S`.

### Changed
- `TARGET GLITCH HALT` diag payload (`stm32_payloads/f1/rdp_bypass_diag.S`) now
  reads flash with a direct `ldr` instead of the F2/F4-only FPB "reader" trick
  (unneeded and fault-prone on F1).

### Findings (bench, F1 at RDP1; BYPASS as proven control)
- Deep sleep genuinely disconnects debug on F1: resumed with `C_DEBUGEN=1`, after
  the autonomous STOP/wake the payload read back `C_DEBUGEN=0` (it never writes
  DHCSR). **But this does not bypass RDP1** — `FLASH_OBR RDPRT=1` and the read
  faults. RDP1 is the flash-controller POR latch, independent of debug state; only
  the voltage glitch corrupts it. On F1, SRAM code reads flash directly once RDP is
  down — the FPB reader trick is an F2/F4 requirement, not F1.

## [0.9] — 2026-09-27 — External PSU control (TENMA / Multicomp Pro 72-2540)

### Added
- **External programmable PSU control.** New `PSU` command family
  (`VOLT/CURR/ON/OFF/STATUS/ID/RELEASE`) driving a TENMA 72-2540 / Korad-protocol
  supply over UART1 routed to GP10/11 (9600 8N1) via the RP2350 alternate
  funcsel. `src/psu.c` + `include/psu.h`. Needs a MAX3232 on the PSU's RS-232 DB9.
- Mutually exclusive with the GP10/11/12 target power group: a PSU command
  releases the power group and claims the pins; `TARGET POWER` refuses while the
  PSU holds them (run `PSU RELEASE`). New `power_group_release()` in target_uart.c.
- **Verified end-to-end on real hardware** through the Pico: Pico GP10/11 →
  YL-97 (MAX3232) → RS-232 DB9 → 72-2540. `PSU ID` returns the unit's identity
  (tested on `Multicomp Pro 72-2540 V6.1` and `TENMA 72-2540 V5.9`), `PSU VOLT`/
  `CURR` set and read back, `PSU ON`/`OFF` drive the output with the correct
  STATUS decode (bit0 CV/CC, bit4 beep, bit5 lock, bit6 output), `PSU STATUS`
  reports live Vout/Iout, and the `TARGET POWER` mutual-exclusion guard fires.
  Protocol: 9600 8N1, no terminator; `VSET1:NN.NN`/`ISET1:N.NNN` write formats.
  Wiring note: the RS-232 DB9 needs pin-5 GND common to the converter, and the
  converter↔PSU link must be wired for the DB9 orientation (both are DCE).
  config_none tests cover the CLI error/parse paths.

(Version 0.10 is the separate STM32F4 BYPASS branch, still bench-pending; the two branches
reconcile at merge time — this PSU work lands first as 0.9.)

## [0.8] — 2026-09-19 — Pico 2 W support + Target/GRBL UART bleed fix

### Added
- **Pico 2 W support.** The status LED is now board-aware via the SDK's
  `PICO_DEFAULT_LED_PIN` (GP25 on Pico 2). On the Pico 2 W the LED is on the
  CYW43 chip and GP25 is its chip-select (WL_CS), so the firmware no-ops the LED
  instead of driving GP25 — no wireless stack pulled in. New `BOARD=pico2_w`
  build option; `PINS` output is board-aware.

### Fixed
- **Target↔GRBL UART1 "TTL bleed."** `target_initialized` latched true and was
  never cleared when GRBL took UART1 (GP8/9), so a `TARGET SEND` / bootloader /
  ISP command after any GRBL command wrote to UART1 while it was still on GP8/9,
  bleeding bootloader traffic onto the GRBL controller. Target TX now
  auto-reclaims UART1 to GP4/5 (via `target_uart_ensure_active()`, applied to
  the send and STM32/LPC ISP-entry paths) and prints
  `OK: UART1 reclaimed from GRBL for Target (GP4/5)`. The manual `TARGET SYNC`
  after GRBL is no longer required. Verified electrically with dual FTDI probes.

## [0.7] — 2026-06-08 — ChipSHOUTER command fixes + hardening

### Fixed
- `CS FAULTS` now sends `get fault` (was `get faults_current`, which the
  ChipSHOUTER console rejected with "Command Not Found").
- `CS HVOUT` now sends `get voltage` (was `help`, which dumped the command list);
  reports the capacitor-bank charge voltage — set value plus the measured HV when armed.
- `CS TRIGGER HW` now also sends `set hwtrig_term 0` (high-impedance). The 50 Ω
  default (restored by every `CS RESET`) held the trigger input below its 2 V
  threshold for the Pico's 3.3 V GP2 GPIO, so the CS armed/charged but never fired.
- `CS TRIGGER SW` sends `set hwtrig_term 1` (was the invalid `True`) and no longer
  sends the invalid `set emode True`.
- `glitch_heatmap.py`: on `cs_error`, retry cheaply and only `CS RESET` + cool down
  once faults **persist** (was resetting on every transient, which stalled scans /
  thrashed; combined with a CS that trips without the literal "fault" string).

### Host tooling (`glitch_heatmap.py`)
- New `--drop N` (default 1): quickmap drops the voltage only after **N consecutive
  non-normals**, instead of on the first hit — so a single noise hit no longer moves
  the voltage. A normal breaks the hit streak (and vice-versa).
- New `--pause N` (default 0): glitch PAUSE in 150 MHz cycles is now a CLI arg
  (was hardcoded to 5000). Note: the LPC1114 success in `SUCCESS_FOUND.md` was at
  PAUSE 0, but this target's CRP-check window opens later — effects appear at
  PAUSE ≈ 3000–5000, nothing at 0/1000.
- `--shots` is now a **per-voltage** cap in quickmap, not a per-cell cap: the voltage
  descent always continues to the floor (`CS_VOLTAGE_MIN`); the cap only stops a
  non-converging single voltage from looping forever.

### Added
- `CS VOLTAGE` / `CS PULSE` argument guardrails: range-validate (150–500 V /
  80–1000 ns) and reject garbage/out-of-range **before** sending to the CS.
- CS replies are scanned for "Command Not Found" and surfaced as an `ERROR`, so a
  bad firmware command string can no longer masquerade as success.
- `config_none` regression tests for the CS guardrail error paths (`TestCsCommands`).

## [0.6] — 2026-06-07 — Crowbar EXTERNAL power mode + cleanup (PR #8)

### Added
- EXTERNAL crowbar power mode: `TARGET POWER EXTERNAL` re-tasks the GP10/11/12
  group — GP10 = supply enable, GP11 = PIO-driven crowbar gate (AHIGH/ALOW idle
  polarity), GP12 = spare. The gate emits the same waveform as GP2 via a 2nd
  pulse_generator SM on PIO0 SM3, with a soft-disarm so multi-pulse trains finish.
- Auto-power-on at the `TARGET SYNC` / `SWD CONNECT` choke points, with a
  cold-target settle delay before the first transaction.
- Power-test safety gating (`--config=power-int` / `--config=power-ext`) and a
  reboot-based boot-power-default regression test.

### Changed
- `TARGET POWER MODE <X>` → `TARGET POWER <X>` (the `MODE` keyword was dropped).
- Boot power default flipped to OFF (de-energized) in both modes.
- ADC channels renamed to the official 0-based numbering: `ADC 0` = GP26,
  `ADC 1` = GP27 (the old `ADC 2` now errors).

### Removed
- The never-implemented PLATFORM command and its abstraction
  (`platform.c`/`.pio`/`.h`, `PLATFORM_GUIDE.md`).

## [0.5] and earlier

Predates this changelog. Highlights from git history: the EXTERNAL power mode with
the PIO crowbar gate on GP11, the `pins` GPIO-assignment skill, shared host-script
tooling (CLI colors + Rigol scope helpers), the ADC-gated `VMIN` glitch primitive,
and the LPC/STM32 bootloader + bit-banged SWD/JTAG support. Initial public commit
was v0.3. See `git log` for detail.

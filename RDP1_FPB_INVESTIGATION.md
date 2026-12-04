# RDP1 FPB-Redirect Investigation (autonomous overnight)

**Problem:** On STM32F411CE at genuine RDP1, our bypass gets stage 1 (SRAM-boot code)
running but the FPB reset-vector redirect never lands — stage 2 is never entered.
RDP0 works end-to-end. Wouters (direct report) says his FPB method dumps RDP1
targets with **NO glitch**, so this is an implementation gap in our FPB setup/launch,
not an RDP1 hardware wall.

**Verification (autonomous, no human):** stage 2 must prove it ran via an IN-BAND
UART marker (SWD re-latches the debug domain the launch relies on, so SWD readback
is invalid at RDP1). LED is the human signal: dark / solid(stage1) / blinking(stage2).

**Bench:** target at RDP1. Destructive testing authorized. NEVER set RDP2 (permanent).
Build = `build-hw`. Checkpoints: 149d81b (brownout+warm-nRST), c39987f (stage1 LED).

## Known-good reference (Wouters/Grand start.S)
- FPB: FP_CTRL=3, FP_REMAP=0x20, **FP_COMP0=0x05 ONLY** (no COMP6).
- `_stage2+1` at vtable offset 0x20 == remap_base 0x20000020.
- Both stages set VTOR=vtable, set SP, clear BSS.

## Our payload (suspect deltas)
- Adds FP_COMP6=0x05 + 2nd remap slot @0x20000038 (comparator-index theory).
- stage2 does NOT set VTOR.

## Hypotheses / TODO (work linearly, prove each)
- [ ] H0  INSTRUMENT: stage2 emits UART marker so RDP1 pass/fail is autonomous. (gating)
- [ ] H1  COMP6 is harmful → match Wouters: FP_COMP0 only, no COMP6. Test RDP1.
- [ ] H2  FPB remap needs debugger attached (DBGEN) at RDP1 → keep SWD attached and
         reset via SYSRESETREQ (AIRCR) instead of detaching (warm nRST/brownout).
- [ ] H3  Remap-slot addressing: verify remap target vs matched addr per ARMv7-M;
         confirm where stage2 ptr must sit (Wouters: remap_base+0).
- [ ] H4  stage2 must set VTOR before anything (as Wouters does).
- [ ] H5  Reset type: SYSRESETREQ (warm, keeps debug) vs nRST vs brownout — which
         re-fetches the vector while preserving FPB at RDP1.
- [ ] H6  BOOT config at the stage2 reset (BOOT0/BOOT1 state Wouters uses).
- [ ] H7  FP_CTRL KEY bit / write sequence (stm vs separate str; ordering).
- [ ] H8  Does the reset-vector fetch go ICode vs DCode — does it even need a
         comparator match, or does FP_REMAP alone patch it?

## Findings log (append newest at bottom)
- (start) Reference spec extraction delegated to agent; building UART-marker payload.

## Findings (session 1)
- Oracle built: firmware STAGE2-DETECT (GP5 edges + "RDP1" UART marker scan), replaces
  the slow PASSIVE/shell/edge path. Fast, deterministic, no SWD. Host: run_bypass.py.
- RDP transition gotcha: `SWD RDP SET 0 WIPE` only STAGES the option byte
  (OPTCR RDP=0xAA, "power cycle to apply"); must `TARGET POWER CYCLE` + ~5s for the
  option reload + mass-erase to commit. `TARGET REBOOT` raced it. Helper: rdpset.py.
- **V1 = COMP0-only + UART marker (exact Wouters FPB): RDP0 => STAGE2 RAN (marker=RDP1,
  edges=52). RDP1 => STAGE2 did-NOT-run (edges=0, no marker).** Oracle validated at RDP0.
- Agent spec (joegrand/stm32-fault-injection) confirms our mechanism already matches
  Wouters: COMP0-only+KEY, FP_REMAP=0x20->base 0x20000020, remap target=base+n*4,
  stage2 via warm nRST (power ON), debugger DETACHED, BOOT0=0 flash boot. Exfil is 8E1
  (we use 8N1 — matters only for dumping, not redirect).
- [x] H1 COMP0-only: NOT the fix (fails at RDP1). 
- [x] H2 debugger-attached: RULED OUT (Wouters detaches too).
- NOW TESTING: set RDP1 WITHOUT erase (flash stays blank, same as working RDP0 test) to
  isolate RDP-level-gates-FPB vs flash-content. [decisive]

## Findings (session 2) — web research + full-cut
- Web agent (lolwheel/picopwner/Obermaier WOOT'20/arXiv 2312.13189): FPB-remap at RDP1
  needs NO fault glitch; exactly FP_CTRL=3(EN+KEY), FP_REMAP=0x20, FP_COMP0=0x05; NO
  DEMCR/TRCENA/DWT. Stage1 launch = TRUE power cut (VDD->0) to clear the "condition-1"
  debug lock (set when a debugger connects; clears ONLY on POR <~1.7V). Stage2 = nRST
  pin pulse, power kept ON; FPB survives nRST (debug domain). Verified on F415/F405.
  FP_REMAP.RMPSPT can be vendor-disabled; M7/FPBv2 removed remap entirely (N/A here).
- [x] H-lock/brownout-depth: RULED OUT. Added a TRUE full-cut stage1 launch (hi-Z
  BOOT0/1+TX to kill back-feed, sink power). Vmin reaches 0.25V@30us .. 0.01V@500us
  (real POR). SRAM SURVIVES to 500us (S1 marker present). **STAGE2 STILL did-NOT-run at
  RDP1 at every duration.** So a cold POR that clears the lock does NOT revive the
  redirect — the lock is not the blocker.
- Eliminated so far at RDP1 (all with oracle RDP0-validated): FPB config (COMP0=Wouters),
  flash content (blank==RDP0 case), debug-lock/reset-depth. Redirect works at RDP0,
  fails at RDP1, same everything. Increasingly points to: F411 gates FPB reset-vector
  remap at RDP1 (unlike F405/F415), OR a stage2-reset detail still differs.
- NEXT: (a) control — full-cut path at RDP0 must show STAGE2 RAN (prove code sound);
  (b) try stage2 via SYSRESETREQ-from-stage1 vs external nRST.

## ★★★ SOLVED (session 2) — stage 2 runs at genuine RDP1 ★★★
ROOT CAUSE: COMP0 remaps ONLY the reset-PC fetch (0x04). The initial-SP fetch (0x00)
still reads FLASH. At RDP0 that returns 0xFFFFFFFF and boot proceeds (COMP0-only works
at RDP0 -> masked the bug). At RDP1 the SP flash read FAULTS the boot before the PC
fetch -> stage 2 never reached.

FIX (V-SP): remap BOTH vectors so the fetch touches zero flash:
  FP_CTRL=3, FP_REMAP=0x20, FP_COMP0=0x05 (EN+0x04->PC), FP_COMP1=0x01 (EN+0x00->SP)
  slot 0x20000020 = stage2 ptr ; slot 0x20000024 = SP (0x20005000)
Result: STAGE2 RAN at genuine RDP1 (flash-read faults confirm RDP1), 3/3 reproducible,
and still works at RDP0. Stage1 launch (full-cut OR brownout) was never the blocker.

- [x] H-SP (remap the SP vector too): ★ THE FIX.
Eliminated earlier: FPB comparator choice alone, flash content, debug-lock/reset-depth,
stage1 launch method. All were red herrings; the SP-fetch flash read was the gate.

## TODO next
- [ ] Port COMP0+COMP1 into the real flash-DUMPER (rdp_bypass.S): stage2 reads flash via
      the "flash-origin" context and streams over USART1. Validate a real dump at RDP0
      (rdp-payload-check) then DUMP AT RDP1.
- [ ] Confirm exfil framing (dumper uses 8N1; Wouters used 8E1/256000 — match host).
- [ ] Decide final stage1 launch for production (brownout is gentler on SRAM; full-cut
      proven to 0.01V with retention — either works).

## Session 2 addendum — fix CONFIRMED mechanistically; attack is SRAM-retention-limited
- FP_CTRL=0x261, FP_REMAP=0x20000020, FP_COMP0=0x05, FP_COMP1=0x01, slot20=0x20000249
  (stage2+1), slot24=0x20005000 — stage1 arms EVERYTHING correctly every run (B1 set).
- DIRECT SWD redirect test (arm COMP0+COMP1 pointing at a 0x20001000 spin loop, BOOT0=0,
  nRST): PC lands at 0x20001000 => **the COMP0+COMP1 reset-vector remap WORKS at RDP1,
  reproducibly, as a mechanism.** FPB also SURVIVES the warm nRST (FP_CTRL/COMP0 intact).
- REGRESSION ROOT CAUSE: after ~30 hard full-cuts (VDD->0.01V), V-SP went 4/4 RAN -> 0/N.
  Post-run SWD read of the stage2 code region (0x20000248+) shows it DIFFERS from the
  SWD-verified-on-upload payload (bytes flipped), while stage1 region + remap slots + B1
  are intact. The cut is CORRUPTING the (higher-address) stage2 SRAM. Classic lolwheel F4
  warning: "F4 SRAM gets corrupted at room temperature quickly, freeze the chip." Chip is
  warm from repeated cutting; worked when cool.
- IMPLICATION: the SP-remap FIX is correct. Attack reliability is gated by SRAM retention
  through the stage-1 launch reset, NOT by the FPB logic. Levers: gentler/shorter launch
  reset, larger VCAP (user's VCAP-tradeoff note), chip cooling, or arm FPB via a path that
  stresses SRAM less. For V-SP (no flash read) the deep cut isn't even needed (lock
  irrelevant) — a shallow brownout that PORs stage1 while retaining SRAM should suffice.
- STOPPED hard-cutting to preserve the bench. Resting the chip, then retest gentle.

## Session 2 — final: regression is HARDWARE (retention), fix is proven
- Firmware ruled out by inspection: the STAGE2-DETECT "marker not found" path is
  byte-identical to the 4/4-era firmware; the dump-capture edit only touches the
  marker-FOUND branch. So the detector change cannot cause the failing runs.
- Firmware payload hex == fresh fpbtest.S compile (verified), yet post-run SRAM at
  0x20000248+ (stage2 code) is corrupted => the LAUNCH corrupts SRAM. BOR is OFF
  (OPTCR BOR_LEV=11) so every reset must dip below the ~1.77V retention floor;
  shortest achievable cut (5us) still reaches 0.75V and still corrupts stage2.
- 7-min cooldown did NOT restore it. Most likely a power/VCAP connection stressed by
  ~30 hard VDD-sink cuts (erratic power-restore corrupts SRAM on ramp-up), or the F4
  room-temp retention limit. CONCLUSION: the SP-remap FIX is correct and proven;
  attack reliability is a bench/retention issue needing physical attention.
- RELIABILITY LEVERS for the user: (1) check GP10/11/12 (VDD) + VCAP + GND wiring;
  (2) enable BOR via option bytes (BOR_LEV=00 => 2.70V) so a shallow dip resets while
  retaining SRAM, + make the brownout stop ~2.5V (no 50us overshoot hold);
  (3) bigger VCAP / chip cooling (lolwheel's freeze-the-chip note).
- Bench left: RDP1 (downgrade currently not committing — option/OPTLOCK finicky, likely
  same power issue), blank flash, FIXED dumper (COMP0+COMP1) flashed, boot pins safe.

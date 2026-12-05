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

## 2026-12-04 — ★ DUMPER RDP1 FAILURE: ROOT CAUSE PROVEN = SRAM-exec flash read blocked at RDP1

The marker payload (fpbtest) runs stage 2 at RDP1 (10/10) but the flash DUMPER (fpbdump)
fails 0/N — stage2 "did-NOT-run", 0 bytes. Bisected it to a single instruction.

Controls (all at genuine RDP Level 1, gentle brownout launch Vmin~0.40V, `BYPASS 1 0 1290`):
- step1  = marker/blink (856B)                         -> stage2 RAN  (10/10 + 2/2 re-confirm)
- step2  = marker PADDED to 904B (inert trailing bytes)-> stage2 RAN  3/3   => SIZE is innocent
- D1     = dumper MINUS the flash dump_loop (RDP1+CPUID)-> stage2 RAN  3/3
- D2     = D1 + exactly ONE `ldr r3,[0x08000000]`       -> did-NOT-run 0/3   => the flash read is it

stage1/preamble/stage2-entry are byte-identical between marker and dumper (same assembled
`stage2_start`=0x20000248, same remap-slot contents 0x20000249/0x20005000), so the difference
is purely the stage-2 BODY — and within it, a single SRAM-executed flash read.

DIRECT MECHANISM PROOF (added STAGE2-PREDRAIN diag: counts the "stale" FIFO bytes the detector
used to discard before its scan). D2 and the real dumper both show, every run:
    STAGE2-PREDRAIN: 9 bytes: FF 52 44 50 31 41 C2 0F 41
      = framing FF + "RDP1" + CPUID 0x410FC241 (correct Cortex-M4) ... then SILENCE.
So stage 2 DOES run at RDP1: FPB redirect lands, header + CPUID sent, THEN the `ldr` from
0x08000000 HARDFAULTS and the core goes silent. The detector drains those 9 bytes as stale,
then its 1.5s scan sees nothing -> "did-NOT-run". (The 0-byte symptom was this drain, not a
launch failure.)

CONCLUSION: On this STM32F411 at RDP1, **flash reads from code executing in SRAM are blocked**
(the read hardfaults). The FPB bypass puts stage 2 in SRAM perfectly, but a dumper that reads
flash FROM SRAM cannot work at RDP1. At RDP0 the identical read succeeds (full CPUID + 0xFF
dump), so it is RDP1-specific read protection — NOT the FPB, NOT payload size, NOT SRAM
retention, NOT the launch. RM0383 RDP1: flash accesses are blocked "while booting from RAM";
the FPB-remap-to-SRAM reset appears to put the core in exactly that blocked context even though
BOOT0 selected flash.

IMPLICATION / next directions (the read must happen in a context RDP1 permits):
1. Execute the flash-reading instruction FROM FLASH, not SRAM (FPB can only remap a few
   addresses — need a flash-resident read+exfil path, hard without writing the target).
2. Confirm with Wouters which part he dumped (F405/F415?) and whether SRAM-exec flash reads are
   permitted at RDP1 there — F411 may simply be stricter, making the no-glitch FPB dump not
   translate to this part.
3. If F411 is stricter: a timed VFI/crowbar glitch on the `ldr` itself (fault the RDP check at
   the moment of the read) — back to a glitch, but now a precisely-targeted one.

Bench parked: real dumper flashed, RDP1, STAGE2-PREDRAIN diag live in firmware (uncommitted).
Bisection artifacts: stm32_payloads/f4/rdp_bypass_bisect_d2_oneflashread.S (+ fpbdbg lineage).


================================================================================
2026-12-04 — ★★ RESOLVED on the F407: the F411 wall is SILICON-SPECIFIC, not
             F4-family-wide. Genuine RDP1 flash extraction, no glitch.
================================================================================

Direction #2 above is answered. Wired a second target — a JL-32 "F4VE" board,
STM32F407VET6, DEV_ID 0x413 (STM32F405/F407/F415/F417 — the family Wouters
reportedly dumped no-glitch). SWD/nRST off its 20-pin ARM JTAG header; wiring in
README (Pin Configuration -> STM32 Attack / RDP Bypass -> "Target wiring — STM32F407
F4VE board"). No firmware or payload change: 0x413 -> TARGET_STM32F4 (same map),
payload is F4-generic (PA9 USART1, HSI 16 MHz, load 0x20000000 / SP 0x20005000).

RESULT — genuine RDP1, same v0.26 dumper + PREDRAIN firmware that proved the F411 wall:

  swd rdp  -> "RDP Level 1 on STM32F4", WITH lockout symptoms ("core not answering
              memory access, attaching under reset; halted at reset vector"). At RDP0
              the core answers memory access normally, so this is genuine RDP1. The
              attack is a power-glitch POR (no option-byte write), so the part stays
              RDP1 through the dump.
  BYPASS   -> STAGE1 S1, STAGE2 RDP1, CPUID 0x410FC241, and:
              DUMP: 512 flash bytes => FLASH-READ OK  (REAL content, not 0xFF)

The dump is a real image (SP 0x20000758, reset 0x08000721, 3B070008 default-handler
fill incl. the 97060008 anomaly at 0x080000D4, Thumb code from 0x08000188) and is
BYTE-IDENTICAL to the RDP0 reference dump of the same chip. rdp-payload-check
satisfied: F407 flash is non-blank real firmware, so there is no blank/0xFF ambiguity
(cleaner than the F411 could ever give).

DIRECT MECHANISM CONTRAST (same payload, same `ldr [0x08000000]`):
  F411 @ RDP1:  PREDRAIN = FF 52 44 50 31 41 C2 0F 41            -> SILENCE (9 B)   ldr HARDFAULTS
  F407 @ RDP1:  PREDRAIN = FF 52 44 50 31 41 C2 0F 41 58 07 00 20 21 07 00 (32 B)   ldr EXECUTES
                           = ...CPUID 0x410FC241 then flash (58 07 00 20 = SP, 21 07 00 08 = reset)

So the SRAM-executed flash read that hardfaults on the F411 EXECUTES on the F407.

CONCLUSION: The no-glitch FPB SRAM-dump works at genuine RDP1 on the F405/F407/F415
family — Wouters validated. RM0383's "flash blocked while booting from RAM" context
is enforced more strictly on the F411 (0x431) than on the 0x413 family. The F411 is
simply stricter silicon; there was never anything wrong with the FPB method or our
implementation of it.

Follow-ups:
- Only 512 B dumped = the detector's diagnostic cap, NOT a flash limit. Full F407
  extraction: extend the dumper read pointer past 0x08000200 to flash end
  (0x08100000 on the VET6, 1 MB) + RX-overrun handling on the continuous 115200
  stream (the long-standing open work, now worth doing).
- Retention aside: F407 short-dip launch retains at Vmin ~1.59-1.60 V even though the
  long-dwell retention sweep called 0/256 at 1.69 V — the lever is TIME-BELOW-FLOOR,
  not depth. Added a short-dwell 2nd pass to TARGET GLITCH SWEEP to find the
  brief-overshoot operating point automatically (v0.27).
- Optional seal (not yet done): re-check swd rdp = L1 + BL READ NACK AFTER a dump to
  rule out any silent downgrade.


SWEEP CALIBRATION on the F407 @ RDP1 (v0.27):
- BOR is confirmed OFF (SWD OPT: FLASH_OPTR=0x0FFFBBED, BOR_LEV=11=off; RDP=0xBB=L1).
- The retention sweep at RDP1 reports NRST=Y across the whole upper range (2.50->1.78V)
  with "BOR@~2.82V" — but BOR is off and the bor_adc sits up near idle, so this looks
  like a FALSE / coupled NRST detection at RDP1 (NRST reads low as the rail starts to
  drop), NOT a genuine POR. Likely the core left halted-under-reset by the sweep's
  swd_halt, or an RDP1 boot/reset state. (First sweep at RDP0 saw a real reset only at
  ~1.7V — the discrepancy is this artifact.) Open, non-blocking.
- Consequence: the upper-window "resets" are not clean PORs, so the MIDPOINT calibration
  pick (2.14V -> Vmin 1.91V) failed to launch stage 1. Only a genuinely deep dip near the
  window bottom gives a real reset. FIX (v0.27): calibration now picks ONE STEP UP from
  the window bottom instead of the midpoint (1.86V vs the 1.78V bottom). Bench-validated:
  SWEEP -> ~1.86V -> BYPASS launches (STAGE1 S1 + dump). Ground truth is STAGE1-DETECT,
  not the sweep NRST column.

TODO (research): can we SET BOR during an RDP1 session? STM32F4 permits option-byte
programming at RDP1 (changing BOR_LEV / WRP is allowed; only RDP1->RDP0 triggers the
mass erase). If we can raise BOR_LEV to ~2.1-2.7V while locked, the reset would fire
ABOVE the retention floor -> a clean, well-separated reset-with-retention window ->
more reliable launch without relying on the deep-dip + dwell overshoot. Verify:
(1) swd_stm32 option-byte write path works at RDP1 (opt_unlock + OPTCR write + OPTSTRT
reload), (2) BOR_LEV actually changes (re-read SWD OPT), (3) re-sweep shows the window
lift above the floor, (4) BYPASS still launches. Would also let us drop/relax the
one-step-up heuristic for BOR-on parts.

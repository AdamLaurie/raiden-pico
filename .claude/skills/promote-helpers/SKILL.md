---
name: promote-helpers
description: >
  Don't throw away working code. Before running a non-trivial script inline
  (heredoc / `python3 -c` / an unsaved scratchpad one-shot), and again once it
  works, decide whether it should be PROMOTED: a reusable bench procedure to a
  saved `scripts/` file, and a reusable function to the shared helper library it
  belongs in (e.g. `.claude/skills/rigol-scope/rigol.py`). Invoke whenever you
  are about to write a one-off script, a background measurement/sweep task, or a
  function that duplicates logic that already lives (or should live) in a helper.
---

# Promote temporary scripts to permanent helpers

A measurement, sweep, or capture you run once you will almost certainly run
again — the next campaign, the next target, the comparison run tomorrow. An
inline script (`python3 -c`, a heredoc, a background task body) **leaves no file
behind**: when the task ends the code is gone, and the next session re-derives it
from scratch (or worse, slightly differently). On this project that has already
cost a full 200-shot jitter + reliability measurement script — run inline
overnight, never saved, unrecoverable the next morning even though its *results*
were documented.

## The rule

**Before** you run anything beyond a trivial one-liner, and **again** the moment
it works, ask two questions:

1. **Is this procedure reusable?** (a bench measurement, a sweep, a capture
   sequence, a flash+test cycle, anything with arguments or a loop) → **save it
   as a file** before you run it, don't inline it. A real bench procedure belongs
   in `scripts/` (version-controlled, discoverable, reusable); a session-scratch
   experiment belongs in the scratchpad as a named `.py` — never only in a
   heredoc or `-c` string, and never only inside a background-task body.

2. **Does it contain a reusable function?** (SCPI comms, delay/stat measurement,
   Pico CLI send/recv, waveform edge-finding, PSU control) → **put that function
   in the shared helper library it belongs to**, not a private copy:
   - scope / SCPI → `.claude/skills/rigol-scope/rigol.py` (`Scope` class)
   - PSU over USB → `scripts/psu_usb.py`
   - Pico CLI I/O → the common place a `pico()` / `cmd()` helper already lives
   If you just wrote `pico()` / `cmd()` / `rise()` / an edge-finder for the Nth
   time, that is the signal: promote it, then import it.

## How to decide fast

- **Run-once, zero reuse, throwaway** (a quick `VERSION` check, a one-field
  query): inline is fine.
- **Anything with a loop, a sweep, arguments, statistics, a capture, or a
  "we'll compare this later"**: save it as a file FIRST. The cost of a file is
  nil; the cost of losing it is re-deriving the whole thing.
- **A function you've now written twice**: move it to the shared helper and
  import it. Duplicated bench logic drifts and the copies disagree.

## When promoting to `scripts/`

- Give it a clear name and a top docstring (what it measures, what wiring it
  needs, example invocation).
- Make the parameters CLI args (argparse) or clearly-marked constants, not
  buried literals, so the next run (different target / trigger / count) is a flag
  change, not an edit.
- Import shared helpers rather than re-pasting them (`from rigol import Scope`,
  `psu_usb`, the Pico CLI helper).
- It touches the CLI or hardware? the `cli-errors` / `version-bump` / `pins`
  disciplines still apply to what it drives.

## When adding to a shared helper library

- Keep the helper's existing style and comms method (don't reintroduce a second
  way to talk to the scope/PSU/Pico).
- A genuinely general method (e.g. "measure rising→rising delay with stats",
  "fire one UART-trigger glitch shot") earns a method on the class; a
  one-campaign specific is better as a `scripts/` file that *uses* the class.

## Not this

- Don't gold-plate a true throwaway into a framework. The point is: **save what
  you'll reuse, share what you'll reuse, before it evaporates** — not to turn
  every one-liner into a module.

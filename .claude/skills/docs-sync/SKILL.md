---
name: docs-sync
description: Keep the docs and CLI HELP in step with the code — the README CLI reference, CHANGELOG, in-firmware HELP text, and the VERSION string must all match what command_parser.c actually dispatches. Invoke whenever you add/rename/remove a CLI command, change its syntax/args/sub-commands, or are asked to verify that the docs / HELP are correct (an audit pass). Complements cli-errors (which requires the update in the same change); this one verifies they are actually correct.
allowed-tools: Bash, Read, Edit
---

# Docs & HELP must match the code

Raiden Pico is driven entirely over the CLI, so a wrong or stale command doc is a
real hazard: a user pastes a syntax the firmware no longer accepts, or misses a
new argument, on a tool that switches power rails and fires glitches. The code is
the source of truth; the docs and HELP must track it.

**Source of truth:** `src/command_parser.c` — the verb allow-list
(`primary_commands[]`), the sub-command matchers (`match_and_replace` sets), the
dispatch branches, and the `VERSION` string (`command_parser_version()`).

**Must match it, exactly:**
1. **In-firmware HELP** — the `HELP` command's own text in `command_parser.c`.
2. **README.md** — the CLI command reference (syntax, args, sub-commands, examples).
3. **CHANGELOG.md** — the latest entry's version == the `VERSION` string; new/renamed/
   removed commands are reflected.
4. **Other `*.md`** that quote a command (`VMIN.md`, `TARGET_UART.md`, wiring docs, …).

## What to verify (per command / per audit)

- **Exists both ways:** every command documented in README/HELP is actually
  dispatched in code, and every dispatched verb/sub-command is documented. No
  doc-only ghosts, no undocumented verbs.
- **Syntax matches:** argument names, order, units, valid tokens, and sub-command
  sets in the docs equal what the parser accepts (e.g. `CONFIG SAVE|RESTORE|WIPE|
  WIPEALL`, `SET NAME <alias>` charset/length, value units in cycles vs mV).
- **Removed/renamed:** a dropped or renamed command appears NOWHERE in README/HELP/
  other docs as if current (a historical CHANGELOG note is fine). This is the usual
  drift — deletions are forgotten.
- **VERSION:** `RAIDEN_FW_VERSION` in `include/version.h` (surfaced by the `VERSION`
  command) equals the top CHANGELOG entry's version and any README "current version"
  mention; `RAIDEN_FW_BCD` encodes the same number; and the USB manufacturer string
  / `lsusb` carry it too. (See [[version-bump]].)
- **HELP vs README agree with each other** and with the code — all three, not two.

## HELP must be alphabetical

The `HELP` command's listing must be **alphabetically ordered**, so a user can scan
it predictably:

- **Sections are ordered alphabetically by title**, and **commands are alphabetical
  within each section** (the functional sections stay — their titles carry wiring
  context, e.g. `== SWD Debug Interface (GP17=SWCLK, GP18=SWDIO) ==`). So a reader
  scans sections A→Z, and commands A→Z inside each.
- **Sub-commands within a command are alphabetical too** — e.g. `CONFIG RESTORE /
  SAVE / WIPE / WIPEALL`, `TARGET POWER CYCLE / EXTERNAL / INTERNAL / OFF / ON`.
  This applies to the HELP text AND, where practical, to the order sub-commands are
  listed in error messages and usage strings.
- When you add a new command or sub-command, **insert it in alphabetical position**,
  don't append it to the end. README command lists should follow the same ordering
  so HELP and README read the same.
- Ordering the sub-command *matcher array* in code too (not just the HELP text) is a
  nice-to-have, but the matcher's behaviour is order-independent — the HARD
  requirement is the user-facing HELP/usage text.

## Fast mechanical cross-check (run this during an audit)

```bash
# Verbs the parser accepts (allow-list):
grep -nE '"\w+"' src/command_parser.c | sed -n '/primary_commands/,/};/p'   # locate the array, read its entries
# VERSION (RAIDEN_FW_VERSION + RAIDEN_FW_BCD) vs CHANGELOG top:
grep -nE 'RAIDEN_FW_VERSION|RAIDEN_FW_BCD' include/version.h
grep -m1 -nE '^\#\# \[[0-9]' CHANGELOG.md
# A command you doubt — see how it is really dispatched and what args it reads:
grep -n '"CONFIG"\|strcmp(parts->parts' src/command_parser.c
```
Then read the HELP block and the README CLI section and diff them by eye against
the dispatch. Prefer grepping the code for the actual accepted tokens over trusting
the prose.

## When you find a mismatch

- Fix the **doc/HELP** to match the code when the code is the intended behaviour.
- If the *code* is wrong (accepts a syntax the docs rightly describe differently),
  that's a code bug — fix per [[cli-errors]] (error paths + tests), not by editing
  the doc to match a bug.
- Make HELP and README say the same thing; don't fix one and leave the other.
- A command-reference change needs no firmware rebuild, but if you touched
  `command_parser.c` HELP text, that is a firmware change → [[version-bump]] +
  reflash + retest before commit/push.

## When NOT to invoke

- Pure code refactors that don't change any command's name/syntax/behaviour.
- Docs unrelated to the CLI (architecture notes, campaign findings) — unless they
  quote a command.

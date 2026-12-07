---
name: version-bump
description: Firmware-change discipline for Raiden Pico — any firmware change (src/*.c, src/*.pio, include/*.h that alters the built raiden_pico.uf2's behavior or output) that will be committed/pushed MUST carry a version bump relative to the version LIVE on main. Determine that baseline by fetching the remote FIRST (git fetch origin; read origin/main's version) — never a local or un-fetched ref, which can be stale after a merge. The bump is per released batch, NOT per edit: once the current uncommitted working tree is already ahead of main's version, further edits in the same uncommitted batch need NO additional bump. The version lives in ONE place — RAIDEN_FW_VERSION and RAIDEN_FW_BCD in include/version.h (surfaced by the VERSION command, boot banner, USB manufacturer string + bcdDevice); bump both together. Also: if any source file is touched between testing and committing/pushing, a full flash + retest is required before the push. Invoke whenever you edit firmware source, are about to build + flash a firmware change, or are about to commit/push firmware.
---

# Every firmware change bumps the version

The firmware version is the one string a user (and host tooling) reads to know
*what is actually on the chip*. If the binary's behavior changes but the version
doesn't, a freshly-flashed device is indistinguishable from the old build — you
can't tell whether a fix or feature is really on the part. This bites hardest on
this project because flashing is a manual drag-drop dance; the `VERSION` readout
is the only confirmation the right firmware landed.

**Rule: a firmware behavior/output change that you commit/push MUST be accompanied
by a version that is higher than the one LIVE on `main`, in the same commit as the
code.**

The bump is measured **against `main` (the last committed/pushed version), not your
working tree**, and it is **per released batch, not per edit**:

- If `main` is at `vX.Y` and your uncommitted work is still at `vX.Y`, bump once
  (to `vX.(Y+1)`) — that single bump covers the whole uncommitted batch.
- If your uncommitted tree is **already** ahead of `main` (you bumped earlier in
  this batch), **do NOT bump again** for subsequent edits/flash cycles before the
  commit. Re-incrementing per edit just churns the version.
- You only need a *new* bump once the current batch has been committed/pushed and
  you start the next change on top of it.

So the question is never "did I edit firmware?" — it's "**is my working-tree version
already ahead of `main`?**" If yes, you're done; if no, bump once.

## Determine `main`'s version from the REMOTE, after a fetch — never a local ref

"The version LIVE on `main`" means what is **actually on the remote `main` right
now** — not what your local checkout thinks. Both your local `main` branch and even
`origin/main` can be **stale**: a merged PR (someone else's, or your own from
another machine) advances the remote `main` without touching your local refs until
you fetch. Bump against a stale ref and you under-count — you can ship a version
that is *behind or equal to* one already released, exactly the ambiguity this skill
exists to prevent.

**Always fetch first, then read the version from the freshly-updated remote ref:**

```bash
git fetch origin --quiet
git show origin/main:src/command_parser.c | grep -m1 'Glitcher v'   # ← the LIVE main version
```

Do NOT compute the bump from `git show main:...` (your local branch — often far
behind) or from an `origin/main` you have not fetched **this session**. If the
fetch moves `origin/main`, re-derive the bump from the new value before committing.
(This rule exists because a bump was once computed against an un-fetched
`origin/main` that was two releases stale — the branch had in fact already been
merged to `main` at a higher version, so the local ref lied.)

Your branch may also sit *ahead* of the live `main` on commits not merged yet (a
prior unmerged PR, or earlier work this session). That does not change the
baseline: the bump is still measured from the freshly-fetched `origin/main`; being
already ahead of it just means "do not bump again" (see above).

## Where the version lives

**One source of truth: `include/version.h`.** Two macros:

```c
#define RAIDEN_FW_VERSION "v0.30"   // the vX.Y string
#define RAIDEN_FW_BCD     0x0030    // the SAME version as USB bcdDevice (0xMMNN, BCD)
```

Everything derives from them, so a bump is ONE edit (two adjacent lines):
- `command_parser_version()` in `src/command_parser.c` returns
  `"Raiden Pico Glitcher " RAIDEN_FW_VERSION` — the `VERSION`/`VER` command + boot banner.
- The USB **manufacturer** string `RAIDEN_USB_MANUFACTURER` = `"Raiden Pico "
  RAIDEN_FW_VERSION`, so the version shows in `lsusb`, in the
  `/dev/serial/by-id/` path (ID_VENDOR), and in STATUS / SET NAME / GET NAME's
  `(USB: …)` lines.
- `bcdDevice` in the USB device descriptor = `RAIDEN_FW_BCD` (`lsusb -v`).

Find it: `grep -n 'RAIDEN_FW_VERSION\|RAIDEN_FW_BCD' include/version.h`. **Keep the
`v` prefix and the `Raiden Pico Glitcher ` / `Raiden Pico ` wrappers** — host
tooling and `tests/conftest.py` gate on the word "Raiden". **Bump BOTH macros
together** (e.g. `v0.31` ⇒ `0x0031`); a mismatch makes `lsusb -v` disagree with
the `VERSION` command.

## How to bump

- **Minor** (`vX.Y` → `vX.(Y+1)`) for a new feature/command or a behavior change
  (new CLI command, new mode, a refactor that changes timing/behavior/output).
- **Patch** (add a `.Z` field if needed) for a small bug fix.
- One bump per logical change/PR — don't double-bump for the same change.
  **Bump from the version that is LIVE on `main` (committed/pushed), not your local
  working-tree value** — if nothing's been pushed since the last release, the whole
  uncommitted batch is one bump (don't re-increment for each edit/flash cycle).

## Also update the CHANGELOG

Every version bump MUST add a matching entry to **`CHANGELOG.md`** in the same
change — that's the only place changes are tracked outside commit messages. Add a
`## [X.Y] — <date>` section with `Added` / `Changed` / `Fixed` / `Removed`
subsections as appropriate. Keep it user-facing (what the device now does), not a
code diff.

## Re-flash + retest if source changed after the last test

The proof that firmware works is only valid for the **exact binary that was on
the chip when you tested it**. Any edit to firmware source (`src/*.c`,
`src/*.pio`, `include/*.h`) after your last flash+test produces a *different*
binary — the earlier "tests passed" no longer applies to what you're about to
ship, however small the edit looks.

**Rule: if ANY source file is touched between testing and committing/pushing, you
MUST do a full flash of the freshly-built firmware and re-run the tests before
the push.** No exceptions for "it's a one-liner" or "it obviously can't matter" —
the whole point of the on-device test is to catch the case where it did. (This
skill exists because a "trivial" post-test edit — e.g. a missed code path in one
of several near-identical functions — shipped untested more than once.)

Applies to the commit/push, not just the edit: the sequence must end
`edit → build → flash → retest green → commit → push`, with no source edit after
the retest. If you amend a commit or add "just one more fix," the clock resets —
re-flash and retest again. Host-only edits (`tests/`, `scripts/`, `*.md`) don't
change the binary, so they need a test re-run but not a re-flash.

## Checklist

- [ ] **Ran `git fetch origin` and read `main`'s live version from `origin/main`
      (the remote), not a local/stale ref** — that freshly-fetched value is the bump
      baseline.
- [ ] Did this change alter firmware behavior or output (`src/*.c`, `src/*.pio`,
      `include/*.h`)? → ensure the working-tree version is ahead of that live `main`.
      If it already is (you bumped earlier in this uncommitted batch), do NOT bump again.
- [ ] **No firmware source edited since the last flash+test?** If any was, re-flash
      the freshly-built firmware and re-run the tests green BEFORE committing/pushing.
- [ ] `RAIDEN_FW_VERSION` **and** `RAIDEN_FW_BCD` in `include/version.h` updated
      together, bumped from the LIVE-on-`main` version (one bump per uncommitted batch).
- [ ] **`CHANGELOG.md` entry added** for the new version (Added/Changed/Fixed/Removed).
- [ ] The bump + changelog ride in the **same commit** as the firmware change.
- [ ] Flashed + verified `VERSION` on the device matches the bumped source
      (so you know the new firmware actually landed).

## When NOT to bump

- Docs-only changes (`README.md`, `*.md`), host-side Python (`scripts/`, `tests/`),
  or pure comment/whitespace edits that don't change behavior or output — these
  don't alter the firmware a user runs, so the version stays.
- If unsure: does the change alter what the device *does* or *prints*? If yes, bump.

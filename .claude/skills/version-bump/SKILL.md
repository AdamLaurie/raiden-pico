---
name: version-bump
description: Firmware-change discipline for Raiden Pico. On a feature/support BRANCH, do NOT bump the version — leave include/version.h exactly as it is (normally equal to main's version); make as many firmware changes as you like without touching it. The version bump is applied ONCE, when the work lands on main (at the merge), so a branch never carries per-edit or per-batch version churn and two branches never collide on the same next-version number. At merge, determine main's live version by fetching the remote FIRST (git fetch origin; read origin/main's version) and bump above it. The version lives in ONE place — RAIDEN_FW_VERSION and RAIDEN_FW_BCD in include/version.h (surfaced by the VERSION command, boot banner, USB manufacturer string + bcdDevice); bump both together, with a matching CHANGELOG entry. Independent of versioning: if any firmware source is touched between testing and committing/pushing, a full flash + retest is required before the push. Invoke whenever you edit firmware source, build + flash a firmware change, or are about to commit/push a branch or merge it to main.
---

# The version bump happens at merge to main — not on the branch

The firmware version is the one string a user (and host tooling) reads to know
*what is actually on the chip*. If the binary's behavior changes but the version
doesn't, a freshly-flashed device is indistinguishable from the old build — you
can't tell whether a fix or feature is really on the part. This bites hardest on
this project because flashing is a manual drag-drop dance; the `VERSION` readout
is the only confirmation the right firmware landed.

But bumping on every branch or every batch causes churn and **collisions**: two
branches in flight both claim `vX.(Y+1)`, and whichever merges second is wrong.
So the project defers the bump to the single point where firmware actually becomes
released — the **merge to main**. That is the only place `main`'s version advances,
so it is the only place the next number is unambiguous.

## On a branch: leave the version where it is

**Rule: while working on any branch, do NOT edit `RAIDEN_FW_VERSION` /
`RAIDEN_FW_BCD`.** Leave `include/version.h` exactly as it stands, however many
firmware changes you commit.

- The branch's version normally **equals `main`'s current version** — that is
  expected and correct, not something to "fix."
- If the branch is **already ahead** of `main` (it was bumped earlier, under the
  old rule or from prior work), leave it as it is — do **not** revert it and do
  **not** bump it again.
- The question "is my working tree ahead of `main`?" no longer gates branch
  commits. Just commit the code. Branch pushes carry no version change.

## At merge to main: bump once, above the live `main`

When the branch's work lands on `main`, apply a **single** version bump
representing the whole merged batch, higher than the version currently live on
`main`. This is a commit made as part of finalizing the merge / PR (or already
present on the branch if it was bumped earlier — in which case just confirm it is
still above the freshly-fetched `main` and leave it).

**Determine `main`'s live version from the REMOTE, after a fetch — never a local
or un-fetched ref**, which can be stale after someone else's merge:

```bash
git fetch origin --quiet
git show origin/main:include/version.h | grep -m1 RAIDEN_FW_VERSION   # ← the LIVE main version
```

Bump above that value:
- **Minor** (`vX.Y` → `vX.(Y+1)`) for a new feature/command or a behavior change.
- **Patch** (add a `.Z` field) for a small bug fix.

If the fetch shows `main` advanced past where the branch's bump assumed (another
branch merged first), re-derive the number before merging — the branch's drafted
`vX.(Y+1)` may now need to be `vX.(Y+2)`.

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

## The CHANGELOG entry rides with the bump

Every version bump MUST have a matching **`CHANGELOG.md`** entry — a
`## [X.Y] — <date>` section with `Added` / `Changed` / `Fixed` / `Removed`
subsections, user-facing (what the device now does), not a code diff. Since the
bump lands at merge, the changelog number is finalized there too. You MAY draft
the changelog prose on the branch, but treat its `[X.Y]` heading as provisional
until the merge fixes `main`'s next number.

## Re-flash + retest if source changed after the last test

This discipline is **independent of versioning** and always applies, on branch or
at merge. The proof that firmware works is only valid for the **exact binary that
was on the chip when you tested it**. Any edit to firmware source (`src/*.c`,
`src/*.pio`, `include/*.h`) after your last flash+test produces a *different*
binary — the earlier "tests passed" no longer applies to what you're about to
ship, however small the edit looks.

**Rule: if ANY source file is touched between testing and committing/pushing, you
MUST do a full flash of the freshly-built firmware and re-run the tests before
the push.** No exceptions for "it's a one-liner" or "it obviously can't matter" —
the whole point of the on-device test is to catch the case where it did.

Applies to the commit/push, not just the edit: the sequence must end
`edit → build → flash → retest green → commit → push`, with no source edit after
the retest. If you amend a commit or add "just one more fix," the clock resets —
re-flash and retest again. Host-only edits (`tests/`, `scripts/`, `*.md`) don't
change the binary, so they need a test re-run but not a re-flash.

## Checklist — on a branch

- [ ] **Did NOT touch `RAIDEN_FW_VERSION` / `RAIDEN_FW_BCD`.** The version stays
      exactly where it was (normally `main`'s value; or an existing ahead-of-`main`
      value left untouched).
- [ ] **No firmware source edited since the last flash+test?** If any was, re-flash
      the freshly-built firmware and re-run the tests green BEFORE committing/pushing.
- [ ] Code committed/pushed with no version change in the diff.

## Checklist — at merge to main

- [ ] **Ran `git fetch origin` and read `main`'s live version from `origin/main`
      (the remote), not a local/stale ref** — that freshly-fetched value is the bump
      baseline.
- [ ] `RAIDEN_FW_VERSION` **and** `RAIDEN_FW_BCD` in `include/version.h` set to a
      value **above** that live `main` (one bump for the whole merged batch). If the
      branch already carries such a value, confirm it is still above `main` and keep it.
- [ ] **`CHANGELOG.md` entry** present for the new version, its `[X.Y]` heading
      matching the final number.
- [ ] Flashed + verified `VERSION` on the device matches the merged source
      (so you know the released firmware actually landed).

## When the version does NOT change at all

- Docs-only changes (`README.md`, `*.md`), host-side Python (`scripts/`, `tests/`),
  or pure comment/whitespace edits that don't change behavior or output — these
  don't alter the firmware a user runs, so no bump is warranted even at merge.
- If unsure whether a merge needs a bump: does the merged change alter what the
  device *does* or *prints*? If yes, bump above live `main`; if no, leave it.

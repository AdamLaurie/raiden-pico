---
name: docs-first
description: Never guess or trial-and-error what can be trivially looked up in authoritative documentation — SCPI/instrument commands, datasheet pins/registers/bits, library or API syntax, protocol framing, tool/CLI flags. Consult the docs FIRST, then act once. Invoke whenever you are about to guess a command/flag/field/register/address/syntax for an external interface, or catch yourself probing by trial-and-error to discover a documented fact.
---

# Docs first — don't guess what's written down

When you need the exact form of something an authoritative document defines —
an instrument's SCPI command, a datasheet register/pin/bit, a library/API
signature, a protocol frame, a CLI flag — **look it up before you act.** Do not
guess, and do not discover it by trial-and-error probing when a document would
tell you directly.

Trial-and-error to *discover documented syntax* is slow, pollutes the session,
and risks acting on a wrong guess (on this bench that can mean a wrong SCPI that
mis-triggers, or a wrong register that drives the wrong pin). One doc lookup is
cheaper and correct.

## The rule

1. **Before** emitting a command/flag/field/register/address/syntax for an
   external interface you're not certain of: find it in the authoritative source.
2. Read the exact form (parameters, units, valid tokens, return format).
3. Then issue it **once**, correctly.

## Authoritative sources (prefer in this order)

- **Local, version-matched first:** the project's own headers/docs (`include/`,
  `*.md`, `config.h`, datasheets already in the repo), a skill that already
  encodes the interface (e.g. `rigol-scope` for the MSO7000), the SDK source
  under `PICO_SDK_PATH`. These match what's actually on the bench.
- **Vendor documentation:** the official programming guide / datasheet / API
  reference. For the bench Rigol, the DS7000/MSO7000 programming guide (HTML on
  ManualsLib, per the `rigol-scope` skill). For the RP2350, the datasheet + SDK.
- **Trust & safety:** official vendor or a reputable host (ManualsLib). Do NOT
  download manuals/firmware/PDFs from untrusted domains (e.g. `.ru` mirrors) —
  prefer HTML pages over downloading executables/PDFs from random mirrors.

## Cache it locally — fetch once, then look there first

When you fetch an authoritative doc from the web (a programming guide, datasheet,
API reference), **save a local copy so the next lookup is a file read, not another
fetch.** Re-fetching the same manual every session is slow and flaky.

- **Where:** a `reference/` subdir of the skill that owns the interface
  (`.claude/skills/rigol-scope/reference/` for the Rigol, etc.), or `.claude/refs/`
  for anything cross-cutting. These are local tooling (git-ignored), not repo docs.
- **What:** save the useful extract (the command/section you needed) as a small
  `.md` with a one-line header giving the **source URL + model/version + date**, so
  the cache is traceable and you know when to refresh. Save the whole PDF only if
  you'll need many sections; a PDF needs `pdftotext` (or `-layout`) to grep.
- **Always look in the cache FIRST** (it's step 1 of "Local, version-matched
  first" above) before any web fetch. Only re-fetch if it's missing or the version
  no longer matches the bench firmware.
- **Trust still applies:** only cache from official/reputable sources (see below);
  caching does not launder an untrusted mirror.
- When a skill like `rigol-scope` encodes an interface, fold durable findings back
  into that skill (its SCPI-quirks section) as well as the `reference/` cache.

## Probing is allowed only when docs can't answer

A quick confirmation query on the instrument is fine to **verify** a
doc-sourced command took (e.g. `:SYSTem:ERRor?` after a SCPI, or a one-shot read),
or when the behaviour is genuinely undocumented / firmware-version-specific and
the docs are silent. It is **not** a substitute for reading the parameter list.
If you find yourself trying variant after variant to find the right keyword —
stop and read the doc.

## When NOT to invoke

- Facts already in this conversation's context or the repo you've read.
- Genuinely undocumented behaviour (then a minimal probe, clearly labelled as
  such, is the research).
- Your own design decisions / code you are authoring (not an external interface).

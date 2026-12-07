---
name: bench
description: Pin this session to ONE Raiden Pico board so every flash, test, and serial command targets only that board, never another connected one. Invoke when the user says to work on / use / select / lock / pin a specific board, says to only touch one of several connected boards, or names a board to work on for a while. Also the /bench command.
allowed-tools: Bash
---

# Bench — pin the session to one board

When several Raiden Picos are connected at once, this pins the session to exactly
one so you can never accidentally flash, reboot, or drive another. The pin is the
board's **immutable chip serial**; it resolves to the live `/dev/serial/by-id`
path on demand, so it survives alias renames **and** ttyACM renumbering.

Helper: `python3 .claude/skills/bench/bench.py` (resolve the path from the repo
root). The pin is stored in `.raiden-bench` at the repo root (git-ignored).

## Pin a board

```
python3 .claude/skills/bench/bench.py set <alias|serial>
```
e.g. `set stm32f4` (alias), `set 1A2B` (serial substring), `set 1A2B3C4D5E6F7081`
(full serial — example). It errors if the token is ambiguous or no such board is
connected.
After pinning, tell the user which board is now the session's board.

## Use the pinned board — for EVERY board command

While a bench is pinned, **every** command that opens the Raiden CLI, runs the
tests, or flashes MUST target the pinned board. Two ways:

- Preferred — wrap the command:
  ```
  python3 .claude/skills/bench/bench.py run python3 -m pytest tests/ -v
  python3 .claude/skills/bench/bench.py run python3 -c "import serial, ..."
  ```
  `run` sets `RAIDEN_PORT` and `RAIDEN_FLASH_PORT` to the pinned board for that
  one command (session env does NOT persist between tool calls, so you cannot
  just `export` once — use `run`, or `env` below, every time).
- Or export into the current shell for a compound command:
  ```
  eval "$(python3 .claude/skills/bench/bench.py env)" && <your commands>
  ```

### Flashing the pinned board

Flashing still goes through the **flash-pico subagent** (never run `make flash`
yourself). Get the port and pass it explicitly:
```
python3 .claude/skills/bench/bench.py env    # read the RAIDEN_FLASH_PORT value
```
then instruct the flash-pico subagent to run `RAIDEN_FLASH_PORT=<that path> make
flash`. Never let it flash the default port while a different board is pinned.

## Rules while a bench is pinned

- **NEVER** open, flash, or `REBOOT` any board other than the pinned one. If the
  user asks to touch a different board, say the session is pinned and confirm
  first (or clear the pin with `off`).
- Before any destructive op (flash, `REBOOT`, `REBOOT BL`), run
  `bench.py status` and confirm the live port still resolves to the pinned
  serial — the ttyACM number may have changed, the serial has not.
- If `status`/`run`/`env` reports the pinned board is "NOT currently connected",
  stop and tell the user; do not fall back to another board.

## Status / unpin

```
python3 .claude/skills/bench/bench.py status    # show the current pin + live port
python3 .claude/skills/bench/bench.py off       # clear the pin
```

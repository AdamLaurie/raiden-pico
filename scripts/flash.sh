#!/bin/bash
# Flash firmware to Pico2

# Get the directory where this script is located
SCRIPT_DIR="$( cd "$( dirname "${BASH_SOURCE[0]}" )" && pwd )"
PROJECT_DIR="$( cd "$SCRIPT_DIR/.." && pwd )"

# Build dir can be passed as $1 (cmake passes ${CMAKE_CURRENT_BINARY_DIR}), defaults to build/
BUILD_DIR="${1:-$PROJECT_DIR/build}"
UF2_FILE="$BUILD_DIR/raiden_pico.uf2"

# Where captured configs are parked, keyed by chip serial, so that if a flash's
# own REBOOT BL fails, the config survives for a later BOOTSEL-mode recovery flash
# to auto-apply (see the recovery block after "Flash complete"). Git-ignored.
RECIPE_DIR="$PROJECT_DIR/.raiden-recipes"

# udisks2 mounts removable media under /run/media/$USER on some systems and
# /media/$USER on others — check both rather than hardcoding one.
CANDIDATE_MOUNTS=("/run/media/${USER}/RP2350" "/media/${USER}/RP2350")

# Check if UF2 exists
if [ ! -f "$UF2_FILE" ]; then
    echo "✗ Firmware not found: $UF2_FILE"
    echo "  Run 'make' in the build directory first"
    exit 1
fi

# If an RP2350 BOOTSEL mount is already present, the target board is already in
# the bootloader — skip the reboot entirely. This makes "reboot the target board
# yourself, then flash" safe even with other Raiden boards attached: we never
# send REBOOT BL to a port that might belong to a different board.
ALREADY_MOUNTED=""
for candidate in "${CANDIDATE_MOUNTS[@]}"; do
    if [ -d "$candidate" ]; then
        ALREADY_MOUNTED="$candidate"
        break
    fi
done

# Which Raiden to reboot into the bootloader — RESOLVED from the live by-id links,
# never a hardcoded ttyACM. RAIDEN_FLASH_PORT may be a device path (/dev/ttyACM*),
# a board alias, or a 16-hex chip serial; unset, we auto-detect the single
# connected Raiden. ttyACM numbers are NOT stable (they shuffle on every reboot/
# re-enumerate), so a hardcoded ttyACM0 can capture-and-restore over the WRONG
# board — the bug that renamed a board from another board's parked config. With
# several Raidens connected and no RAIDEN_FLASH_PORT we REFUSE rather than guess.
# A board already in BOOTSEL has no serial port, so "none" is fine when mounted.
resolve_raiden_port() {          # sets globals FLASH_PORT and RESOLVE_ERR
    local want="$1" link m=()
    FLASH_PORT=""; RESOLVE_ERR=""
    if [ -n "$want" ] && [ -c "$want" ]; then FLASH_PORT="$want"; return 0; fi
    for link in /dev/serial/by-id/usb-Raiden_Pico_*-if00; do
        [ -e "$link" ] || continue
        if [ -n "$want" ]; then case "$link" in *"$want"*) ;; *) continue ;; esac; fi
        m+=("$(readlink -f "$link")")
    done
    if [ "${#m[@]}" -eq 1 ]; then FLASH_PORT="${m[0]}"; return 0; fi
    [ "${#m[@]}" -gt 1 ] && RESOLVE_ERR="ambiguous" || RESOLVE_ERR="none"
    return 1
}
list_raidens() {                 # ambiguity hint: alias/serial token + resolved port
    local link base
    for link in /dev/serial/by-id/usb-Raiden_Pico_*-if00; do
        [ -e "$link" ] || continue
        base="${link##*/usb-Raiden_Pico_}"; base="${base%-if00}"
        echo "      RAIDEN_FLASH_PORT=$base   -> $(readlink -f "$link")"
    done
}
resolve_raiden_port "${RAIDEN_FLASH_PORT:-}"
if [ -z "$ALREADY_MOUNTED" ] && [ "$RESOLVE_ERR" = "ambiguous" ]; then
    echo "✗ Multiple Raiden boards are connected — refusing to guess which to flash."
    echo "  Set RAIDEN_FLASH_PORT to the board's alias, chip serial, or /dev path:"
    list_raidens
    exit 1
fi
if [ -n "$RAIDEN_FLASH_PORT" ] && [ -z "$FLASH_PORT" ] && [ -z "$ALREADY_MOUNTED" ]; then
    echo "✗ RAIDEN_FLASH_PORT='$RAIDEN_FLASH_PORT' matched no connected Raiden by-id link."
    echo "  Connected Raidens:"; list_raidens
    exit 1
fi

# List the chip serials of every Raiden currently enumerated as a serial port.
raiden_serials() {
    local link s
    for link in /dev/serial/by-id/usb-Raiden_Pico_*-if00; do
        [ -e "$link" ] || continue
        s="$(printf '%s\n' "$link" | sed -E 's/.*_([0-9A-Fa-f]{16})-if0[0-9]$/\1/')"
        [ -n "$s" ] && printf '%s\n' "$s"
    done
}

# Snapshot serials present BEFORE we touch anything. A board flashed from BOOTSEL
# has no serial port now (it is mass storage) and will appear as a NEW serial once
# it reboots — that is how the recovery block below identifies exactly which board
# was just flashed, independent of ttyACM numbering or the ALREADY_MOUNTED flag
# (which misses a board whose own REBOOT BL lands only after our mount-wait).
PRE_SERIALS="$(raiden_serials | sort -u | tr '\n' ' ')"

# A reflash erases the whole chip, wiping the persistent settings store (alias +
# glitch defaults + crowbar declaration). So before rebooting, capture the board's
# current config as a REPLAYABLE recipe (the exact SET / TARGET CROWBAR commands
# to recreate it) AND its chip serial (stable across reflash) so we can reconnect
# to THIS board afterwards and replay the recipe. Only possible if the board is
# live on FLASH_PORT (not already in BOOTSEL).
#
# The alias is read via GET NAME (works on firmware predating CONFIG too, so an
# upgrade flash still preserves the name); the glitch + crowbar settings come from
# the CONFIG dump (silently empty on firmware without it — those are defaults then).
SAVED_SERIAL=""
SAVED_RECIPE="$(mktemp)"
trap 'rm -f "$SAVED_RECIPE"' EXIT
SAVED_COUNT=0
if [ -z "$ALREADY_MOUNTED" ] && [ -c "$FLASH_PORT" ]; then
    SAVED_SERIAL="$(udevadm info -q property -n "$FLASH_PORT" 2>/dev/null | sed -n 's/^ID_SERIAL_SHORT=//p')"
    python3 -c '
import sys, re, time
try:
    import serial
    s = serial.Serial(sys.argv[1], 115200, timeout=1)
    def ask(cmd, wait=0.5, n=1600):
        s.reset_input_buffer()
        s.write((cmd + "\r\n").encode()); time.sleep(wait)
        return s.read(n).decode("utf-8", "replace")
    time.sleep(0.3)
    recipe = []
    # Alias first, via GET NAME (stable, present on older firmware too).
    for ln in ask("GET NAME").splitlines():
        ln = ln.strip()
        if not ln or ln.startswith("GET") or ln.startswith(">"):
            continue
        if "unset" in ln or "ERROR" in ln or "Unknown" in ln:
            break
        tok = ln.split()[0]
        if re.fullmatch(r"[A-Za-z0-9._-]{1,31}", tok):
            recipe.append("SET NAME %s" % tok)
        break
    # Glitch params + crowbar from CONFIG (ignored on firmware without CONFIG).
    for ln in ask("CONFIG").splitlines():
        ln = ln.strip()
        if ln.startswith("SET NAME"):
            continue  # alias already captured above
        if ln.startswith("SET ") or ln.startswith("TARGET CROWBAR "):
            recipe.append(ln)
    s.close()
    for line in recipe:
        print(line)
except Exception:
    pass
' "$FLASH_PORT" > "$SAVED_RECIPE" 2>/dev/null
    # grep -c prints "0" and exits 1 on no match; the command substitution still
    # captures that "0", so DON'T add `|| echo 0` (that would append a second line
    # -> "0\n0" -> "integer expression expected" at the -gt test below).
    SAVED_COUNT=$(grep -c . "$SAVED_RECIPE" 2>/dev/null)
    [ -z "$SAVED_COUNT" ] && SAVED_COUNT=0
    if [ "$SAVED_COUNT" -gt 0 ]; then
        echo "Saved config: $SAVED_COUNT setting(s) (serial ${SAVED_SERIAL:-?}) — will restore after flash"
        # Park a persistent copy keyed by serial. If this flash's REBOOT BL fails,
        # it stays behind for a BOOTSEL-mode recovery flash to auto-apply; it is
        # removed once the config is successfully restored (normal or recovery).
        if [ -n "$SAVED_SERIAL" ]; then
            mkdir -p "$RECIPE_DIR"
            cp "$SAVED_RECIPE" "$RECIPE_DIR/$SAVED_SERIAL.recipe"
        fi
    fi
fi

if [ -n "$ALREADY_MOUNTED" ]; then
    echo "Device already in bootloader ($ALREADY_MOUNTED) — skipping reboot"
elif [ -c "$FLASH_PORT" ]; then
    echo "Rebooting $FLASH_PORT to bootloader mode..."
    python3 -c "import serial, time; s = serial.Serial('$FLASH_PORT', 115200, timeout=1); time.sleep(0.5); s.write(b'REBOOT BL\r\n'); s.close()"
else
    echo "✗ $FLASH_PORT not available"
    echo "  Device may already be in bootloader mode or not connected"
fi

# Wait for mount. 20s, not 10 — on this host BOOTSEL enumeration + udisks mount
# routinely lands around 11-13s after REBOOT BL, and a window that expires just
# before the mount appears is doubly bad: the flash fails AND, on the retry, the
# board is now mid-BOOTSEL so flash.sh skips the config capture/restore.
echo "Waiting for RP2350 bootloader mount..."
MOUNT_POINT=""
MOUNT_TIMEOUT=30
for i in $(seq 1 "$MOUNT_TIMEOUT"); do
    for candidate in "${CANDIDATE_MOUNTS[@]}"; do
        if [ -d "$candidate" ]; then
            MOUNT_POINT="$candidate"
            break
        fi
    done
    if [ -n "$MOUNT_POINT" ]; then
        echo "✓ Device ready ($MOUNT_POINT)"
        break
    fi
    sleep 1
    if [ "$i" -eq "$MOUNT_TIMEOUT" ]; then
        echo "✗ RP2350 not mounted after ${MOUNT_TIMEOUT} seconds (REBOOT BL may not have taken)"
        # Identify the specific board that failed, so the recovery is unambiguous
        # with other Raidens attached.
        RECOVER_ALIAS="$(sed -n 's/^SET NAME //p' "$SAVED_RECIPE" 2>/dev/null | head -1)"
        RECOVER_WHO="${SAVED_SERIAL:-the target board}"
        [ -n "$RECOVER_ALIAS" ] && RECOVER_WHO="$RECOVER_ALIAS (serial ${SAVED_SERIAL:-?})"
        echo ""
        echo "  Recovery — get THIS board ($RECOVER_WHO) into BOOTSEL by hand (unplug it,"
        echo "  hold its BOOTSEL button, replug — it mounts as RP2350), then run:"
        echo ""
        echo "      ( cd \"$BUILD_DIR\" && make flash )"
        if [ "$SAVED_COUNT" -gt 0 ] && [ -n "$SAVED_SERIAL" ]; then
            echo ""
            echo "  This board's config was captured and parked at"
            echo "      $RECIPE_DIR/$SAVED_SERIAL.recipe"
            echo "  The recovery flash above will AUTO-APPLY it once the board re-enumerates."
            echo "  (If you'd rather restore by hand, paste these into its serial + CONFIG SAVE:)"
            echo ""
            sed 's/^/      /' "$SAVED_RECIPE"
        fi
        exit 1
    fi
done

# Flash — the mount can appear before it is writable, so retry the copy and
# check cp's exit status (never report success on a failed copy).
echo "Flashing raiden_pico.uf2..."
CP_ERR=$(mktemp)
flashed=0
for attempt in 1 2 3 4 5; do
    if cp "$UF2_FILE" "$MOUNT_POINT/" 2>"$CP_ERR"; then
        sync 2>/dev/null || true   # device reboots on accept; sync is best-effort
        flashed=1
        break
    fi
    echo "  copy attempt $attempt failed, retrying..."
    sleep 1
done
if [ "$flashed" -ne 1 ]; then
    echo "✗ Flash FAILED — could not copy UF2 to $MOUNT_POINT"
    [ -s "$CP_ERR" ] && echo "  $(cat "$CP_ERR")"
    rm -f "$CP_ERR"
    # The board is already mounted in BOOTSEL — a clean retry is just another flash.
    echo ""
    echo "  Recovery — the board is in BOOTSEL now; retry:"
    echo "      ( cd \"$BUILD_DIR\" && make flash )"
    if [ "$SAVED_COUNT" -gt 0 ]; then
        echo "  then re-apply this board's settings over its serial:"
        sed 's/^/      /' "$SAVED_RECIPE"
        echo "      CONFIG SAVE"
    fi
    exit 1
fi
rm -f "$CP_ERR"
echo "✓ Flash complete"

# A reflash wiped the settings store. We restore it by finding the board again by
# its chip serial (unchanged by reflash) once it re-enumerates, replaying the
# captured SET / TARGET CROWBAR commands, CONFIG SAVE'ing them as the power-on
# defaults, and rebooting to apply (so lsusb / by-id / /dev/<alias> come back with
# the name). Reconnect is by serial — never ttyACM number — so it is multi-board
# safe. Two entry points share the replay: the normal post-reboot restore, and the
# BOOTSEL-mode recovery that auto-applies a recipe parked by an earlier failed flash.

# replay_recipe_to_serial <recipe_file> <chip_serial>
#   Reconnect to the board with that serial, replay the recipe, CONFIG SAVE, reboot.
#   Returns 0 on full success, 2 if the board never re-enumerated, 1 on replay error.
replay_recipe_to_serial() {
    local recipe="$1" serial="$2" port="" link i
    for i in $(seq 1 25); do
        for link in /dev/serial/by-id/*"$serial"*-if00; do
            [ -e "$link" ] && port="$(readlink -f "$link")" && break
        done
        [ -n "$port" ] && [ -c "$port" ] && break
        port=""
        sleep 1
    done
    [ -z "$port" ] && return 2
    # Firmware waits ~2s after enumeration before the CLI is ready.
    sleep 3
    python3 -c '
import sys, time
import serial
port, recipe_file = sys.argv[1], sys.argv[2]
with open(recipe_file) as f:
    cmds = [l.strip() for l in f if l.strip()]
s = serial.Serial(port, 115200, timeout=1)
time.sleep(0.3); s.reset_input_buffer()
fail = False
for cmd in cmds:
    s.write((cmd + "\r\n").encode()); s.flush(); time.sleep(0.4)
    resp = s.read(400).decode("utf-8", "replace")
    if "ERROR" in resp:
        last = resp.strip().splitlines()[-1] if resp.strip() else "no reply"
        sys.stderr.write("  replay failed: %s -> %s\n" % (cmd, last)); fail = True
# Persist as the power-on defaults, then reboot to apply the USB name.
s.write(b"CONFIG SAVE\r\n"); s.flush(); time.sleep(0.6)
if "ERROR" in s.read(400).decode("utf-8", "replace"):
    sys.stderr.write("  CONFIG SAVE failed\n"); fail = True
s.write(b"REBOOT\r\n"); s.flush(); time.sleep(0.3)
s.close()
sys.exit(1 if fail else 0)
' "$port" "$recipe"
}

if [ "$SAVED_COUNT" -gt 0 ]; then
    # Normal path: we captured the config live from this board before rebooting it.
    if [ -z "$SAVED_SERIAL" ]; then
        echo "⚠ No chip serial captured — restore the config manually:"
        sed 's/^/    /' "$SAVED_RECIPE"
    else
        echo "Restoring $SAVED_COUNT setting(s) (serial $SAVED_SERIAL)..."
        if replay_recipe_to_serial "$SAVED_RECIPE" "$SAVED_SERIAL"; then
            echo "✓ Config restored & saved ($SAVED_COUNT setting(s)) — board rebooting to apply"
            rm -f "$RECIPE_DIR/$SAVED_SERIAL.recipe"   # applied — no longer pending
        else
            echo "⚠ Could not auto-restore (serial $SAVED_SERIAL); recipe parked at"
            echo "    $RECIPE_DIR/$SAVED_SERIAL.recipe — restore manually:"
            sed 's/^/    /' "$SAVED_RECIPE"
        fi
    fi
elif [ -d "$RECIPE_DIR" ]; then
    # Recovery path: we flashed a board we did NOT capture from this run — it was
    # already in BOOTSEL when we started, or its own REBOOT BL landed only after
    # our mount-wait (so ALREADY_MOUNTED was empty and capture was skipped). The
    # board that was just flashed is the one that NEWLY re-enumerates now (it had
    # no serial port while in BOOTSEL). Identify it by serial vs the pre-flash
    # snapshot — multi-board safe, never a stale recipe for some other board — and
    # if an earlier failed flash parked ITS recipe, auto-apply it.
    shopt -s nullglob
    pending=("$RECIPE_DIR"/*.recipe)
    if [ "${#pending[@]}" -gt 0 ]; then
        echo "Recovery: a saved config is pending — waiting for the flashed board to re-enumerate..."
        newserial=""
        for i in $(seq 1 25); do
            for s in $(raiden_serials); do
                case " $PRE_SERIALS " in
                    *" $s "*) : ;;                 # was present before — not the flashed board
                    *) newserial="$s"; break ;;    # appeared after the flash — the flashed board
                esac
            done
            [ -n "$newserial" ] && break
            sleep 1
        done
        if [ -z "$newserial" ]; then
            echo "Recovery: the flashed board did not re-enumerate in time — pending recipe(s) kept."
        elif [ -f "$RECIPE_DIR/$newserial.recipe" ]; then
            echo "Recovery: applying parked config for board $newserial..."
            if replay_recipe_to_serial "$RECIPE_DIR/$newserial.recipe" "$newserial"; then
                echo "✓ Recovered config for $newserial — board rebooting to apply"
                rm -f "$RECIPE_DIR/$newserial.recipe"
            else
                echo "⚠ Could not apply parked recipe for $newserial — it remains pending"
            fi
        else
            echo "Recovery: flashed board $newserial has no parked config — nothing to recover."
        fi
    fi
    shopt -u nullglob
fi

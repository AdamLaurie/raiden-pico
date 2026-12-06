#!/bin/bash
# Flash firmware to Pico2

# Get the directory where this script is located
SCRIPT_DIR="$( cd "$( dirname "${BASH_SOURCE[0]}" )" && pwd )"
PROJECT_DIR="$( cd "$SCRIPT_DIR/.." && pwd )"

# Build dir can be passed as $1 (cmake passes ${CMAKE_CURRENT_BINARY_DIR}), defaults to build/
BUILD_DIR="${1:-$PROJECT_DIR/build}"
UF2_FILE="$BUILD_DIR/raiden_pico.uf2"

# udisks2 mounts removable media under /run/media/$USER on some systems and
# /media/$USER on others — check both rather than hardcoding one.
CANDIDATE_MOUNTS=("/run/media/${USER}/RP2350" "/media/${USER}/RP2350")

# Check if UF2 exists
if [ ! -f "$UF2_FILE" ]; then
    echo "✗ Firmware not found: $UF2_FILE"
    echo "  Run 'make' in the build directory first"
    exit 1
fi

# Which CLI port to reboot into the bootloader. Override with RAIDEN_FLASH_PORT
# when a second Raiden is connected and ttyACM0 is NOT the one you want to flash
# (e.g. RAIDEN_FLASH_PORT=/dev/ttyACM1). Defaults to ttyACM0.
FLASH_PORT="${RAIDEN_FLASH_PORT:-/dev/ttyACM0}"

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

# A reflash erases the whole chip, wiping the persistent alias (SET NAME). So
# before rebooting, grab the board's current alias AND its chip serial (stable
# across reflash) so we can reconnect to THIS board afterwards and restore the
# name. Only possible if the board is live on FLASH_PORT (not already in BOOTSEL).
SAVED_ALIAS=""
SAVED_SERIAL=""
if [ -z "$ALREADY_MOUNTED" ] && [ -c "$FLASH_PORT" ]; then
    SAVED_SERIAL="$(udevadm info -q property -n "$FLASH_PORT" 2>/dev/null | sed -n 's/^ID_SERIAL_SHORT=//p')"
    SAVED_ALIAS="$(python3 -c '
import sys, re, time
try:
    import serial
    s = serial.Serial(sys.argv[1], 115200, timeout=1)
    time.sleep(0.3); s.reset_input_buffer()
    s.write(b"GET NAME\r\n"); time.sleep(0.4)
    resp = s.read(400).decode("utf-8", "replace"); s.close()
    for ln in resp.splitlines():
        ln = ln.strip()
        if not ln or ln.startswith("GET") or ln.startswith(">"):
            continue
        if "unset" in ln or "ERROR" in ln or "Unknown" in ln:
            break
        tok = ln.split()[0]
        if re.fullmatch(r"[A-Za-z0-9._-]{1,31}", tok):
            print(tok)
        break
except Exception:
    pass
' "$FLASH_PORT")"
    if [ -n "$SAVED_ALIAS" ]; then
        echo "Saved alias '$SAVED_ALIAS' (serial ${SAVED_SERIAL:-?}) — will restore after flash"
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

# Wait for mount
echo "Waiting for RP2350 bootloader mount..."
MOUNT_POINT=""
for i in {1..10}; do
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
    if [ $i -eq 10 ]; then
        echo "✗ RP2350 not mounted after 10 seconds"
        echo "  Check if device is in bootloader mode (hold BOOTSEL button)"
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
    exit 1
fi
rm -f "$CP_ERR"
echo "✓ Flash complete"

# A reflash wiped the alias. If we captured one before rebooting, find THIS board
# again by its chip serial (unchanged by reflash) once it re-enumerates, restore
# the alias with SET NAME, and reboot to apply (so lsusb / by-id / /dev/<alias>
# come back). We reconnect by serial — never by ttyACM number — so this is safe
# with other Raiden boards attached. Requires the captured serial; without it we
# can't be sure which board is which, so we only advise a manual re-set.
if [ -n "$SAVED_ALIAS" ]; then
    if [ -z "$SAVED_SERIAL" ]; then
        echo "⚠ No chip serial captured — re-set the alias manually: SET NAME $SAVED_ALIAS"
    else
        echo "Restoring alias '$SAVED_ALIAS' (serial $SAVED_SERIAL)..."
        RECONNECT_PORT=""
        for i in $(seq 1 25); do
            for link in /dev/serial/by-id/*"$SAVED_SERIAL"*-if00; do
                if [ -e "$link" ]; then
                    RECONNECT_PORT="$(readlink -f "$link")"
                    break
                fi
            done
            [ -n "$RECONNECT_PORT" ] && [ -c "$RECONNECT_PORT" ] && break
            RECONNECT_PORT=""
            sleep 1
        done
        if [ -z "$RECONNECT_PORT" ]; then
            echo "⚠ Board (serial $SAVED_SERIAL) did not re-enumerate — re-set manually: SET NAME $SAVED_ALIAS"
        else
            # Firmware waits ~2s after enumeration before the CLI is ready.
            sleep 3
            if python3 -c '
import sys, time
import serial
port, alias = sys.argv[1], sys.argv[2]
s = serial.Serial(port, 115200, timeout=1)
time.sleep(0.3); s.reset_input_buffer()
s.write(("SET NAME %s\r\n" % alias).encode()); s.flush(); time.sleep(0.6)
resp = s.read(400).decode("utf-8", "replace")
if "ERROR" in resp:
    s.close(); sys.exit(1)
s.write(b"REBOOT\r\n"); s.flush(); time.sleep(0.3)
s.close()
' "$RECONNECT_PORT" "$SAVED_ALIAS"; then
                echo "✓ Alias '$SAVED_ALIAS' restored (board rebooting to apply)"
            else
                echo "⚠ Failed to restore alias on $RECONNECT_PORT — re-set manually: SET NAME $SAVED_ALIAS"
            fi
        fi
    fi
fi

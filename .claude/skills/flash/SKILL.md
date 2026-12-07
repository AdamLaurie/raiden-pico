---
name: flash
description: Build and flash firmware to Pico2. Use after code changes to deploy to hardware.
disable-model-invocation: true
allowed-tools: Bash
---

Build and flash firmware to the Pico2:

1. Reset the Pico2 via FTDI DTR, wait for re-enumeration, then flash:
   ```
   python3 -c "import serial, time; s = serial.Serial('/dev/ttyUSB0'); s.dtr = True; time.sleep(0.5); s.dtr = False; s.close()" && sleep 5 && cd /home/addy/work/claude-code/raiden-pico/build && make flash
   ```
2. If cmake cache is stale (pico_sdk_import.cmake error), run:
   ```
   cd /home/addy/work/claude-code/raiden-pico/build && PICO_SDK_PATH=/home/software/unpacked/pico-sdk cmake -DPICO_BOARD=pico2 ..
   ```
   then retry step 1.
3. If flash still fails, ask the user to manually hold BOOTSEL and reset.
4. After a successful flash, check whether the board has a persistent alias with
   `GET NAME`. If it comes back `unset` / enumerates as `unnamed`, **suggest giving
   it a meaningful name** so it gets a stable `/dev/serial/by-id/` port (and a
   `/dev/<alias>` symlink with the udev rule) instead of a shifting `ttyACM<n>`.
   - Prefer a name based on the **connected target**: identify it read-only with
     `SWD IDCODE` (prints the chip family, e.g. STM32F4 / STM32F1), then propose
     e.g. `SET NAME stm32f4`.
   - Propose the name and let the user confirm or override — don't pick and set one
     unilaterally. On confirmation: `SET NAME <alias>` then `CONFIG SAVE`, and note
     it applies to the by-id/USB name on the next reboot/replug.

All commands must include explicit `cd /home/addy/work/claude-code/raiden-pico/build &&` prefix. Never use `rm -rf` without a full absolute path.

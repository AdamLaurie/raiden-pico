# Host udev rule — `/dev/<alias>` per board

`99-raiden-pico.rules` gives each Raiden Pico a bare `/dev/<alias>` symlink from
the alias you set on the board with `SET NAME <alias>` (see the Board Identity
section of the top-level `README.md`). With several bench targets plugged in you
can open one by name — `/dev/bench-f4` — instead of chasing whichever
`ttyACM<n>` it enumerated as.

This is **host-side only**: the firmware advertises the alias as its USB product
string and `Raiden Pico <version>` as its manufacturer (e.g. `Raiden Pico v0.30` —
the firmware version rides in the manufacturer string); udev does the rest. No
firmware flash is needed to install or change the rule, and it's a single static
rule — no helper script.

## Install

```bash
sudo install -m 0644 udev/99-raiden-pico.rules /etc/udev/rules.d/99-raiden-pico.rules
sudo udevadm control --reload
sudo udevadm trigger --subsystem-match=tty    # or just unplug/replug the board
```

Then, for a board aliased `bench-f4`:

```bash
ls -l /dev/bench-f4
# /dev/bench-f4 -> ttyACM0
```

Both names coexist — the stable by-id port is still there too:

```
/dev/bench-f4                                                        (this rule — stable across versions)
/dev/serial/by-id/usb-Raiden_Pico_<version>_bench-f4_<serial>-if00   (base udev — path changes each version)
```

## How it works

The `Raiden Pico <version>` brand+version is in the USB **manufacturer** string, so
the **product** string is just the alias (or `unnamed` when none is set). udev maps
those to (shown for firmware `v0.30`):

| Board state          | iManufacturer     | iProduct   | `ID_VENDOR`       | `ID_MODEL` | `/dev` symlink |
|----------------------|-------------------|------------|-------------------|------------|----------------|
| aliased (`bench-f4`) | `Raiden Pico v0.30` | `bench-f4` | `Raiden_Pico_v0.30` | `bench-f4` | `/dev/bench-f4`|
| no alias set         | `Raiden Pico v0.30` | `unnamed`  | `Raiden_Pico_v0.30` | `unnamed`  | *(none)*       |

So `ID_MODEL` **is** the alias, and the rule is a one-liner —
`SYMLINK+="$env{ID_MODEL}"` — gated to our manufacturer and to **skip `unnamed`**.
Because the firmware version is in `ID_VENDOR`, the vendor match is a **glob**
(`ENV{ID_VENDOR}=="Raiden_Pico*"`) so the rule keeps firing across firmware
versions — an exact `=="Raiden_Pico"` would silently stop creating `/dev/<alias>`
after the next version bump. The alias charset (`A-Za-z0-9._-`) passes through
udev's `ID_MODEL` encoding verbatim, so `/dev/<alias>` matches the name you set
exactly, and `/dev/<alias>` stays stable even though the by-id path carries (and
changes with) the version.

**Why skip `unnamed`:** udev does not auto-number duplicate symlinks, so two
un-aliased boards would both claim `/dev/unnamed` and only one would win
(verified on the bench). Un-aliased boards stay uniquely reachable through their
serial-suffixed `/dev/serial/by-id/` port; give a board an alias to get a stable
`/dev/<alias>`.

## Uninstall

```bash
sudo rm /etc/udev/rules.d/99-raiden-pico.rules
sudo udevadm control --reload
```

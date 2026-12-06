# Host udev rule — `/dev/<alias>` per board

`99-raiden-pico.rules` gives each Raiden Pico a bare `/dev/<alias>` symlink from
the alias you set on the board with `SET NAME <alias>` (see the Board Identity
section of the top-level `README.md`). With several bench targets plugged in you
can open one by name — `/dev/bench-f4` — instead of chasing whichever
`ttyACM<n>` it enumerated as.

This is **host-side only**: the firmware advertises the alias as its USB product
string and `Raiden Pico` as its manufacturer; udev does the rest. No firmware
flash is needed to install or change the rule, and it's a single static rule —
no helper script.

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
/dev/bench-f4                                                     (this rule)
/dev/serial/by-id/usb-Raiden_Pico_bench-f4_<serial>-if00          (base udev)
```

## How it works

The `Raiden Pico` brand is in the USB **manufacturer** string, so the **product**
string is just the alias (or `unnamed` when none is set). udev maps those to:

| Board state          | iManufacturer | iProduct   | `ID_VENDOR`  | `ID_MODEL` | `/dev` symlink |
|----------------------|---------------|------------|--------------|------------|----------------|
| aliased (`bench-f4`) | `Raiden Pico` | `bench-f4` | `Raiden_Pico`| `bench-f4` | `/dev/bench-f4`|
| no alias set         | `Raiden Pico` | `unnamed`  | `Raiden_Pico`| `unnamed`  | *(none)*       |

So `ID_MODEL` **is** the alias, and the rule is a one-liner —
`SYMLINK+="$env{ID_MODEL}"` — gated to our manufacturer and to **skip `unnamed`**.
The alias charset (`A-Za-z0-9._-`) passes through udev's `ID_MODEL` encoding
verbatim, so `/dev/<alias>` matches the name you set exactly.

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

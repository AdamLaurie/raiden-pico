"""Config NONE: Tests requiring no external hardware - just the Pico2 over USB.

Wiring: None. Only USB connection to Raiden Pico required.
"""

import re
import time

import pytest


def _glitch_count(raiden):
    """Parse 'Glitch Count: N' out of STATUS (USB-only, no scope)."""
    m = re.search(r"Glitch Count:\s*(\d+)", raiden.cmd("STATUS", wait=2))
    assert m, "STATUS is missing the 'Glitch Count:' line"
    return int(m.group(1))


def _is_armed(resp):
    """ARM query prints 'ARMED' or 'DISARMED' — careful, ARMED is a substring of DISARMED."""
    return "ARMED" in resp and "DISARMED" not in resp


# ── Help / Version / Status ──────────────────────────────────

class TestSystemInfo:

    def test_help_has_sections(self, raiden):
        """Check HELP output contains key sections.

        Note: HELP output is ~4KB which can overflow USB CDC TX buffer.
        We check sections reliably received in the first ~3KB.
        """
        r = raiden.cmd("HELP", wait=5)
        for section in ["ChipSHOUTER", "Glitch", "Target", "Trigger", "Trace", "SWD"]:
            assert section in r, f"HELP missing section: {section}"

    def test_version(self, raiden):
        r = raiden.cmd("VERSION")
        assert "Raiden Pico" in r

    def test_status_fields(self, raiden):
        r = raiden.cmd("STATUS", wait=2)
        for field in ["RP2350", "Armed", "Pause", "Width", "Gap", "Count", "Trigger", "Target"]:
            assert field in r, f"STATUS missing field: {field}"

    def test_pins_output(self, raiden):
        r = raiden.cmd("PINS", wait=2)
        for pin in ["GP2", "GP7", "GP15", "GP17", "GP18"]:
            assert pin in r, f"PINS missing: {pin}"
        # Status LED is board-aware: GP25 on Pico 2, on the CYW43 (no GPIO) on
        # a Pico 2 W build.
        assert "GP25" in r or "CYW43" in r or "wireless" in r.lower(), \
            "PINS missing status-LED line"
        assert "Glitch Output (normal)" in r
        assert "Glitch Output (inverted)" in r

    def test_unknown_command(self, raiden):
        r = raiden.cmd("FOOBAR")
        assert "ERROR" in r
        assert "Unknown" in r or "HELP" in r


# ── SET / GET parameters ─────────────────────────────────────

class TestGlitchParams:

    def test_set_get_pause(self, raiden):
        raiden.cmd("SET PAUSE 1000")
        r = raiden.cmd("GET PAUSE")
        assert "1000" in r

    def test_set_get_width(self, raiden):
        raiden.cmd("SET WIDTH 150")
        r = raiden.cmd("GET WIDTH")
        assert "150" in r

    def test_set_get_gap(self, raiden):
        raiden.cmd("SET GAP 200")
        r = raiden.cmd("GET GAP")
        assert "200" in r

    def test_set_get_count(self, raiden):
        raiden.cmd("SET COUNT 5")
        r = raiden.cmd("GET COUNT")
        assert "5" in r

    def test_get_all(self, raiden):
        r = raiden.cmd("GET")
        for param in ["PAUSE", "WIDTH", "GAP", "COUNT"]:
            assert param in r, f"GET missing: {param}"

    def test_set_all(self, raiden):
        r = raiden.cmd("SET")
        for param in ["PAUSE", "WIDTH", "GAP", "COUNT"]:
            assert param in r, f"SET missing: {param}"

    def test_set_unknown_param(self, raiden):
        r = raiden.cmd("SET FOOBAR 100")
        assert "ERROR" in r

    @pytest.mark.parametrize("cmd", ["SET WIDTH abc", "SET WIDTH 5us", "SET GAP -1",
                                     "SET PAUSE 1.5", "SET COUNT x", "SET VMIN 2V"])
    def test_set_garbage_value_errors(self, raiden, cmd):
        """atoi() used to turn garbage into 0 (or a truncated number) silently."""
        raiden.cmd("SET WIDTH 100")
        r = raiden.cmd(cmd)
        assert "ERROR" in r and "Invalid" in r
        assert "100" in raiden.cmd("GET WIDTH")   # WIDTH unchanged by a rejected SET

    def test_set_width_below_minimum_accepted_with_note(self, raiden):
        # WIDTH 0 is documented (VMIN mode), so it's accepted — but the reply must
        # say the PIO pulse is the 3-cycle minimum, not pass silently.
        r = raiden.cmd("SET WIDTH 0")
        assert "OK: WIDTH set to 0" in r and "minimum is 3 cycles" in r
        assert "NOTE" not in raiden.cmd("SET WIDTH 3")
        raiden.cmd("SET WIDTH 100")

    def test_set_gap_below_minimum_accepted_with_note(self, raiden):
        r = raiden.cmd("SET GAP 2")
        assert "OK: GAP set to 2" in r and "minimum is 4 cycles" in r
        assert "NOTE" not in raiden.cmd("SET GAP 4")
        raiden.cmd("SET GAP 100")

    def test_get_unknown_param(self, raiden):
        r = raiden.cmd("GET FOOBAR")
        assert "ERROR" in r


class TestPauseOffset:
    """A non-zero PAUSE below the current trigger's pipeline offset must be rejected
    (it can't be compensated and would silently clamp to minimum latency). PAUSE 0
    (= no pause) and PAUSE >= offset are allowed. I2C offset = +14 cyc; UART is
    negative so it has no lower bound. Each test restores PAUSE 0 / TRIGGER NONE."""

    def teardown_pause(self, raiden):
        raiden.cmd("SET PAUSE 0")
        raiden.cmd("TRIGGER NONE")

    def test_pause_zero_allowed_with_i2c(self, raiden):
        raiden.cmd("TRIGGER I2C 0x11")
        r = raiden.cmd("SET PAUSE 0")
        assert "OK" in r
        self.teardown_pause(raiden)

    def test_pause_below_i2c_offset_rejected(self, raiden):
        raiden.cmd("TRIGGER I2C 0x11")          # offset +14
        r = raiden.cmd("SET PAUSE 10")
        assert "ERROR" in r
        self.teardown_pause(raiden)

    def test_pause_at_i2c_offset_allowed(self, raiden):
        raiden.cmd("TRIGGER I2C 0x11")
        r = raiden.cmd("SET PAUSE 14")
        assert "OK" in r
        self.teardown_pause(raiden)

    def test_pause_above_i2c_offset_allowed(self, raiden):
        raiden.cmd("TRIGGER I2C 0x11")
        r = raiden.cmd("SET PAUSE 300")
        assert "OK" in r
        self.teardown_pause(raiden)

    def test_small_pause_allowed_on_uart(self, raiden):
        # UART offset is negative (-152) -> adds to PAUSE, no lower bound.
        raiden.cmd("TRIGGER UART 79 RX")
        r = raiden.cmd("SET PAUSE 30")
        assert "OK" in r
        self.teardown_pause(raiden)

    def test_arm_rejects_pause_below_offset(self, raiden):
        # PAUSE set before the trigger (allowed then), invalid once I2C is selected:
        # the ARM-time guard must catch it.
        raiden.cmd("TRIGGER NONE")
        raiden.cmd("SET PAUSE 10")              # no trigger yet -> allowed
        raiden.cmd("TRIGGER I2C 0x11")
        r = raiden.cmd("ARM ON")
        # Clean up BEFORE asserting so a failed assert can never leak armed state
        # into the next test (that was masking this failure as "already armed").
        raiden.cmd("ARM OFF")
        self.teardown_pause(raiden)
        assert "ERROR" in r


# ── Trigger configuration ────────────────────────────────────

class TestTrigger:

    def test_trigger_none(self, raiden):
        r = raiden.cmd("TRIGGER NONE")
        assert "OK" in r or "disabled" in r.lower()

    def test_trigger_show(self, raiden):
        raiden.cmd("TRIGGER NONE")
        r = raiden.cmd("TRIGGER")
        assert "NONE" in r

    def test_trigger_gpio_rising(self, raiden):
        raiden.cmd("TRIGGER GPIO RISING")
        r = raiden.cmd("TRIGGER")
        assert "GPIO" in r
        assert "RISING" in r

    def test_trigger_gpio_falling(self, raiden):
        raiden.cmd("TRIGGER GPIO FALLING")
        r = raiden.cmd("TRIGGER")
        assert "GPIO" in r
        assert "FALLING" in r

    def test_trigger_uart_byte(self, raiden):
        raiden.cmd("TRIGGER UART 3F")
        r = raiden.cmd("TRIGGER")
        assert "UART" in r
        assert "3F" in r.upper()

    def test_trigger_uart_tx(self, raiden):
        raiden.cmd("TRIGGER UART 0D TX")
        r = raiden.cmd("TRIGGER")
        assert "TX" in r

    def test_trigger_uart_rx(self, raiden):
        raiden.cmd("TRIGGER UART 0A RX")
        r = raiden.cmd("TRIGGER")
        assert "RX" in r

    # ── I2C trigger (generic, CPU-sourced) ───────────────────────
    # Parse/config paths only: no hardware driven until an armed TARGET I2C
    # command runs, so these are safe under config_none.

    def test_trigger_i2c_any(self, raiden):
        raiden.cmd("TRIGGER I2C")
        r = raiden.cmd("TRIGGER")
        assert "I2C" in r and "any command" in r
        assert "CMDACK" in r.upper()   # default anchor

    def test_trigger_i2c_cmd_filter(self, raiden):
        raiden.cmd("TRIGGER I2C 0x11")
        r = raiden.cmd("TRIGGER")
        assert "I2C" in r and "11" in r.upper()

    def test_trigger_i2c_anchor_stop(self, raiden):
        raiden.cmd("TRIGGER I2C 0x11 STOP")
        r = raiden.cmd("TRIGGER")
        assert "STOP" in r.upper()

    def test_trigger_i2c_anchor_csack(self, raiden):
        raiden.cmd("TRIGGER I2C 11 CSACK")
        r = raiden.cmd("TRIGGER")
        assert "CSACK" in r.upper()

    def test_trigger_i2c_bad_cmd_errors(self, raiden):
        r = raiden.cmd("TRIGGER I2C 0x1FF")   # > 0xFF
        assert "ERROR" in r

    def test_trigger_i2c_bad_anchor_errors(self, raiden):
        r = raiden.cmd("TRIGGER I2C 0x11 BOGUS")
        assert "ERROR" in r

    def test_trigger_unknown_type_errors(self, raiden):
        r = raiden.cmd("TRIGGER WIBBLE")
        assert "ERROR" in r

    def test_trigger_cleanup(self, raiden):
        raiden.cmd("TRIGGER NONE")


# ── Arm / Disarm ─────────────────────────────────────────────

class TestArm:

    def test_arm_disarm_cycle(self, raiden):
        raiden.cmd("TRIGGER GPIO RISING")  # Need trigger configured to arm

        r = raiden.cmd("ARM ON")
        assert "Armed" in r or "OK" in r

        r = raiden.cmd("ARM")
        assert "ARMED" in r.upper()

        r = raiden.cmd("ARM OFF")
        assert "Disarmed" in r or "OK" in r

        raiden.cmd("TRIGGER NONE")

    def test_arm_off_when_disarmed(self, raiden):
        r = raiden.cmd("ARM OFF")
        # Should not error
        assert "ERROR" not in r

    def test_arm_trace_mode(self, raiden):
        raiden.cmd("TRIGGER GPIO RISING")
        r = raiden.cmd("ARM TRACE")
        assert "OK" in r or "armed" in r.lower() or "Trace" in r
        raiden.cmd("ARM OFF")
        raiden.cmd("TRIGGER NONE")

    def test_arm_bad_arg(self, raiden):
        r = raiden.cmd("ARM FOOBAR")
        assert "ERROR" in r

    def test_arm_warns_no_trigger(self, raiden):
        # ARM ON with no trigger still arms (manual GLITCH works) but warns.
        raiden.cmd("TRIGGER NONE")
        r = raiden.cmd("ARM ON")
        assert "WARNING" in r and "trigger" in r.lower()
        assert "OK" in r          # still armed
        raiden.cmd("ARM OFF")

    def test_arm_no_trigger_warning_when_set(self, raiden):
        # With a trigger configured, the no-trigger warning must NOT appear.
        raiden.cmd("TRIGGER GPIO RISING")
        r = raiden.cmd("ARM ON")
        assert "no trigger" not in r.lower()
        raiden.cmd("ARM OFF")
        raiden.cmd("TRIGGER NONE")


# ── Clock generator ──────────────────────────────────────────

class TestClock:

    def test_clock_set_and_on(self, raiden):
        r = raiden.cmd("CLOCK 12000000 ON")
        assert "12" in r or "OK" in r

    def test_clock_off(self, raiden):
        r = raiden.cmd("CLOCK OFF")
        assert "OK" in r or "OFF" in r or "stopped" in r.lower()

    def test_clock_query(self, raiden):
        raiden.cmd("CLOCK 8000000 ON")
        r = raiden.cmd("CLOCK")
        assert "8000000" in r or "8.0" in r or "8MHz" in r
        raiden.cmd("CLOCK OFF")

    def test_clock_invalid(self, raiden):
        r = raiden.cmd("CLOCK FOOBAR")
        assert "ERROR" in r


# ── Debug mode ───────────────────────────────────────────────

class TestDebug:

    def test_debug_on_off(self, raiden):
        r = raiden.cmd("DEBUG ON")
        assert "ON" in r

        r = raiden.cmd("DEBUG OFF")
        assert "OFF" in r

    def test_debug_query(self, raiden):
        raiden.cmd("DEBUG OFF")
        r = raiden.cmd("DEBUG")
        assert "OFF" in r

    def test_swd_scan_recognized(self, raiden):
        """SWD SCAN must be a recognised sub-command (registered in the matcher).
        With a target wired it enumerates the DAP; with none it errors on connect
        — either way it must not be rejected as an unknown sub-command."""
        r = raiden.cmd("SWD SCAN", wait=3)
        assert "Unknown SWD" not in r
        assert ("SCAN complete" in r or "Access Ports" in r or
                "connection failed" in r or "DPIDR" in r)

    def test_swd_snapshot_bad_arg_errors(self, raiden):
        """SWD SNAPSHOT rejects a bad sram_addr. (SWD auto-connect runs first, so a
        target-less setup sees a connect error instead — both are errors.)"""
        r = raiden.cmd("SWD SNAPSHOT notanumber", wait=2)
        assert "ERROR" in r and ("sram_addr" in r or "onnection" in r)

    def test_swd_snapshot_recognized(self, raiden):
        """SWD SNAPSHOT must be a recognised sub-command."""
        r = raiden.cmd("SWD SNAPSHOT", wait=3)
        assert "Unknown SWD" not in r
        assert ("SNAPSHOT" in r or "REG." in r or "connection failed" in r or "DPIDR" in r)

    def test_swd_leakprobe_usage_errors(self, raiden):
        """SWD LEAKPROBE needs an address. (SWD auto-connect runs first, so a
        target-less setup errors on connect instead — both are errors.)"""
        r = raiden.cmd("SWD LEAKPROBE", wait=2)
        assert "ERROR" in r and ("LEAKPROBE" in r or "onnection" in r)


# ── Target type ──────────────────────────────────────────────

class TestTargetType:

    @pytest.mark.parametrize("target", ["LPC", "STM32F1", "STM32F3", "STM32F4", "STM32L4", "NRF52840"])
    def test_set_target_type(self, raiden, target):
        r = raiden.cmd(f"TARGET {target}")
        assert "OK" in r or target in r

    def test_target_type_in_status(self, raiden):
        raiden.cmd("TARGET STM32F1")
        r = raiden.cmd("STATUS", wait=2)
        assert "STM32F1" in r

    def test_nrf_type_in_status(self, raiden):
        raiden.cmd("TARGET NRF52840")
        r = raiden.cmd("STATUS", wait=2)
        assert "nRF52840" in r


class TestNrfTarget:
    """nRF52840 CLI surface, hardware-free paths only. No nRF target is wired.
    TARGET NRF is now an ALIAS of TARGET NRF52840 — both just select the type, like
    TARGET LPC (it is no longer an operations verb). The nRF operations
    (STATUS/SHOT/SHOTRST/VTRIG/APPROTECT*/ERASE) all live under TARGET GLITCH;
    generic readout goes through the SWD command family (SWD IDCODE / READ / RESET).
    Only STATUS (a safe probe) and the error / redirect paths are exercised here —
    the glitch verbs power-cycle / fire the crowbar and belong behind a wired config."""

    def test_set_type_ok(self, raiden):
        r = raiden.cmd("TARGET NRF52840")
        assert "OK" in r and "nRF52840" in r

    def test_nrf_alias_sets_type(self, raiden):
        # TARGET NRF now selects the type (alias of NRF52840), not a STATUS probe.
        r = raiden.cmd("TARGET NRF")
        assert "OK" in r and "nRF52840" in r

    def test_status_probe_no_target(self, raiden):
        # STATUS moved under GLITCH. No target wired: must fail gracefully, not hang.
        raiden.cmd("TARGET NRF")
        r = raiden.cmd("TARGET GLITCH STATUS", wait=2)
        assert "NOT CONNECTED" in r or "DPIDR" in r

    def test_glitch_bad_subcommand_rejected(self, raiden):
        raiden.cmd("TARGET NRF")
        r = raiden.cmd("TARGET GLITCH WIBBLE")
        assert "ERROR" in r

    @pytest.mark.parametrize("verb", ["APPROTECTVDD", "VMINSWEEP", "APPROTECTREL"])
    def test_glitch_usage_lists_experimental_verb(self, raiden, verb):
        # Bare 'TARGET GLITCH' prints the usage listing (no firing, no power toggle):
        # it must surface the EXPERIMENTAL supply-collapse / depth-scan verbs AND the
        # release-anchored APPROTECTREL so the matcher + docs stay in step. The verbs
        # power-cycle / fire the crowbar, so they are not run here.
        r = raiden.cmd("TARGET GLITCH")
        assert verb in r

    def test_approtectrel_distinct_from_rst(self, raiden):
        # APPROTECTREL (cold, release-edge anchor) and APPROTECTRST (warm nRST reboot)
        # are different verbs — the abbreviation matcher must not collapse them. Both
        # full names must appear in the usage listing.
        r = raiden.cmd("TARGET GLITCH")
        assert "APPROTECTREL" in r and "APPROTECTRST" in r

    @pytest.mark.parametrize("cmd", ["SWD RDP", "SWD OPT", "SWD FLASH ERASE 0"])
    def test_stm32_only_swd_redirects_on_nrf(self, raiden, cmd):
        # STM32-only SWD commands must give an nRF-specific redirect (APPROTECT),
        # NOT the misleading "could not auto-detect STM32" error, when TARGET=nRF.
        raiden.cmd("TARGET NRF")
        r = raiden.cmd(cmd, wait=2)
        assert "APPROTECT" in r or "STM32-only" in r


class TestTargetReset:
    """TARGET RESET must reject unknown/malformed options rather than silently
    ignoring them (a dropped arg leaves the reset mis-timed and the user unaware).
    Bare TARGET RESET pulses; any param configures only. These tests only exercise
    the error paths and the (harmless, high-Z) configure path — not a bare pulse."""

    def test_bare_number_rejected(self, raiden):
        # 'TARGET RESET 400' used to silently keep 300ms; now it must error.
        r = raiden.cmd("TARGET RESET 400")
        assert "ERROR" in r and "400" in r

    def test_unknown_option_rejected(self, raiden):
        r = raiden.cmd("TARGET RESET WIBBLE")
        assert "ERROR" in r and "WIBBLE" in r

    def test_pin_missing_value_rejected(self, raiden):
        r = raiden.cmd("TARGET RESET PIN")
        assert "ERROR" in r

    def test_period_missing_value_rejected(self, raiden):
        r = raiden.cmd("TARGET RESET PERIOD")
        assert "ERROR" in r

    def test_period_configures(self, raiden):
        # Valid configure (no pulse): echoes the period, restores default after.
        r = raiden.cmd("TARGET RESET PERIOD 400")
        assert "OK" in r and "400" in r
        raiden.cmd("TARGET RESET PERIOD 300")   # restore default

    def test_partial_config_preserves_other_fields(self, raiden):
        # Regression: a partial 'TARGET RESET <opt>' must update ONLY the named
        # field, not reset the rest to parse-time defaults. Set a non-default
        # period, then change only the polarity, and confirm the period is
        # PRESERVED (pre-fix it was clobbered back to 300 ms — the same root cause
        # that made a bare 'TARGET RESET' pulse the defaults instead of the config).
        raiden.cmd("TARGET RESET PERIOD 1000")
        r = raiden.cmd("TARGET RESET HIGH")
        assert "1000" in r and "HIGH" in r      # period kept, only polarity changed
        assert "300" not in r                    # not clobbered to the default
        raiden.cmd("TARGET RESET PERIOD 300 LOW")   # restore defaults

    def test_reset_idle_float_configures(self, raiden):
        # IDLE FLOAT = high-Z after the pulse (TREF-safe default). Configure only.
        r = raiden.cmd("TARGET RESET IDLE FLOAT")
        assert "OK" in r and "FLOAT" in r

    def test_reset_idle_hold_configures(self, raiden):
        # IDLE HOLD = keep driving nRST after the pulse (reliable on Nucleo).
        r = raiden.cmd("TARGET RESET IDLE HOLD")
        assert "OK" in r and "HOLD" in r
        raiden.cmd("TARGET RESET IDLE FLOAT")   # restore default

    def test_reset_idle_missing_mode_rejected(self, raiden):
        r = raiden.cmd("TARGET RESET IDLE")
        assert "ERROR" in r

    def test_reset_idle_unknown_mode_rejected(self, raiden):
        r = raiden.cmd("TARGET RESET IDLE WIBBLE")
        assert "ERROR" in r and "WIBBLE" in r

    def test_target_timeout_roundtrip(self, raiden):
        raiden.cmd("TARGET TIMEOUT 100")
        r = raiden.cmd("TARGET TIMEOUT")
        assert "100" in r

    def test_target_baud_roundtrip(self, raiden):
        raiden.cmd("TARGET BAUD 9600")
        r = raiden.cmd("TARGET BAUD")
        assert "9600" in r
        raiden.cmd("TARGET BAUD 115200")  # restore default

    def test_target_baud_out_of_range(self, raiden):
        r = raiden.cmd("TARGET BAUD 99")
        assert "ERROR" in r

    def test_target_format_roundtrip(self, raiden):
        raiden.cmd("TARGET FORMAT 8E1")
        r = raiden.cmd("TARGET FORMAT")
        assert "8E1" in r
        raiden.cmd("TARGET FORMAT 8N1")  # restore default

    def test_target_format_bad_spec(self, raiden):
        r = raiden.cmd("TARGET FORMAT 9Z9")
        assert "ERROR" in r

    def test_target_term_enter_exit(self, raiden):
        """TARGET TERM opens the raw console and Ctrl-] (0x1D) returns to the CLI."""
        raiden.ser.reset_input_buffer()
        raiden.ser.write(b"TARGET TERM\r\n")
        raiden.ser.flush()
        time.sleep(0.6)
        banner = raiden.ser.read(raiden.ser.in_waiting or 1).decode("utf-8", "replace")
        assert "TERM" in banner and "Ctrl-]" in banner
        raiden.ser.write(bytes([0x1D]))  # escape
        raiden.ser.flush()
        time.sleep(0.5)
        out = raiden.ser.read(raiden.ser.in_waiting or 1).decode("utf-8", "replace")
        assert "exited TARGET TERM" in out
        # confirm we are back at the CLI
        r = raiden.cmd("TARGET BAUD")
        assert "console baud" in r

    def test_target_term_auto_sends_sync(self, raiden):
        """TARGET TERM AUTO sends a 0x7F autobaud byte on connect."""
        raiden.ser.reset_input_buffer()
        raiden.ser.write(b"TARGET TERM AUTO\r\n")
        raiden.ser.flush()
        time.sleep(0.6)
        out = raiden.ser.read(raiden.ser.in_waiting or 1).decode("utf-8", "replace")
        assert "TERM" in out and "0x7F autobaud" in out
        raiden.ser.write(bytes([0x1D]))  # escape
        raiden.ser.flush()
        time.sleep(0.5)
        assert "exited TARGET TERM" in raiden.ser.read(
            raiden.ser.in_waiting or 1).decode("utf-8", "replace")

    def test_target_term_baud_and_auto_args(self, raiden):
        """TARGET TERM <baud> AUTO sets the rate and sends the sync byte."""
        raiden.ser.reset_input_buffer()
        raiden.ser.write(b"TARGET TERM 9600 AUTO\r\n")
        raiden.ser.flush()
        time.sleep(0.6)
        out = raiden.ser.read(raiden.ser.in_waiting or 1).decode("utf-8", "replace")
        assert "9600" in out and "0x7F" in out
        raiden.ser.write(bytes([0x1D]))
        raiden.ser.flush()
        time.sleep(0.4)
        raiden.ser.read(raiden.ser.in_waiting or 1)
        raiden.cmd("TARGET BAUD 115200")  # restore default

    def test_target_term_bad_baud_arg(self, raiden):
        r = raiden.cmd("TARGET TERM 99")
        assert "ERROR" in r

    def test_target_reset_no_target(self, raiden):
        """TARGET RESET toggles GP15, safe without target."""
        r = raiden.cmd("TARGET RESET")
        assert "ERROR" not in r

    def test_target_power_toggle(self, raiden):
        r = raiden.cmd("TARGET POWER ON")
        assert "ERROR" not in r

        r = raiden.cmd("TARGET POWER OFF")
        assert "ERROR" not in r

        raiden.cmd("TARGET POWER ON")  # restore

    def test_target_power_cycle(self, raiden):
        r = raiden.cmd("TARGET POWER CYCLE 100", wait=1.5)
        assert "ERROR" not in r

    @pytest.mark.parametrize("cmd", ["TARGET REBOOT", "TARGET REBOOT 100",
                                     "TARGET POWER REBOOT 100", "TARGET REB 100"])
    def test_target_reboot_alias(self, raiden, cmd):
        """TARGET REBOOT / TARGET POWER REBOOT are aliases for TARGET POWER CYCLE."""
        r = raiden.cmd(cmd, wait=1.5)
        assert "ERROR" not in r
        assert "OK: Target power cycling" in r

    @pytest.mark.parametrize("cmd", ["TARGET REBOOT WIBBLE", "TARGET REBOOT 100 200",
                                     "TARGET POWER REBOOT WIBBLE", "TARGET POWER CYCLE 100 200"])
    def test_target_reboot_bad_args(self, raiden, cmd):
        r = raiden.cmd(cmd, wait=1.5)
        assert "ERROR" in r
        assert "cycling" not in r

    def test_target_bad_subcommand(self, raiden):
        r = raiden.cmd("TARGET FOOBAR")
        assert "ERROR" in r


# ── UART1 switching (Target <-> GRBL bleed regression) ───────
#
# UART1 is shared between the Target (GP4/5) and GRBL (GP8/9). Regression for the
# TTL bleed where a TARGET command after a GRBL command wrote to UART1 while it
# was still routed to GP8/9 (bleeding bootloader traffic onto the GRBL
# controller). The fix makes target TX auto-reclaim UART1 from GRBL. No target
# or GRBL controller is attached — this only observes the pin-routing handover.

class TestUartSwitching:

    def test_target_send_reclaims_uart_from_grbl(self, raiden):
        raiden.cmd("GRBL POS", wait=3)     # inits GRBL UART on GP8/9 (grbl active)
        raiden.cmd("TARGET STM32F1")       # valid target so SEND is accepted
        r = raiden.cmd("TARGET SEND 7F", wait=2)
        assert "reclaimed from GRBL" in r  # auto-switched back to GP4/5
        assert "ERROR" not in r

    def test_grbl_still_works_after_target(self, raiden):
        """The reverse direction stays clean: a GRBL command after a target
        command re-inits the GRBL UART (grbl_init deinits GP4/5)."""
        raiden.cmd("TARGET SEND 7F", wait=1)   # target owns UART1
        r = raiden.cmd("GRBL POS", wait=3)      # must re-init GRBL on GP8/9
        assert "Grbl UART initialized" in r or "GP8" in r


# ── BYPASS per-family payload selection (error path only) ────
#
# Only the unsupported-family ERROR path is exercised here: it returns from the
# family gate BEFORE the sweep/POR glitch, so it drives no hardware and is safe
# under config_none. The F1/F4 happy path fires the power glitch and needs a
# wired target — that's power-int gated bench validation, not here.

class TestBypassPayloadFamily:

    def test_bypass_unsupported_family_errors(self, raiden):
        """A family with no ported BYPASS payload (e.g. STM32L4) must error at
        the family gate, before any sweep or glitch."""
        raiden.cmd("TARGET POWER INT")   # ensure not EXTERNAL (default anyway)
        raiden.cmd("TARGET STM32L4")
        r = raiden.cmd("TARGET GLITCH BYPASS", wait=3)
        assert "ERROR" in r
        assert "No BYPASS payload" in r
        assert "STM32F1" in r and "STM32F4" in r  # names the supported families

    def test_bypass_bad_voltage_errors(self, raiden):
        """The optional [voltage_mv] arg must reject non-numeric / out-of-range
        input at parse time, before any hardware access."""
        r = raiden.cmd("TARGET GLITCH BYPASS 5 0 notanumber", wait=1)
        assert "ERROR" in r and "voltage_mv" in r
        r = raiden.cmd("TARGET GLITCH BYPASS 5 0 9999", wait=1)  # > 3300 mV
        assert "ERROR" in r and "voltage_mv" in r

    def test_shadowbypass_bad_voltage_errors(self, raiden):
        """SHADOWBYPASS shares the same [voltage_mv] parse/range guard."""
        r = raiden.cmd("TARGET GLITCH SHADOWBYPASS 1 64 notanumber", wait=1)
        assert "ERROR" in r and "voltage_mv" in r
        r = raiden.cmd("TARGET GLITCH SHADOWBYPASS 1 64 9999", wait=1)  # > 3300 mV
        assert "ERROR" in r and "voltage_mv" in r


# ── TARGET I2C bootloader (parse/error paths only) ───────────
#
# Only the argument-validation paths are exercised here: they return BEFORE
# i2c_bl_enter() (which resets the target and bit-bangs GP4/GP5), so they drive
# no hardware and are safe under config_none. SCAN/SYNC/valid GET/READ need a
# wired target and are bench-only.

class TestI2CBootloaderParse:

    def test_i2c_no_subcommand_errors(self, raiden):
        r = raiden.cmd("TARGET I2C", wait=1)
        assert "ERROR" in r and "SCAN" in r  # usage lists subcommands

    def test_i2c_unknown_subcommand_errors(self, raiden):
        r = raiden.cmd("TARGET I2C BOGUS", wait=1)
        assert "ERROR" in r and "Unknown I2C subcommand" in r

    def test_i2c_bad_addr7_errors(self, raiden):
        r = raiden.cmd("TARGET I2C GET notanumber", wait=1)
        assert "ERROR" in r and "addr7" in r

    def test_i2c_read_usage_errors(self, raiden):
        r = raiden.cmd("TARGET I2C READ 0x08000000", wait=1)   # missing len
        assert "ERROR" in r and "READ" in r

    def test_i2c_read_len_range_errors(self, raiden):
        r = raiden.cmd("TARGET I2C READ 0x08000000 999", wait=1)  # len > 256
        assert "ERROR" in r and "1..256" in r


# ── External PSU command (error/parse paths only) ────────────
#
# These stay on the safe paths that return BEFORE the PSU UART claims GP10/11:
# unknown sub-command, missing/out-of-range args, and the power-ON exclusion
# (which refuses before retasking any pin). Actual PSU comms need the wired
# TENMA + MAX3232 and are bench-tested.

class TestPsu:

    def test_psu_usage_no_arg(self, raiden):
        r = raiden.cmd("PSU")
        assert "PSU" in r and ("VOLT" in r or "Usage" in r)
        assert "ERROR" not in r  # bare PSU prints usage/state, not an error

    def test_psu_unknown_subcommand_errors(self, raiden):
        r = raiden.cmd("PSU FOOBAR")
        assert "ERROR" in r

    def test_psu_volt_missing_arg_errors(self, raiden):
        r = raiden.cmd("PSU VOLT")
        assert "ERROR" in r

    def test_psu_volt_out_of_range_errors(self, raiden):
        r = raiden.cmd("PSU VOLT 99999")
        assert "ERROR" in r
        assert "range" in r.lower()

    def test_psu_curr_out_of_range_errors(self, raiden):
        r = raiden.cmd("PSU CURR 99999")
        assert "ERROR" in r
        assert "range" in r.lower()

    def test_psu_refused_while_target_power_on(self, raiden):
        """With the target power group ON, a PSU command must refuse (shared
        GP10/11) before retasking any pin."""
        raiden.cmd("TARGET POWER INT")
        raiden.cmd("TARGET POWER ON")
        try:
            r = raiden.cmd("PSU ID", wait=1)
            assert "ERROR" in r
            assert "power is ON" in r or "TARGET POWER OFF" in r
        finally:
            raiden.cmd("TARGET POWER OFF")

    def test_help_documents_gp12_crowbar_coexistence(self, raiden):
        """The crowbar gate is GP12 (moved off GP11 so it coexists with the PSU
        UART on GP10/11); HELP must say so. Text-only — no pin is driven."""
        r = raiden.cmd("HELP", wait=5)
        assert "EXT = GP10 supply, GP11 spare, GP12 crowbar gate" in r
        assert "GP12 crowbar gate stay usable alongside the PSU" in r


# ── Glitch execution ─────────────────────────────────────────

class TestGlitch:

    def test_glitch_execute(self, raiden):
        r = raiden.cmd("GLITCH")
        # May fail (no trigger) or succeed, but should not crash
        assert "Glitch" in r or "ERROR" in r

    def test_glitch_requires_arm(self, raiden):
        """GLITCH while disarmed must error, not silently no-op."""
        raiden.cmd("TRIGGER NONE")
        raiden.cmd("ARM OFF")
        r = raiden.cmd("GLITCH")
        assert "ERROR" in r or "Failed" in r

    def test_glitch_increments_count(self, raiden):
        """A successful manual GLITCH bumps the glitch count by exactly 1 (USB-verifiable)."""
        raiden.cmd("TRIGGER NONE")
        before = _glitch_count(raiden)
        assert "armed" in raiden.cmd("ARM ON").lower()
        assert "Glitch executed" in raiden.cmd("GLITCH")
        assert _glitch_count(raiden) == before + 1

    def test_glitch_auto_disarms(self, raiden):
        """Manual GLITCH auto-disarms (soft disarm): ARM reports DISARMED afterwards."""
        raiden.cmd("TRIGGER NONE")
        raiden.cmd("ARM ON")
        assert _is_armed(raiden.cmd("ARM"))          # armed before firing
        raiden.cmd("GLITCH")
        assert "DISARMED" in raiden.cmd("ARM")       # auto-disarmed after firing
        raiden.cmd("ARM OFF")

    def test_reset_command(self, raiden):
        r = raiden.cmd("RESET")
        assert "ERROR" not in r


# ── GLITCH_FIRED (GP22) marker latch ─────────────────────────
# GP22 is LOW from ARM until a fire and HIGH afterwards (until the next ARM).
# Regression: PIO0's GP22 output latch was never cleared, so after a manual
# GLITCH it stayed HIGH through the next ARM (no rising edge for a scope / TRACE,
# and clock boost started at arm), and any later arm that handed GP22 back to
# PIO (UART, ARM TRACE) picked the stale HIGH up. STATUS reports the pad level,
# so this is checkable over USB with nothing wired (only GP2/GP7/GP22 toggle).

def _gp22(raiden):
    r = raiden.cmd("STATUS", wait=2)
    m = re.search(r"Fired \(GP22\):\s*(HIGH|LOW)", r)
    assert m, "STATUS is missing the 'Fired (GP22):' line"
    return m.group(1)


def _manual_fire(raiden):
    raiden.cmd("ARM OFF")
    raiden.cmd("TRIGGER NONE")
    raiden.cmd("SET PAUSE 0")
    assert "OK: System armed" in raiden.cmd("ARM ON")
    assert "Glitch executed" in raiden.cmd("GLITCH")


class TestGlitchFiredMarker:

    def test_manual_glitch_latches_and_rearm_clears(self, raiden):
        for _ in range(3):   # repeatable: every ARM clears, every GLITCH sets
            raiden.cmd("ARM OFF")
            raiden.cmd("TRIGGER NONE")
            raiden.cmd("ARM ON")
            assert _gp22(raiden) == "LOW", "GP22 not cleared by ARM"
            raiden.cmd("GLITCH")
            assert _gp22(raiden) == "HIGH", "GP22 not latched by GLITCH"
        raiden.cmd("ARM OFF")

    @pytest.mark.parametrize("trigger,arm", [
        ("TRIGGER UART 3F RX", "ARM ON"),      # hands GP22 back to PIO (UART decoder)
        ("TRIGGER GPIO RISING", "ARM ON"),
        ("TRIGGER I2C 0x11", "ARM ON"),        # GP22 on SIO
        ("TRIGGER UART 3F RX", "ARM TRACE"),   # the stale-latch case on the trace path
        ("TRIGGER GPIO RISING", "ARM TRACE"),
        ("TRIGGER I2C 0x11", "ARM TRACE"),
    ])
    def test_rearm_on_other_trigger_clears_gp22(self, raiden, trigger, arm):
        _manual_fire(raiden)
        assert _gp22(raiden) == "HIGH"
        raiden.cmd(trigger)
        assert "armed" in raiden.cmd(arm).lower()
        try:
            assert _gp22(raiden) == "LOW", f"GP22 still HIGH after {trigger} + {arm}"
        finally:
            raiden.cmd("ARM OFF")
            raiden.cmd("TRIGGER NONE")


# ── Auto power-on at the connect/sync choke points ───────────

@pytest.mark.config_power_int
class TestAutoPowerOn:
    """SWD CONNECT and TARGET SYNC energise the target first, so a power-off boot
    default (or an explicit POWER OFF) doesn't leave them connecting to a dead
    target. USB-only: we assert power flips back ON even though no target is wired
    (the connect itself fails, which is fine — we only check it powered on first).

    GATED config_power_int: this drives the INTERNAL GP10/11/12 power group
    (POWER OFF then auto-ON), so it needs --config=power-int (confirm INTERNAL/
    ganged wiring, or no target). It does not run under the default config_none."""

    def test_swd_connect_auto_powers_target(self, raiden):
        raiden.cmd("TARGET POWER INT")
        raiden.cmd("TARGET POWER OFF")
        assert "(GP10/11/12): OFF" in raiden.cmd("TARGET POWER")
        raiden.cmd("SWD CONNECT", wait=2)        # no target -> connect fails, but powers on first
        assert "(GP10/11/12): ON" in raiden.cmd("TARGET POWER")
        raiden.cmd("SWD DISCONNECT")

    def test_sync_auto_powers_target(self, raiden):
        raiden.cmd("TARGET LPC")
        raiden.cmd("TARGET POWER INT")
        raiden.cmd("TARGET POWER OFF")
        assert "(GP10/11/12): OFF" in raiden.cmd("TARGET POWER")
        raiden.cmd("TARGET SYNC 115200 12000 50 1", wait=4)  # no target -> sync fails, powers on first
        assert "(GP10/11/12): ON" in raiden.cmd("TARGET POWER")


# ── API mode ─────────────────────────────────────────────────

class TestAPIMode:

    def test_api_on_off(self, raiden):
        r = raiden.cmd("API ON")
        assert "ON" in r or "+" in r

        r = raiden.cmd("API OFF")
        # After API OFF, response is in normal mode
        assert "ERROR" not in r

    def test_api_protocol(self, raiden):
        raiden.cmd("API ON")
        r = raiden.cmd("VERSION")
        assert "+" in r  # success indicator
        raiden.cmd("API OFF")

    def test_api_error_protocol(self, raiden):
        raiden.cmd("API ON")
        r = raiden.cmd("FOOBAR")
        assert "!" in r  # error indicator
        raiden.cmd("API OFF")


# ── Trace state management ───────────────────────────────────

class TestTrace:

    def test_trace_status_idle(self, raiden):
        raiden.cmd("TRACE RESET")
        r = raiden.cmd("TRACE STATUS")
        assert "IDLE" in r

    def test_trace_no_args_is_status(self, raiden):
        raiden.cmd("TRACE RESET")
        r = raiden.cmd("TRACE")
        assert "IDLE" in r or "Trace" in r

    def test_trace_rate_set(self, raiden):
        r = raiden.cmd("TRACE RATE 50")
        assert "OK" in r or "clkdiv" in r

    def test_trace_reset(self, raiden):
        r = raiden.cmd("TRACE RESET")
        assert "ERROR" not in r


# ── ADC one-shot reads (official 0-based channel naming) ─────

class TestAdc:

    def test_adc_channel0_is_gp26(self, raiden):
        r = raiden.cmd("ADC 0")
        assert "ADC0" in r and "GP26" in r and "voltage" in r

    def test_adc_channel1_is_gp27(self, raiden):
        r = raiden.cmd("ADC 1")
        assert "ADC1" in r and "GP27" in r and "voltage" in r

    def test_adc_bare_reads_both(self, raiden):
        r = raiden.cmd("ADC")
        assert "ADC0" in r and "ADC1" in r

    def test_adc_old_one_based_selector_rejected(self, raiden):
        # Channels are 0-based now; the old 1-based 'ADC 2' must error.
        r = raiden.cmd("ADC 2")
        assert "ERROR" in r


# ── Breakpoint management ────────────────────────────────────

class TestBreakpoints:

    def test_bp_list_empty(self, raiden):
        raiden.cmd("SET BP CLEAR ALL")
        r = raiden.cmd("SET BP LIST")
        assert "Breakpoints" in r or "none" in r.lower()

    def test_bp_clear_all(self, raiden):
        r = raiden.cmd("SET BP CLEAR ALL")
        assert "ERROR" not in r


# ── SWD speed ────────────────────────────────────────────────

class TestSWDSpeed:

    def test_swd_speed_query(self, raiden):
        r = raiden.cmd("SWD SPEED")
        assert "delay" in r.lower() or "kHz" in r or "speed" in r.lower()

    def test_swd_speed_set_and_read(self, raiden):
        raiden.cmd("SWD SPEED 2")
        r = raiden.cmd("SWD SPEED")
        assert "2" in r

        # Restore default
        raiden.cmd("SWD SPEED 1")


# ── SWD disconnect (no target needed — just releases pins) ────

class TestSWDDisconnect:

    def test_disconnect_accepted(self, raiden):
        """Regression: DISCONNECT was missing from swd_subcmds[], so every
        call was rejected as an unknown sub-command before reaching its
        (otherwise correct) handler."""
        r = raiden.cmd("SWD DISCONNECT")
        assert "Unknown" not in r
        assert "OK" in r


# ── ChipSHOUTER command guardrails (error paths) ─────────────
# These reject bad input in the firmware BEFORE anything is sent to the
# ChipSHOUTER, so they're safe with no CS connected (no arm/fire). Happy paths
# (CS ARM/FIRE/VOLTAGE) drive HV and need the CS, so they're not tested here.

class TestCsCommands:

    def test_cs_unknown_subcommand(self, raiden):
        assert "ERROR" in raiden.cmd("CS WIBBLE")

    def test_cs_voltage_out_of_range(self, raiden):
        r = raiden.cmd("CS VOLTAGE 999")          # > 500V max
        assert "ERROR" in r and "range" in r.lower()

    def test_cs_voltage_too_low(self, raiden):
        assert "ERROR" in raiden.cmd("CS VOLTAGE 100")   # < 150V min

    def test_cs_voltage_garbage(self, raiden):
        assert "ERROR" in raiden.cmd("CS VOLTAGE abc")

    def test_cs_pulse_out_of_range(self, raiden):
        r = raiden.cmd("CS PULSE 50")             # < 80ns min
        assert "ERROR" in r and "range" in r.lower()

    def test_cs_pulse_garbage(self, raiden):
        assert "ERROR" in raiden.cmd("CS PULSE xyz")

    def test_cs_trigger_bad_polarity(self, raiden):
        assert "ERROR" in raiden.cmd("CS TRIGGER HW BOGUS")


# ── Prefix matching ──────────────────────────────────────────

class TestPrefixMatching:

    def test_stat_matches_status(self, raiden):
        r = raiden.cmd("STAT")
        assert "System Status" in r or "RP2350" in r

    def test_ver_matches_version(self, raiden):
        r = raiden.cmd("VER")
        assert "Raiden Pico" in r

    def test_pin_matches_pins(self, raiden):
        r = raiden.cmd("PIN")
        assert "Pin Configuration" in r or "GP" in r


# ── TARGET GLITCH ROMGADGET (cli-errors rule: explicit errors) ──

class TestRomgadgetErrors:
    """ROMGADGET's run path drives SWD + power glitches (never run here);
    these cover only the argument-validation error paths, which are USB-only."""

    def test_romgadget_unknown_variant(self, raiden):
        r = raiden.cmd("TARGET GLITCH ROMGADGET 9")
        assert "ERROR" in r
        assert "variant" in r.lower()

    def test_romgadget_garbage_arg(self, raiden):
        # non-numeric args must NOT silently parse as variant 0 via strtoul
        # and launch the hardware sequence
        r = raiden.cmd("TARGET GLITCH ROMGADGET WIBBLE")
        assert "ERROR" in r
        assert "Bad ROMGADGET variant" in r


# ── TARGET GLITCH ETSRECON (cli-errors rule: explicit errors) ──

class TestEtsreconErrors:
    """ETSRECON's run path drives I2C + ADC on hardware (never run here);
    these cover only the argument-validation error paths, which are USB-only."""

    def test_etsrecon_garbage_phases(self, raiden):
        # non-numeric phases must error, not strtoul->0 and launch the sweep
        r = raiden.cmd("TARGET GLITCH ETSRECON WIBBLE")
        assert "ERROR" in r
        assert "Bad ETSRECON phases" in r

    def test_etsrecon_phases_out_of_range(self, raiden):
        r = raiden.cmd("TARGET GLITCH ETSRECON 9999")
        assert "ERROR" in r
        assert "Bad ETSRECON phases" in r

    def test_etsrecon_garbage_reps(self, raiden):
        r = raiden.cmd("TARGET GLITCH ETSRECON 80 WIBBLE")
        assert "ERROR" in r
        assert "Bad ETSRECON reps" in r


# ── TARGET GLITCH SHADOWTRACE (cli-errors rule: explicit errors) ──

class TestShadowtraceErrors:
    """SHADOWTRACE drives POR power-cycling + ADC1 capture on hardware (never run
    here); these cover only the argument-validation error paths (USB-only)."""

    def test_shadowtrace_garbage_samples(self, raiden):
        r = raiden.cmd("TARGET GLITCH SHADOWTRACE WIBBLE")
        assert "ERROR" in r
        assert "Invalid samples" in r

    def test_shadowtrace_garbage_reps(self, raiden):
        r = raiden.cmd("TARGET GLITCH SHADOWTRACE 1400 WIBBLE")
        assert "ERROR" in r
        assert "Invalid reps" in r


# ── TARGET I2C STRETCH / DLY (experimental; cli-errors rule) ──

class TestI2CStretchDly:
    """Experimental I2C clock-stretch decision-time tooling. config_none covers the
    no-bus paths: DLY sets/queries a variable (no reset, no I2C traffic) and the
    argument error paths. The STRETCH *measurement* drives the I2C bus, so its happy
    path is gated behind --config=swd-bl, not here. (A target type must be set first
    because the whole TARGET I2C path is STM32-only.)"""

    def test_i2c_dly_set_and_query(self, raiden):
        raiden.cmd("TARGET STM32F4")
        r = raiden.cmd("TARGET I2C DLY 50")
        assert "OK" in r and "50" in r
        r = raiden.cmd("TARGET I2C DLY")
        assert "50" in r
        raiden.cmd("TARGET I2C DLY 100")   # restore default

    def test_i2c_dly_out_of_range_rejected(self, raiden):
        raiden.cmd("TARGET STM32F4")
        r = raiden.cmd("TARGET I2C DLY 999999")
        assert "ERROR" in r

    def test_i2c_stretch_bad_count_rejected(self, raiden):
        # Bad N errors before any bus activity (never reaches the measurement).
        raiden.cmd("TARGET STM32F4")
        r = raiden.cmd("TARGET I2C STRETCH notanumber")
        assert "ERROR" in r

    def test_i2c_non_stm32_target_rejected(self, raiden):
        # The whole TARGET I2C path is STM32-only; a non-STM32 target must error.
        raiden.cmd("TARGET LPC")
        r = raiden.cmd("TARGET I2C DLY 50")
        assert "ERROR" in r and "STM32" in r
        raiden.cmd("TARGET STM32F4")   # restore a sane type for following tests


# ── Board identity: per-board USB alias (persisted to flash) ─────────
#
# SET NAME writes the alias to the top flash sector; the USB product string
# (iProduct) only changes on the next reboot, which these USB-only tests can't
# force. So we assert on the CLI text (which reflects the RAM cache immediately),
# not on the enumerated descriptor. Flash is written here, so keep writes few.
# An autouse fixture snapshots the board's alias + glitch params first and
# restores them after each test, so running this suite never leaves the bench
# board renamed/wiped (a later `make flash` would otherwise "preserve" that).


def _snapshot_board_config(raiden):
    """Capture the board's alias + glitch params via dedicated GET queries, so a
    test that mutates them can be rolled back. Robust by design: it reads each
    value with its own GET rather than scraping the multi-line CONFIG dump (which
    can truncate and silently drop a line). Returns (alias_or_None, {param: val})."""
    def get_num(cmd):
        lines = [l for l in raiden.cmd(cmd).splitlines() if l.strip()]
        for l in reversed(lines):
            m = re.search(r"(\d+)", l)
            if m and not l.strip().startswith(cmd):
                return m.group(1)
        return None

    alias = None
    for ln in raiden.cmd("GET NAME").splitlines():
        t = ln.strip()
        if not t or t.startswith("GET") or t.startswith(">"):
            continue
        if "unset" in t.lower():
            break
        tok = t.split()[0]
        if re.fullmatch(r"[A-Za-z0-9._-]{1,31}", tok):
            alias = tok
        break
    params = {p: get_num(f"GET {p}") for p in ("PAUSE", "WIDTH", "GAP", "VMIN", "COUNT")}
    return alias, params


def _restore_board_config(raiden, snap):
    """Replay a _snapshot_board_config() capture and persist it, so the bench
    board's name + defaults survive the test run intact."""
    alias, params = snap
    raiden.cmd(f"SET NAME {alias}" if alias else "SET NAME -")
    for p, v in params.items():
        if v is not None:
            raiden.cmd(f"SET {p} {v}")
    raiden.cmd("CONFIG SAVE")


class TestBoardIdentity:

    @pytest.fixture(autouse=True)
    def _preserve_identity(self, raiden):
        # These tests set/clear the alias; without this the suite would leave the
        # bench board renamed or unnamed and persist it to flash. Snapshot first,
        # restore after each test. (The crowbar is untouched, so it is left alone.)
        snap = _snapshot_board_config(raiden)
        yield
        _restore_board_config(raiden, snap)

    def test_set_get_name(self, raiden):
        r = raiden.cmd("SET NAME bench-test1")
        assert "OK" in r and "bench-test1" in r
        assert "reboot" in r.lower()          # reboot-to-apply notice
        assert "bench-test1" in raiden.cmd("GET NAME")

    def test_name_shows_in_status(self, raiden):
        raiden.cmd("SET NAME statcheck")
        r = raiden.cmd("STATUS", wait=2)
        assert "statcheck" in r
        assert "USB Serial" in r              # the unique chip-ID serial line
        assert "USB Mfr/Prod" in r
        assert "USB Device:" in r             # host device-path line
        assert "/dev/statcheck" in r          # the /dev/<alias> udev symlink for a named board

    def test_set_name_reports_real_serial(self, raiden):
        # The SET NAME confirmation prints the board's actual by-id path with the
        # real 16-hex chip serial filled in — NOT a literal "<serial>" placeholder
        # (regression: that half of the line was once hardcoded text). And the
        # serial it shows is the one shared source (board_config_serial), so it
        # equals STATUS's "USB Serial" and the USB iSerial descriptor / by-id port.
        before = raiden.cmd("GET NAME")
        prev = None
        for ln in before.splitlines():
            t = ln.strip()
            if t and not t.startswith("GET") and not t.startswith(">"):
                if "unset" not in t.lower():
                    prev = t.split()[0]
                break
        try:
            r = raiden.cmd("SET NAME serialchk")
            assert "<serial>" not in r         # placeholder must be substituted
            m = re.search(r"usb-Raiden_Pico_serialchk_([0-9A-Fa-f]{16})-if00", r)
            assert m, f"no real by-id serial in SET NAME output: {r!r}"
            serial = m.group(1)
            st = raiden.cmd("STATUS", wait=2)
            sm = re.search(r"USB Serial:\s*([0-9A-Fa-f]{16})", st)
            assert sm and sm.group(1) == serial  # one shared serial, not two sources
        finally:
            raiden.cmd(f"SET NAME {prev}" if prev else "SET NAME -")

    def test_set_name_missing_arg_errors(self, raiden):
        r = raiden.cmd("SET NAME")
        assert "ERROR" in r and "Usage" in r

    def test_set_name_with_space_errors(self, raiden):
        # A space splits into an extra token -> too many args -> explicit error,
        # never a silent partial set.
        before = raiden.cmd("GET NAME")
        r = raiden.cmd("SET NAME has space")
        assert "ERROR" in r
        assert raiden.cmd("GET NAME") == before   # unchanged

    @pytest.mark.parametrize("bad", ["bad!char", "has/slash", "x" * 40])
    def test_set_name_invalid_rejected(self, raiden, bad):
        raiden.cmd("SET NAME known")
        r = raiden.cmd(f"SET NAME {bad}")
        assert "ERROR" in r and "Invalid" in r
        assert "known" in raiden.cmd("GET NAME")   # rejected set left alias intact

    def test_clear_name(self, raiden):
        # '-' clears; also returns the bench to a clean slate for later runs.
        raiden.cmd("SET NAME willclear")
        r = raiden.cmd("SET NAME -")
        assert "OK" in r and "cleared" in r.lower()
        assert "unset" in raiden.cmd("GET NAME").lower()


class TestConfigStore:
    """CONFIG persist/restore/wipe. These mutate the board's persisted settings,
    so an autouse fixture snapshots the live config as a replayable recipe and
    replays it afterward — the bench board's name + defaults are left intact."""

    @pytest.fixture(autouse=True)
    def _preserve_config(self, raiden):
        # Snapshot the board's name + glitch defaults and replay them afterward,
        # so these persist/wipe tests leave the bench board intact. Shared with
        # TestBoardIdentity via the module-level helpers. Crowbar is left alone.
        snap = _snapshot_board_config(raiden)
        yield
        _restore_board_config(raiden, snap)

    def test_config_dump_is_replayable(self, raiden):
        raiden.cmd("SET WIDTH 123")
        r = raiden.cmd("CONFIG")
        # The dump is literally the commands to recreate the live state.
        assert "SET WIDTH 123" in r
        assert "SET PAUSE" in r and "SET GAP" in r and "SET COUNT" in r
        assert "TARGET CROWBAR" in r
        assert "# saved" in r               # live-vs-saved footer

    def test_config_save_and_restore(self, raiden):
        raiden.cmd("SET WIDTH 100")
        assert "OK" in raiden.cmd("CONFIG SAVE")
        raiden.cmd("SET WIDTH 222")
        assert "222" in raiden.cmd("GET WIDTH")
        r = raiden.cmd("CONFIG RESTORE")
        assert "OK" in r
        assert "100" in raiden.cmd("GET WIDTH")      # reverted to the saved value

    def test_config_wipe_keeps_name(self, raiden):
        raiden.cmd("SET NAME keepme")
        raiden.cmd("SET WIDTH 321")
        raiden.cmd("CONFIG SAVE")
        r = raiden.cmd("CONFIG WIPE")
        assert "OK" in r and "keepme" in r
        assert "keepme" in raiden.cmd("GET NAME")    # identity preserved
        assert "100" in raiden.cmd("GET WIDTH")      # params reset to default

    def test_config_wipeall_clears_name(self, raiden):
        raiden.cmd("SET NAME gonesoon")
        raiden.cmd("CONFIG SAVE")
        r = raiden.cmd("CONFIG WIPEALL")
        assert "OK" in r
        assert "unset" in raiden.cmd("GET NAME").lower()   # name cleared too

    def test_config_unknown_subcommand_errors(self, raiden):
        r = raiden.cmd("CONFIG BOGUS")
        assert "ERROR" in r

    def test_config_extra_arg_errors(self, raiden):
        # A valid sub-command with a trailing junk token must error, not silently
        # ignore the extra arg.
        r = raiden.cmd("CONFIG SAVE EXTRA")
        assert "ERROR" in r

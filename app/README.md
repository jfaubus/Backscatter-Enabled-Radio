# Capstone: backscatter BLE tag (nRF52840)

The tag reflects a CW carrier (2423.6 MHz) and switches between four reflect
loads (0, 90, 180, 270°) through an SP4T. Rotating through the loads shifts the
reflection by the rotation rate; rotating at 2.4 MHz ± 250 kHz turns it into a
BLE advertising packet on channel 38 (2426 MHz). An SPDT routes the antenna to
the rectifier (harvest) except while a packet is being sent.

PWM1 generates the switch pattern: EasyDMA streams the whole packet with no
gaps, on both select lines, so all four loads are used (single sideband).
Results and the history behind this design (why not QSPI, SPIM3 or the PWM
WaveForm decoder) are in `docs/bench-test-report.md`.

## Pin map

| Port  | Signal    | Driven by |
|-------|-----------|-----------|
| P0.23 | Mod_Sel0 (SP4T select, code bit 0) | PWM1 channel 0 during bursts, GPIO between |
| P0.22 | Mod_Sel1 (SP4T select, code bit 1) | PWM1 channel 2 during bursts, GPIO between |
| P0.24 | CTRL_SPDT (rectifier / SP4T)       | GPIO, high drive |

The pins are set in `boards/nrf52840dk_nrf52840.overlay` (`zephyr,user`).
The firmware is built with the nRF52840 DK board definition but runs on the
tag PCB; the DK is only the J-Link debugger.

SP4T codes (Mod_Sel1:Mod_Sel0) go round the loads in Gray order, so every step
changes one line: 0° = 00, 90° = 01, 180° = 11, 270° = 10.

## Build and flash

```sh
cd ~/zephyrproject/Backscatter-Enabled-Radio/app
west build -b nrf52840dk/nrf52840 -p always
west flash
```

The shell and logs are on SEGGER RTT (`JLinkRTTClient`), not UART. The tag
boots straight into sending the heart-rate packet (72 bpm, 1 ms gap between
bursts).
Type `sw` and Tab for the commands; `src/switch_ctrl.h` lists them all.

## How a packet is sent

1. `ble_adv.c` builds the ADV_NONCONN_IND packet (whitening, CRC).
2. `pwm_modulator.c` turns the bits into a switch code for every 16 MHz tick
   (62.5 ns): a phase accumulator rotates at 2.65 MHz for a 1 and 2.15 MHz for
   a 0, and each tick picks the nearest load. A 20 µs pre-roll before the
   packet and a 4-bit post-roll after it give the switch time to settle.
3. The tick stream is packed into Grouped-decoder PWM values: fixed 4-tick
   (250 ns) periods, one half-word per select line, each line changing at the
   period start and/or once at its compare value. The packing is lossless.
4. `pwm_pattern.c` plays the buffer once on PWM1 (~270 µs), with the SPDT on
   the SP4T only for the burst, then hands the pins back to GPIO on the idle
   code.

## Source files

| File | What it does |
|------|--------------|
| `main.c` | Boot settings and the burst loop |
| `switch_ctrl.c/.h` | Switch states, burst control and the `sw` shell commands |
| `pwm_modulator.c/.h` | Bits → PWM sequence (no Zephyr dependencies; host-testable) |
| `pwm_pattern.c/.h` | Plays a sequence on PWM1, plus timing diagnostics |
| `modulator.h` | Frequency plan and SP4T codes |
| `ble_adv.c/.h` | Advertising packet builder |
| `rf_switch.c/.h` | SPDT control |
| `hfxo.c/.h` | Keeps HFCLK on the 32 MHz crystal so the PWM timing is accurate |
| `board_pins.h` | Pin macros from the overlay |

## Notes

- **HFXO is not automatic.** On reset HFCLK runs from an internal RC oscillator
  good to only a few percent; `pwm_pattern_init()` requests the crystal
  through `hfxo_request()`. The request goes through the clock on/off service
  because the RC LFCLK's calibration also takes HFCLK.
- **The WaveForm decoder is a diagnostic only** (`sw pwmmode wave`,
  `sw pwmtop`). It plays any period shorter than 6 ticks twice, which caps the
  rotation at about 1.33 MHz.
- **Still provisional:** the CTRL_SPDT polarity (`SPDT_HARVEST_LEVEL` in
  `board_pins.h`). The 0 1 3 2 code order is confirmed by measurement.
- **The RTT input buffer holds 16 bytes,** so type long commands slowly.

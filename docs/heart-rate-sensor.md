# Heart-Rate Sensor: Bring-Up and Getting Good Data

Bench notes from bringing up the tag PCB's heart-rate sensor on the `mvp` branch, 2026-11-30.
**Result:** `hr measure` returned **71 bpm** from a fingertip, and an independent analysis of a
separate 10 s raw capture agreed (72 bpm dominant frequency, 71 bpm from 11 counted beats).

## Summary

- The board carries a **MAXM86161** (I2C address 0x62, part ID 0x36), **not a MAX30101** (0x57).
  The firmware was written for the MAX30101, so the sensor never answered.
- Zephyr has no standalone MAXM86161 driver, so `src/maxm86161.c` drives it directly over I2C:
  IR LED only, 50 samples/s, polled FIFO. The heart-rate algorithm in `src/hr.c` is unchanged.
- Getting a usable pulse took two things: **about 15 mA of IR current** (6 mA was too weak) and a
  **still, lightly resting, shaded fingertip**.

## Symptoms and diagnosis

At boot the original firmware logged:

```
<err> MAX30101: Could not get Part ID
<err> hr: MAX30101 init failed (-5)
```

and `hr measure` then failed with `sensor error -19`. The `-5` (`-EIO`) is the MAX30101 driver
getting no acknowledgement at 0x57; the `-19` (`-ENODEV`) follows from it, because the failed init
marks the device not ready.

What was ruled out, in order:

| Suspect | Check | Finding |
| --- | --- | --- |
| AEM30940 LDOs off | `pmic` showed STATUS[2:0] = 000 | Not the cause: the sensor runs from the bench supply, not the AEM LDOs. The AEM is just idle on the bench. |
| Sensor_EN (P0.26) | P0 OUT/DIR registers | Driven high as an output, as intended |
| I2C pins | TWI0 PSEL.SCL / PSEL.SDA | P0.13 / P0.15, as in the overlay |
| Bus wiring, pull-ups, ground | `i2c scan` | Bus works: one device acknowledges |
| Which device | `i2c scan`, then register 0xFF | **0x62, part ID 0x36 = MAXM86161** (a MAX30101 is fixed at 0x57 and reads 0x15) |

The `i2c scan` that settled it needs `CONFIG_I2C_SHELL=y`. That and `CONFIG_GPIO_SHELL=y` are now in
`prj.conf` for bench work:

```
i2c scan i2c@40003000
i2c read_byte i2c@40003000 0x62 0xff     # part ID: 0x36
```

## Driver configuration (`src/maxm86161.c`)

| Setting | Register | Value | Notes |
| --- | --- | --- | --- |
| LED sequence | 0x20 | 0x02 | Slot 1 = LED2 (IR); all other slots off |
| IR current | 0x24, range 0x2A | 0x80, range 31 mA | ~15 mA (0.12 mA per LSB) |
| Green / red current | 0x23 / 0x25 | 0 | Off |
| Sample rate | 0x12 | 0x08 | PPG_SR = 0x01: 50.027 samples/s, no averaging |
| Integration / ADC range | 0x11 | 0x0B | 117 µs, 16 µA, ambient light cancellation on |
| LED settling | 0x13 | 0x40 | 12 µs |
| Photodiode bias | 0x15 | 0x01 | 0–65 pF |
| FIFO | 0x0A | 0x0A | Roll-over on; flushed before each measurement |

Init sequence: check the part ID, soft reset, wait for PWR_RDY, write the configuration while in
shutdown, flush the FIFO, leave shutdown. FIFO entries are 3 bytes (5-bit tag, 19-bit count); only
tag 0x01 (slot 1) is used.

### How each setting was verified on the board

| Check | Method | Result |
| --- | --- | --- |
| Configuration took | `hr regs` readback | Every register as written |
| Sample rate | `hr raw 100` timing | 100 samples in 2001 ms (50/s) |
| Signal comes from the LED | IR current set to 0 with `i2c write_byte` | ~82,000 counts → 0 |
| LED2 is the IR LED | Phone camera at the sensor | Faint purple glow on camera, invisible to the eye |

The IR LED never looks lit to the eye. It is also only on for 117 µs per 20 ms sample (0.6% duty),
which is too dim for most cameras at the normal settings. For the camera check the LED was
temporarily run at 400 samples/s and 31 mA:

```
i2c write_byte i2c@40003000 0x62 0x12 0x28    # 400 samples/s
i2c write_byte i2c@40003000 0x62 0x24 0xff    # 31 mA
```

A reset restores the defaults; do not run `hr measure` in this mode, since it assumes 50/s.

## Getting good heart-rate data

### What failed

At ~6 mA with a fingertip on the sensor:

- `hr measure`: `no heart rate: fewer than 3 beats` (DC 110,024, pulse amplitude 299, 1 beat).
- A 6 s raw capture was dominated by drift and movement: the level climbed ~1,500 counts, per-second
  swings varied 470–1,215 counts, and only 29% of the varying signal was in the heart-rate band
  (42–210 bpm), with no single dominant frequency.
- The DC level filled only ~21% of the ADC, so the pulse was small next to the drift.

### What worked

At ~15 mA, with the fingertip resting still and shaded:

| Measure | Value |
| --- | --- |
| `hr measure` | **71 bpm** (DC 304,625, pulse amplitude 720, 6 beats) |
| DC level | 305,000 counts, 58% of full scale (no saturation) |
| Dominant frequency, 10 s capture | **72 bpm**, 31× the band median, 62% of the varying signal |
| 2nd harmonic | Present at 144 bpm |
| Peaks on the filtered signal | 11 beats, mean interval 0.85 s → **71 bpm** |
| Beat-to-beat spread | 107 ms (normal heart-rate variability) |
| Pulse size | About 0.4% of DC |

### Technique

1. **Rest the fingertip on the sensor; do not press.** Pressure squeezes the blood out of the
   fingertip and flattens the pulse.
2. **Keep still.** Support the hand on the table. Movement and pressure changes produce drift
   larger than the pulse itself.
3. **Shade the sensor** from room light, for example with a cupped hand.
4. **Wait a moment before measuring.** `hr measure` throws away the first second for this reason.
5. **When a reading fails, look at the waveform** rather than retrying blindly:

   ```
   hr raw 500     # 10 s of "index,ir" lines; prints how long the capture took
   ```

   A good capture shows a steady DC level with a small, regular ripple at the heart rate. A slow
   climb or sudden steps mean movement or changing pressure.

### LED current

- ~6 mA (0x32): too weak. DC ~21% of full scale; the pulse drowned in movement.
- **~15 mA (0x80): the default.** DC ~58% of full scale on a fingertip, with headroom.
- The average draw stays under 0.1 mA, because the LED is only lit 0.6% of the time.
- Raise the current further only if `hr raw` shows the DC level well below half scale. Keep it
  clear of 524,287 counts (19-bit full scale), where the pulse would clip.

To try a different current without rebuilding (lost on reset):

```
i2c write_byte i2c@40003000 0x62 0x24 0x80    # 0.12 mA per LSB on the 31 mA range
```

## Shell reference

| Command | Purpose |
| --- | --- |
| `hr measure` | One heart-rate measurement (~7 s): 1 s settling, 6 s window |
| `hr raw [n]` | n raw IR samples (default 50, max 500) as `index,ir`, plus the capture time |
| `hr regs` | Dump the MAXM86161 configuration registers |
| `pmic` | AEM30940 STATUS pins (LDOs ready, battery low, MPP evaluation) |
| `i2c scan i2c@40003000` | List devices on the sensor bus |

The RTT input buffer holds 16 bytes, so type long commands slowly rather than pasting them.

## Open items

- `hr measure` uses a 6 s window, which resolves the frequency to about 10 bpm, and sets its beat
  threshold at half the tallest peak, so one movement spike can hide the real beats. A longer window
  or a band-pass filter before peak detection would make it more robust.
- The driver configuration was written from the MAXM86161 register map and confirmed on the board
  (register readback, sample timing, LED on/off, camera). The datasheet itself was not re-checked.
- The AEM30940's LDOs stay off on the bench (STATUS = 000). That doesn't affect the sensor while
  it runs from the bench supply, but it matters once the tag runs from harvested power.

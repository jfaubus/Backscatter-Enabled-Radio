# Backscatter BLE Tag — Bench Test Report

2026-11-29 · Julia Faubus

## Summary

The tag's BLE advertising packet decodes over the air with double-sideband switching on either SPIM3 or PWM (about 3–8% bad CRC). Four-load single-sideband over the PWM Grouped decoder is electrically correct and gives 14–17 dB image suppression, but its packets were lost to the switch tree's slow settling after a state change. Idling on each pattern's first code fixes the double-sideband pairs, and an 8–20 µs pre-roll fixes single-sideband (about 1,000 packets per 40 s).

Findings so far:

- **QSPI cannot send a whole packet.** It splits writes into 256-byte page programs with ~25 µs gaps, so receivers never synced.
- **The tag PCB's switch path fails at 32 MHz QSPI clock;** 16 MHz and below are clean. Cause still unknown.
- **The PWM WaveForm decoder plays any value shorter than 6 ticks twice,** capping rotation at 1.33 MHz. The Grouped decoder runs cleanly at fixed 4-tick periods.
- **The PWM peripheral matches SPIM3** with the same double-sideband waveform.
- **The switch tree settles slowly after a state change:** a pair fails whenever the select lines idle on a different code from its first code, because the switch then changes state 1 µs before the packet. Idling on the pair's first code (now the default) lifts 90°↔180°, 270°↔180° and 90°↔270° from 15–116 to 1,300–1,700 packets. A pre-roll of 8–20 µs before the packet fixes four-load SSB (12 → about 1,000 packets).
- **Power:** about 1.43 mA (4.7 mW at 3.3 V) at a 1 ms packet period, measured with a PPK2 under conditions that need repeating.

Next step: run a controlled range sweep (carrier antenna fixed relative to the tag, only the receiver moved), re-measure the pairs with the raw receiver, and repeat the power measurements; single-sideband with a 20 µs pre-roll is the boot default, and the raw receiver shows at least 95% of its packets synced with 99.6% of them bit-exact.

## Test setup

The firmware runs on the tag PCB's nRF52840; the nRF52840 DK only acts as the J-Link debugger through its Debug out header.

| Item | Role | Notes |
| --- | --- | --- |
| Tag PCB (nRF52840) | Runs the firmware, drives the RF switches | Mod_Sel1 on P0.22, Mod_Sel0 on P0.23, CTRL_SPDT on P0.24; P0.20 unconnected |
| SP4T + four loads | 0/90/180/270° reflection states | Gray order 00 → 01 → 11 → 10 (Mod_Sel1:Mod_Sel0) |
| SPDT | Antenna to rectifier (harvest) or SP4T | On SP4T only during bursts |
| nRF52840 DK (PCA10056) | J-Link debugger, RTT shell | Firmware is still built for the DK board definition |
| Signal generator | CW carrier | 2423.6 MHz, so the +2.4 MHz shift lands on BLE channel 38 (2426 MHz) |
| Circulator | Carrier in, reflection out | Conducted tests: port 3 to the analyzer; OTA tests: port 3 to an antenna |
| Signal Hound SA44B + Spike 4.0.18 | Spectrum analyzer | Driven over Spike's SCPI port 5025 from WSL |
| nRF52840 Dongle (PCA10059) | BLE sniffer | nRF Sniffer 5.0.0 firmware, Wireshark 4.6 on Windows (COM7) |

Firmware: Zephyr app in `Backscatter-Enabled-Radio/app`, branches `load_cycle_rotation` and `spim_dsb_test`. Shell and logs go over SEGGER RTT. Most measurements were scripted: RTT commands to the tag, SCPI sweeps on Spike, and tshark captures on the sniffer.

## Firmware bring-up and switch control

The switch-control basics work: loads cycle on schedule, and the select-line bit order was wrong and is fixed.

| Test | Result |
| --- | --- |
| Hold each SP4T load 60 s, then 30 s (`BOOT_CYCLE_S`), boot without a terminal | Advanced 0° → 90° exactly on schedule (log at 00:01:00, then at 00:00:30) |
| Select-line bit order | Mod_Sel0 (LSB) and Mod_Sel1 (MSB) were swapped in both the GPIO and QSPI nibble paths; fixed so Mod_Sel0 = IO3/P0.23, Mod_Sel1 = IO2/P0.22 |
| Host test of nibble packing after the fix | Nibbles 0 → 8 → C → 4 = codes 00 → 01 → 11 → 10 |
| Pin readback on the chip (GPIO OUT register) | 0°: both low; 90°: only P0.23 high |
| LED1 run indicator | Added, then reverted at request (P0.13 was driven low for a few minutes on the tag PCB) |
| UART0 | Disabled in the overlay; the DK definition was driving P0.05/P0.06 on tag-PCB nets |

The debugger link dropped six times during the session, each after the bench was handled (switches, antenna, cabling); reseating the debug cable or power-cycling fixed it. The reset reason was read only a few times: reset-pin after power-cycles, and no reset at all across the later 60 s test runs.

## Host-side verification

The packet bytes and the modulation tables are correct; what these checks could not see was how the burst actually leaves the chip.

| Check | Method | Result |
| --- | --- | --- |
| Packet against the BLE spec | Firmware's `ble_adv.c` compiled on the host; independent decoder (whitening, CRC-24) written from the spec | Preamble 0xAA, access address 0x8E89BED6, ADV_NONCONN_IND, random TxAdd, CRC OK |
| Packet contents | Same decoder | 33 bytes: AdvA C0:BE:AC:00:00:01, Flags, name CAPSTO, Heart Rate service data 00 48 |
| Burst demodulation (32 MHz tables) | Burst nibbles decoded back to load states and rotation rate | 264/264 bits; mean 2.665 / 2.132 MHz for 1 / 0 (target 2.650 / 2.150); loads held 3–4 ticks; 4232-byte burst |
| Board vs host packet | `sw adv 72` hex dump over RTT compared with the host build | All 33 bytes identical |

The `ble_adv.h` comment still says the name is BEACON; the code sends CAPSTO.

## First over-the-air attempts (QSPI path)

No over-the-air run on the QSPI path decoded a single packet, good CRC or bad. Several runs were also invalidated by bench problems.

| Run | What happened | Outcome |
| --- | --- | --- |
| Sideband check, `sw tone 2400000 up` | Read by eye on a separate analyzer | Upper sideband stronger |
| Sniffer, 30 s, `sw adv 72` | 15,163 packets, 4,941 on ch 38, none from the tag; 3 length-23 bad-CRC packets were Apple devices | No decode |
| Spike check | No carrier at 2423.6 MHz (−86.7 dBm, noise floor) | Carrier was off |
| Carrier back on | Carrier −43.5 dBm; tone at +2.4 MHz invisible, 45+ dB below carrier | Tag reflection too weak over the air |
| Sniffer after antenna rework | Debugger had lost the board, so it was likely back in the load cycle | Invalid run |
| Radiated check | Carrier −101.6 dBm at Spike's antenna | Open RF path, then fixed (−39.7 dBm) |
| Sniffer, boot-into-adv firmware, 60 s | Channel 38 band 17–26 dB over harvest at Spike; sniffer saw nothing from the tag | Signal present but never synced (see Root cause) |

## Conducted circulator tests

Cabling the tag through a circulator to the analyzer showed the switches work, but at 32 MHz QSPI clock the sideband was weak, erratic and barely single-sided.

**Analyzer overload.** The circulator leaks the carrier to the analyzer at about −5 dBm. At Spike's default −20 dBm reference level the SA44B compressed (carrier read −11.8 dBm, not −5.3) and could generate a false product at the image frequency. All later conducted runs use +10 dBm.

| Measurement (32 MHz SCK, RLEVEL 0 dBm) | Result |
| --- | --- |
| Held loads 0 / 90 / 180 / 270° | Carrier −3.4 / −7.0 / −6.3 / −3.4 dBm: each load changes the reflection |
| Tone up, +2.4 / −2.4 MHz | −38.7 / −44.2 dBm, 5.5 dB suppression |
| Tone down, −2.4 / +2.4 MHz | −38.7 / −43.4 dBm, 4.7 dB suppression |
| Conversion, tone up | −33.4 dBc |
| −7.2 MHz spur, tone up | −53 dBm |

**Order sweep and repeatability.** The three distinct SP4T code orders (0 1 3 2, 0 1 2 3, 0 2 1 3) were each measured twice in each direction. The same setting swung by up to 18 dB between runs, so the orders could not be ranked. Four repeats of one state gave +2.4 MHz readings from −53 to −38 dBm, with peaks 34–60 kHz off-frequency. Ruled out as causes: missed pulses (the SA44B makes ~9 sweeps per hold; back-to-back bursts did not help) and clock drift (HFCLK stayed on the crystal in 1,879 of 1,879 samples).

## QSPI clock investigation

With the output frequency held fixed, only the 32 MHz QSPI clock broke the modulation; every clock from 16 MHz down worked.

![The sideband collapses only at 32 MHz QSPI clock](img/qspi-sck-sweep.png)

*Spike SCPI sweeps, 10 kHz RBW, RLEVEL +10 dBm · tone requested at 0.3 MHz × divider · 2026-11-28*

At 16 MHz and below the sideband sits 2–4 dB under the carrier leak with 20–34 dB image suppression, close to an ideal switched-load modulator.

| Test | Result |
| --- | --- |
| Tone frequency sweep at 32 MHz (0.3–2.4 MHz, 104–833 ns per load) | All −52 to −62 dBm: hold time is not the limit |
| SCK moved to unconnected P0.20 (IO0 to P0.19) | 32 MHz still −55 to −63 dBm; 16 MHz unchanged at −9.2 dBm: SCK-trace coupling ruled out |
| Chip errata | nrfx has a 32 MHz QSPI workaround only for nRF5340 (anomaly 121), none for nRF52840 |
| DK onboard-flash hypothesis | Withdrawn: the firmware runs on the tag PCB, where no flash shares the QSPI pins |
| First divider sweep (tone scaled with the clock) | 16 MHz read −57 to −60 dBm there, contradicted by every later 16 MHz test; treated as an unreliable run |

The 32 MHz failure on the tag PCB is still unexplained. Page splitting (next sections) adds gaps but cannot account for a ~50 dB drop.

## 16 MHz modulator tables

Rebuilding the QSPI tables for 16 MHz recovered the full 2.4 MHz shift: about −9 dBm sideband and 26–30 dB image suppression, repeatable within 0.8 dB.

**Simulation first.** The real `modulator.c` was compiled for 32 MHz and for 16 MHz (16 ticks per bit). Its switch states were turned into an ideal reflection and passed through a 1 MHz receiver filter and FM demodulator.

| Simulated (ideal switch) | 32 MHz | 16 MHz |
| --- | --- | --- |
| Bit errors | 0 / 264 | 0 / 264 |
| Δf1 avg (spec 225–275 kHz) | 252 kHz | 249 kHz |
| Δf2/Δf1 (spec ≥ 0.8) | 0.81 | 0.84 |
| Worst-case eye | 132 kHz | 125 kHz |
| Energy at image band | −31 dB | −16 dB |
| Extra spurs (−0.8 / −4.0 / +8.8 MHz) | — | about −13 to −14 dBc each |

**Measured on the board (conducted, 2.4 MHz tone).**

| | 32 MHz build | 16 MHz build |
| --- | --- | --- |
| Wanted sideband | −59 to −63 dBm | −8.7 to −10.0 dBm |
| Image suppression, up / down | 0–4 dB | 26.2, 26.9 / 29.7, 29.9 dB |
| Spurs −0.8 / +8.8 / −7.2 MHz | — | −15 to −17 / −16 / −12 to −13 dBc |
| BLE packet band | — | +37 dB over harvest (−12 dBm) |

In simulation the minimum alternating-bit deviation was 125–132 kHz in both builds, below the 185 kHz spec, because the modulator uses plain FSK without Gaussian shaping.

## Root cause: QSPI page splitting

The QSPI peripheral splits every write into 256-byte page programs, so the 265 µs packet left the chip as nine 32 µs fragments with ~24 µs gaps. A BLE receiver needs 40 µs of unbroken preamble and access address to sync, which is why the sniffer never logged even a bad-CRC packet from the tag.

The chip's QSPI IFCONFIG0 register read PPSIZE = 256 bytes. A new `sw burstus` command timed one burst with the 64 MHz DWT cycle counter:

| Burst | Payload time | Measured | Pages | Gap per page |
| --- | --- | --- | --- | --- |
| BLE packet, 2,120 B at 16 MHz | 265 µs | 481 µs | 9 | 24 µs |
| Tone, 8,192 B at 16 MHz | 1,024 µs | 1,817 µs | 32 | 24.8 µs |
| Tone, 8,192 B at 32 MHz | 512 µs | 1,405 µs | 32 | 27.9 µs |

The largest page is 512 bytes, at most 64 µs of unbroken output at 16 MHz, so no QSPI setting can carry a whole packet. Tones survive chopping mostly intact, which is why the conducted tests looked healthy; the chopping likely explains the peaks seen 20–50 kHz off-frequency.

## SPIM3 double-sideband path

Streaming the packet through SPIM3 on Mod_Sel0 alone produced the first decoded packets over the air, and moving the sniffer closer raised good CRC to 93.5%.

SPIM3 sends a whole EasyDMA buffer as one unbroken bitstream, but only MOSI carries data. Mod_Sel0 toggles between the 0° and 90° loads with Mod_Sel1 held low. That makes copies at both carrier ±2.4 MHz; the +2.4 MHz copy is a valid channel 38 packet. In simulation it decoded 0/264 bit errors, with each sideband at −7.4 dB versus −1.9 dB for the four-load path.

**Gap check.** The first timing showed 54 µs extra, traced to a byte-wise `memcpy` inside the timed window. After removing it, a 530-byte packet took 277 µs and a 4,096-byte tone 2,060 µs: bits plus a fixed 12 µs, so no gaps between bytes.

| Over-the-air run (60 s, carrier 2423.6 MHz) | Tag packets | Good CRC | RSSI avg (range) |
| --- | --- | --- | --- |
| Carrier off (run invalid) | 0 | — | — |
| Sniffer at original distance | 531 | 440 (83%) | −51.9 dBm (−59 to −48) |
| Sniffer moved closer | 961 | 899 (93.5%) | −39.4 dBm (−43 to −33) |

Every good packet decoded as ADV_NONCONN_IND from C0:BE:AC:00:00:01, name CAPSTO, Heart Rate service data 00 48. At Spike the channel 38 band read −49 to −62 dBm with the mirror at about −66 dBm. Bad-CRC packets arrived at the same RSSI as good ones (−39.5 vs −39.4 dBm), so the residual errors are not a signal-strength problem.

## SPIM3 16 vs 32 MHz

Running SPIM3 at 32 MHz did not reduce errors: 5.2% bad CRC versus 3.6% at 16 MHz, so 16 MHz stays the default.

Simulation predicted 32 MHz would help: worst-case eye 164 vs 135 kHz, minimum alternating-bit deviation 200 vs 167 kHz. SPIM3 ran gaplessly at 32 MHz on P0.23 (1,058 B in 264 µs plus 12 µs). Runs alternated rates with 45 s captures so drift hit both equally; carrier −39.5 to −42.6 dBm, no resets.

| Run | Rate | Tag packets | Bad CRC | RSSI good / bad |
| --- | --- | --- | --- | --- |
| 1 | 16 MHz | 1,336 | 46 (3.4%) | −39.6 / −39.4 dBm |
| 2 | 32 MHz | 749 | 35 (4.7%) | −39.8 / −39.4 dBm |
| 3 | 16 MHz | 860 | 32 (3.7%) | −39.7 / −39.4 dBm |
| 4 | 32 MHz | 936 | 53 (5.7%) | −39.8 / −39.6 dBm |
| Total | 16 MHz | 2,196 | 78 (3.6%) | |
| Total | 32 MHz | 1,685 | 88 (5.2%) | |

The 1.6-point gap is borderline (two-proportion test, p ≈ 0.01). Either way, timing resolution is not what limits the error rate.

## PWM path: WaveForm decoder

Julia's `testing_pwm_arch` design drives both select lines from PWM1 by EasyDMA, which avoids QSPI's page gaps, but the WaveForm decoder cannot fetch a new value faster than every 6 ticks (375 ns).

Her sequence builder is correct: the real packet is 1,262 periods, 20,000 packets build with no period under the 3-tick minimum, a tick-by-tick replay matches the intended switch states, and it simulates to 0/264 bit errors. The branch had two bugs, fixed on `pwm_ssb_test`: the Mod_Sel pins were swapped (it predates the bit-order fix; simulated 114/264 errors on channel 38), and the HFXO request failed at boot so `main()` returned before its burst loop.

| Fixed-length test (`sw pwmtop`) | Periods per value | Burst time vs expected |
| --- | --- | --- |
| 3, 4, 5 ticks | 1.98–1.99 | about 2× |
| 6 ticks and longer | 1.00 | exact |
| BLE packet (mostly 3–4 ticks) | 2,520 periods for 1,262 values | 531 µs for 267 µs |

Each value plays twice and the lines reset to its start level, so the rotation steps back and forth. Spike showed the energy at ±1.2 MHz, matching a simulation of the doubled waveform. WaveForm mode therefore tops out at a 1.33 MHz rotation. An earlier capture that appeared to decode this packet at 97.9% was stale buffered packets (see Back-to-back comparisons).

## PWM Grouped single-sideband

The PWM's Grouped decoder fetches only 4 bytes per period and plays cleanly at fixed 4-tick periods, which gives a gapless four-load single-sideband packet with no hardware change.

| Grouped fixed-period test (`sw pwmgrp`) | Periods per value |
| --- | --- |
| 3 ticks | 1.99 (doubles) |
| 4 ticks, 200 and 2,000 periods | 1.00, exact timing |
| 5, 6, 8 ticks | 1.00 |

Same-line changes are at least 3 ticks apart, so in each 4-tick period a line changes at most at the period start plus once at its compare; this held for the real packet and 20,000 others. The builder makes 1,066 periods (4,264 B) that are byte-identical on the board and play in 267.4 µs with no doubling. Host replay matches the intended switch states exactly and simulates to 0/264 bit errors with the mirror 15.6 dB down.

Over the air at a 1 ms period (`sw period`, 99 bpm payload unique to this board):

| Measurement | Result |
| --- | --- |
| Spike, 3 runs: channel 38 band / mirror | −35.8 to −36.4 / −50.4 to −50.9 dBm: 14.4–14.6 dB image suppression |
| Sniffer, 2 × 45 s | 641 and 770 good CRC; 88–89% good counting every packet with the tag address; RSSI −42 dBm |

At the original 10 ms period only 11 packets arrived in 60 s and one Spike run missed the bursts; the 1 ms period fixed both.

## Back-to-back comparisons

With the same double-sideband waveform, the PWM peripheral matches SPIM3; adding the four-load rotation is what costs packets.

**Stale packets.** The sniffer flushes packets it buffered from earlier firmware when a new capture starts: 72 bpm packets appeared only in the first 3–11 s of captures, at exactly this board's RSSI. An apparent second transmitter and the apparent 97.9% WaveForm decode were both this. Comparison runs therefore use a 99 bpm payload and count only from 10 s into each capture.

| Session | SPIM3 double-sideband | PWM double-sideband | PWM single-sideband |
| --- | --- | --- | --- |
| A/B, first setup | 7.1% and 6.9% bad (1,862 and 1,662 pkts) | — | 15.8% bad (557 pkts) |
| Five-run, before realignment | 7.4% (1,830) | 2.5% (2,558) | 8.8% (972) |
| Five-run, antennas 5 in apart | 8.1% (1,362) | 7.3% (1,358) | 12.2% (49) and 26.7% (30) |

Packet counts are per 40 s. Single-sideband consistently had the strongest channel 38 band on Spike and the highest RSSI at the sniffer, yet the sniffer synced to 3–30× fewer of its packets. Identical runs vary about 2× in packet count, so only differences of 10× or more are meaningful.

## The 180° state

Every switching pattern that uses the 180° state (code 3, `11`: Mod_Sel1 on P0.22 and Mod_Sel0 on P0.23 both high) loses 5–150× of its packets, and a resolder of the 180° load did not fix it. The diagonal pairs later showed the fault is wider than this one state (see [Diagonal pairs and the switch tree](#diagonal-pairs-and-the-switch-tree)).

The pair test sends the double-sideband waveform on one select line while the other is held (`sw dsbpair`), covering each pair of adjacent loads. Packets per 40 s, bad CRC in brackets:

| Load pair | Uses 180° | Before resolder | After resolder (bench supply) |
| --- | --- | --- | --- |
| 0° ↔ 90° | no | 895 (8.6%), repeat 1,858 (7.8%) | 438 (5.3%), repeat 763 (4.8%) |
| 0° ↔ 270° | no | 1,986 (8.2%) | 917 (2.9%) |
| 90° ↔ 180° | yes | 120 (5.8%) | 90 (0%) |
| 270° ↔ 180° | yes | 14 (14.3%) | 6 (0%) |
| Four-load single-sideband | yes | 25 (28%) | 26 (11.5%), mirror 17.4 dB down |

It is not one select line: both lines work in the pairs without 180°. The 180° pairs put as much or more energy into the channel 38 band as the good pairs, so the state switches strongly but does not produce clean FSK.

**Held still, 180° is clean.** With each load held (`sw phase`), the noise skirt 5–200 kHz from the carrier was −72 to −74 dBm in every state including harvest, and the only close-in spurs (±30 kHz, about −87 dBm) appeared in all states, so they come from the sig gen or analyzer.

**Switching speed: inconclusive.** Square-wave tones per pair at 0.3–2.4 MHz (`sw pairtone`, back-to-back bursts at 97% duty, fixed sweeps) scattered 13–31 dB between single sweeps and up to 15 dB between repeats. No pair, including the 180° pairs, rolled off by more than about 10 dB, so a grossly slow 180° switch is unlikely. The fault is more likely in the shape of the transitions into or out of 180°, not in the control lines, whose edges a scope showed to be clean (see [Scope check of the select lines](#scope-check-of-the-select-lines)).

## Scope check of the select lines

The PWM drives all four select-line states correctly, including 180° (both lines high), with clean ~20 ns edges. The 180° packet loss is therefore on the RF side of the SP4T, not in the firmware or the control lines.

Setup: Hantek DSO2D15 over USB (USBTMC from WSL via pyvisa-py), two new ×10 probes compensated on the scope's 1 kHz 5 V reference (overshoot 16–18% before, 1.6% after; both channels 5.12 V). CH1 = Mod_Sel0 (P0.23), CH2 = Mod_Sel1 (P0.22), tag on the bench supply, debugger attached.

**Edges while switching.** The toggling line in each pair, and both lines in four-load single-sideband:

| Pattern | Toggling line | Rise (ns) | Fall (ns) | Overshoot |
| --- | --- | --- | --- | --- |
| 90° ↔ 180° | Mod_Sel1 | 21.6 | 20.4 | ~1% |
| 270° ↔ 180° | Mod_Sel0 | 19.2 | 18.4 | ~1% |
| Four-load SSB | both, 2.0 MHz, 50% duty, 3.40 V tops | — | — | — |

**Held levels.** Each pair played as a 1 Hz tone (`sw dsbpair`, `sw pairtone 1`, `sw period 0`), so both lines sit still during each 379 µs burst and drop to idle between bursts. A correctly held-high line therefore averages about 2.35–2.40 V, not 3.3 V. GPIO holds (`sw phase`) are the controls.

| Case | Mod_Sel0 avg (V) | Mod_Sel1 avg (V) | Result |
| --- | --- | --- | --- |
| GPIO hold 180° (control) | 3.28 | 3.25 | OK |
| GPIO hold 0° (control) | −0.01 | −0.06 | OK |
| PWM, Mod_Sel0 held high (90° ↔ 180° pair) | 2.40 | −0.06 | OK |
| PWM, Mod_Sel1 held high (270° ↔ 180° pair) | −0.01 | 2.35 | OK in 2 of 3 runs |
| PWM, Mod_Sel1 held high while Mod_Sel0 toggles at 1 MHz | 1.10 (50% of 2.36) | 2.36 | OK: the held line stays high while the other switches |
| PWM, held-low pairs | −0.01 | −0.05 | OK |

The first run of the Mod_Sel1 held-high case read 0 V; two reruns, one with that case first, read 2.35 V, so it is taken as a stale scope readout.

**Scope pitfalls.** An earlier edge-triggered pair capture showed each held-high line at 0.12–0.16 V at the toggling edges (about 0.46–0.49 V average). The static check above disproves this, so it was a measurement artifact. Other quirks found on this scope:

- `:WAVeform:DATA:ALL?` returns the same channel twice, so it cannot compare channels.
- Requesting waveform data with no trigger, or killing a script mid-transfer, hangs the scope until a power cycle.
- `:MEASure:CHANnel<n>:ITEM? <item>` works, but readouts can be stale; take several reads. RDELay and FDELay always return 0.

## Diagonal pairs and the switch tree

Only the two pairs that switch between 0° and an adjacent load decode well. Every pattern with a select line held high, or with both lines switching, loses 8–40× of its packets, including both diagonal pairs. So the fault is not the 180° load itself.

**Switch topology.** The SP4T is built from three Analog Devices HMC190BMS8E SPDTs in a tree. Each is driven by a select line and its inverse from a Nexperia 74AUP2G04-Q100 dual inverter powered at 3.3 V. An earlier version of this section used the pSemi PE42440 truth table, taken from a provisional firmware comment; that part is not on the board, so its truth table, 2 µs switching time and control-voltage limit do not apply. Which select line drives the first-stage SPDT is not yet confirmed.

**Diagonal pairs.** `sw dsbpair 2 0` (0° ↔ 180°) and `sw dsbpair 2 1` (90° ↔ 270°) toggle both lines together (commit `bae2b39` on `pwm_ssb_test`). They separate the two explanations the adjacent pairs left open: a bad 180° load, or bad switching between two loads that are not 0°. Over the air, PWM Grouped DSB, 1 ms period, 99 bpm payload, sniffer counts from t = 10–50 s:

| Pair | Codes (Sel1:Sel0) | Packets (run 1 / run 2) | Bad CRC | ±2.4 MHz power (dBm) |
| --- | --- | --- | --- | --- |
| 0° ↔ 270° | 00 ↔ 10 | 1436 | 7.2% | −51.8 / −51.6 |
| 0° ↔ 90° | 00 ↔ 01 | 1205 / 1052 | 5.6–5.9% | −56.5 to −51.9 |
| Diagonal 90° ↔ 270° | 01 ↔ 10 | 116 / 123 | 0–1.7% | −51.7 to −49.5 |
| 90° ↔ 180° | 01 ↔ 11 | 101 | 2% | −50.6 / −49.6 |
| Diagonal 0° ↔ 180° | 00 ↔ 11 | 38 / 39 | 8–13% | −49.5 to −47.4 |

Neither explanation holds: 90° ↔ 270° never uses 180° and is still 10× down, and 0° ↔ 180° includes RF1 and is the worst. In the two good pairs one select line stays low the whole time; every bad pattern, including four-load SSB, has a line held high or both lines switching. The bad pairs put 2–6 dB more energy into the sidebands yet decode worse, so the switch changes state strongly but the sideband is not clean FSK.

Still to check: the HMC190B's behaviour when its two control inputs are briefly equal, and the 74AUP2G04's delay at 3.3 V, which sets how long that overlap lasts on each switch. Neither datasheet could be retrieved yet.

## Drive strength, spectrum, envelope and phase

None of four follow-up tests finds a fault in the bad pairs' signal on time scales slower than about 4 µs. The only difference is a slow phase drift within each burst, twice as large in the bad pairs but far too small to stop a BLE receiver.

**Drive strength.** `sw drive std|high` switches the select lines between the nRF52840's standard (S0S1) and high (H0H1) drive (commit `9277940` on `pwm_ssb_test`). Standard is the lowest setting available. Over the air, same setup as the diagonal pairs:

| Pair | Standard drive (run 1 / repeat) | High drive | Bad CRC |
| --- | --- | --- | --- |
| 0° ↔ 90° (good) | 555 / 665 | 547 | 8–10% |
| 90° ↔ 180° (bad) | 77 | 58 | 2–5% |
| Diagonal 0° ↔ 180° (worst) | 18 / 22 | 20 | 5–15% |

Drive strength changes nothing, so edge currents coupling through the weak grounding near the switch are an unlikely cause. All counts were about half those of earlier sessions, for every pair alike.

**Spectrum of a 2 MHz square wave.** Each pair played `sw pairtone 2000000` (`sw period 0`), 10 kHz RBW, 8 s max hold. Harmonics are relative to the 2 MHz tone:

| Pair | Tone at +2 MHz (dBm) | 2nd harmonic (dBc) | 3rd harmonic (dBc) | Floor (dBm) |
| --- | --- | --- | --- | --- |
| 0° ↔ 90° good (run 1 / repeat) | −55.9 / −55.2 | −28.6 / −29.2 | −11.1 / −11.8 | −68.4 / −68.2 |
| 0° ↔ 270° good | −57.0 | −33.1 | −10.9 | −68.4 |
| 270° ↔ 180° bad | −53.7 | −28.1 | −10.4 | −67.3 |
| 90° ↔ 180° bad | −54.0 | −28.5 | −11.1 | −67.7 |
| Diagonal 90° ↔ 270° bad | −54.3 | −26.7 | −10.1 | −67.5 |
| Diagonal 0° ↔ 180° worst | −51.8 | −26.3 | −11.0 | −67.7 |

Every pair switches as a clean square wave (an ideal one gives −9.5 dBc at the 3rd harmonic). The 2nd harmonic, which a glitch would raise, differs by only 2–3 dB. A matching spectrum of the real BLE packets was not usable, because GFSK spreads into one ~1 MHz hump rather than two tones.

**Burst envelope.** Spike's zero-span mode (`:FETCH:ZS? 1`, IQ at the carrier + 2 MHz, 250 kHz IF bandwidth, 486 kS/s) recorded 30–40 bursts per pair. Every pair rises in 30–50 µs, holds a flat level for about 390 µs with no droop, and ends cleanly; the bad 180° pairs are as clean as the best good pair. A ±5 dB beating appeared on one good and one bad pair, so it comes from the analyzer. Between bursts the analyzer still reads about −52 dBm in this channel, which limits on/off contrast to 5–10 dB.

**Phase.** From the same IQ, each burst's phase was fitted to a straight line over its flat part. Signal-to-noise was 35–39 dB for every pair:

| Pair | Phase wander, rms (run 1 / run 2) | Largest phase step | Frequency drift across the burst |
| --- | --- | --- | --- |
| 0° ↔ 90° good (repeat 15.9°) | 15.1 / 15.7° | 35–36° | 163–192 Hz |
| 0° ↔ 270° good | 13.4 / 12.5° | 28–33° | 181–190 Hz |
| 270° ↔ 180° bad | 28.0 / 27.1° | 51–52° | 366–394 Hz |
| 90° ↔ 180° bad | 28.9 / 29.1° | 49–50° | 539–544 Hz |
| Diagonal 90° ↔ 270° bad | 29.3° | 50.7° | 393 Hz |
| Diagonal 0° ↔ 180° worst | 25.0° | 57.8° | 258 Hz |

This is the first measure that splits all six pairs correctly: bad pairs wander about twice as much. The spectrum of the phase residual has the same shape for good and bad pairs, with no line at the burst rate or any other frequency, so the difference is slow drift within the burst. Run 1's 0° ↔ 90° phase spectrum sat about 25 dB below every other trace, including its own repeat, and was left out; run 1's diagonals were lost when the carrier dropped mid-run.

A BLE receiver tolerates drift a hundred times larger, so this drift does not explain the packet loss on its own. The bad pairs fail mostly by not being detected (their CRC error rate is lower, 0–5% against 6–10%), which points at preamble and access-address sync, a time scale of 1 µs that the analyzer cannot resolve.

Next: measure each held code's reflection at 2.4236 GHz through the switch tree with a VNA, and look at the switching on a sub-microsecond time scale.

## Idle code between bursts

The pairs fail because the switch tree changes state just before the packet, not because of any load. Whenever the select lines idle on a different code from the pair's first code, the pair fails; idling on the pair's own first code lifts every former bad pair to full rate.

Between bursts the SPDT routes the antenna to the rectifier and the GPIO holds the select lines on an idle code, which the PWM pattern also pads with and ends on. Until now that code was always 00. Each burst then connects the antenna (5 µs settle), plays a 1 µs lead-in on the pair's first code, and starts the packet. For pairs whose first code is not 00, the switch tree changed state only 1 µs before the preamble. `sw idle 0..3` sets a fixed idle code and `sw idle base` uses each pattern's first code (commit `391b6fa` on `pwm_ssb_test`). Over the air, PWM Grouped DSB, 1 ms period, carrier −47 to −51 dBm throughout:

| Pair | First code | Idle 00 (start / end of session) | Idle = first code | Idle 11 |
| --- | --- | --- | --- | --- |
| 0° ↔ 90° | 00 | 976 / 866 | 1,078 (8.1% bad CRC) | 0 |
| 0° ↔ 270° | 00 | about 1,400 (earlier) | — | 0 |
| 90° ↔ 180° | 01 | 103 / 116 | 1,507 (2.2%) | 7 |
| 270° ↔ 180° | 10 | 15 | 1,676 (2.4%) | 8 |
| Diagonal 90° ↔ 270° | 01 | 102 | 1,315 (4.3%) | — |

Idle 11 confirms it from the other side: it breaks the two pairs that were good, down to 0 packets. So the switch tree takes far longer than 1 µs to settle after a change from a state it has held for about 1 ms, which corrupts the preamble and explains why the bad pairs failed mostly by not being detected. The slow phase drift in the bad pairs is likely the tail of the same settling. One possible mechanism is the HMC190B's DC-blocked RF ports recharging after a state change; this is unconfirmed until its datasheet is checked.

The earlier rule that patterns with a select line held high fail was a coincidence: those were exactly the pairs whose first code was not 00. `sw idle base` is now the default.

## Lead-in sweep: settling time

The switch tree settles in 5–20 µs. With the idle code forced to 00, 90° ↔ 180° fails at 1 and 5 µs of lead-in and recovers fully from 20 µs.

`sw leadin <us>` sets how long a DSB pair holds its first code before the first bit (1–400 µs; commit `0303f9d` on `pwm_ssb_test`, which also makes `sw idle base` the default). Same over-the-air setup, carrier −49 to −53 dBm:

| Run | Pair, idle code | Lead-in (µs) | Packets | Bad CRC |
| --- | --- | --- | --- | --- |
| L1 | 90° ↔ 180°, idle 00 | 1 | 89 | 3.4% |
| L2 | same | 5 | 87 | 3.4% |
| L3 | same | 20 | 1,182 | 4.0% |
| L4 | same | 50 | 1,166 | 3.6% |
| L5 | same | 100 | 1,281 | 2.8% |
| L6 | same | 200 | 1,554 | 2.4% |
| L7 | same | 400 | 1,388 | 1.9% |
| L8 (repeat of L1) | same | 1 | 103 | 1.9% |
| K1 (control) | 90° ↔ 180°, idle = first code | 1 | 1,179 | 4.2% |
| K2 | Diagonal 0° ↔ 180°, idle = first code | 1 | 38 | 13.2% |
| K3 | Four-load SSB, idle = first code | (fixed 1) | 23 | 26.1% |

At 20 µs and beyond the pair matches the idle-matched control, so a 20 µs lead-in is an alternative fix that also covers a change of idle code. The ±2.4 MHz band powers drop as the lead-in grows only because more of each burst is unmodulated.

Two patterns are still bad with no change of state before the burst: the 0° ↔ 180° diagonal (38 packets, as before) and four-load SSB (23). Both start on 00, the idle code, so settling from the idle state does not explain them. Four-load SSB moves into states it has not held for about 1 ms within the first microseconds of the packet, so a pre-roll (rotating for 20 µs or more before the preamble) is the next test for it.

## Pre-roll: single-sideband works

A pre-roll of 8 µs before the packet lifts four-load single-sideband from 12 to about 1,000 packets per 40 s, with 2–4% bad CRC. The 0° ↔ 180° diagonal needs more: 772 packets at 20 µs and 1,338 at 64 µs.

`sw preroll <bits>` (0–64, 1 µs each; commit `99919a0` on `pwm_ssb_test`) sends alternating bits before the packet that continue the preamble's 0/1 alternation into it, so the switch is already rotating through every state the packet uses when the preamble starts. It applies to the Grouped SSB and DSB-pair builders; a lead-in only holds one code still, which cannot help a pattern that already starts on the idle code. Over the air, idle = first code, 1 ms period, carrier −49 to −58 dBm:

| Run | Pattern | Pre-roll (µs) | Packets | Bad CRC | +2.4 / −2.4 MHz (dBm) |
| --- | --- | --- | --- | --- | --- |
| P1 | Four-load SSB | 0 | 12 | 0% | −46.9 / −62.9 |
| P2 | Four-load SSB | 8 | 996 | 1.9% | −47.6 / −60.7 |
| P3 | Four-load SSB | 20 | 1,017 | 3.3% | −48.9 / −62.1 |
| P4 | Four-load SSB | 40 | 817 | 4.4% | −55.6 / −65.4 |
| P5 | Four-load SSB | 64 | 806 | 3.6% | −64.8 / −68.7 |
| P6 (repeat of P1) | Four-load SSB | 0 | 14 | 7.1% | −52.0 / −64.6 |
| Q1 | Diagonal 0° ↔ 180° | 0 | 24 | 0% | −56.1 / −53.8 |
| Q2 | Diagonal 0° ↔ 180° | 20 | 772 | 5.7% | −57.9 / −56.4 |
| Q3 | Diagonal 0° ↔ 180° | 64 | 1,338 | 3.4% | −66.2 / −67.5 |
| R1 (control) | 0° ↔ 90° | 0 | 850 | 4.8% | −54.6 / −54.6 |
| R2 (control) | 0° ↔ 90° | 64 | 733 | 3.8% | −58.8 / −66.6 |

Single-sideband now decodes as well as the double-sideband pairs, and the pre-roll does not hurt the good pair (850 → 733 is within the ~2× run-to-run spread). The image suppression was 13–16 dB at 0–20 µs, in line with the earlier 14–17 dB. The Spike band powers fell for every 64 µs run, including the DSB control, for reasons not yet understood, so the suppression figures at 40–64 µs are not reliable.

So both remaining failures had the same cause as the adjacent pairs: within the first microseconds of the packet the switch tree entered states it had not held for about 1 ms, and each needs 5–20 µs to settle. The diagonal, which flips both lines together on every transition, needs the longest. A 20 µs pre-roll covers single-sideband with margin and costs about 5% more switching per burst.

**Confirmed as the boot default.** A 20 µs pre-roll is now the firmware default (commit `a28bebc` on `pwm_ssb_test`). After flashing, the tag was left exactly as it booted (four-load SSB, 72 bpm payload, 1 ms period, idle = first code), with no commands sent beyond reading its settings:

| Run | Packets in 40 s | Bad CRC | RSSI (dBm) | +2.4 / −2.4 MHz (dBm) | Image suppression |
| --- | --- | --- | --- | --- | --- |
| V1 | 806 | 3.7% | −38.9 | −53.0 / −65.6 | 12.6 dB |
| V2 | 853 | 3.5% | −38.7 | −52.5 / −65.4 | 12.9 dB |

Every good packet carried the boot payload, and RESETREAS stayed clear after both runs. Single-sideband now works from power-up at about 70× its rate without the pre-roll, with the strongest RSSI of any pattern.

## Raw-bit receiver

A raw receiver confirms the pre-roll fix bit by bit. With an 8 or 20 µs pre-roll it syncs on at least 95% of the tag's single-sideband packets and 99.4–99.7% of those have every bit right; without the pre-roll it syncs on 0.5% of them.

**Setup.** The nRF Sniffer dongle (nRF52840) was reflashed over its USB bootloader with `raw_rx` (branch `raw_rx`, commits `e696a72` and `e16fc2e`). Its RADIO runs BLE 1M on channel 38 and syncs on the advertising access address 0x8E89BED6 with CRC checking and de-whitening off and a fixed 42-byte length, so every sync returns the raw on-air bits that follow. Each sync is printed over USB serial with its RSSI and a timestamp. On the host, `ref.c` builds the tag's exact on-air bytes with the tag's own `ble_adv.c`, and `rx_an.py` compares the 224 bits after the access address (PDU header, AdvA, AdvData, CRC) and reports exact packets and the bit error rate by position. Syncs whose AdvA is wrong in 8 or more bits come from other devices on channel 38 and are set aside; a check against bit-shifted copies of the tag's packet found no shifted tag packets among them. The sniffer firmware can be restored the same way (`sniffer_nrf52840dongle_nrf52840_5.0.0.zip`).

**Pre-roll 0 vs 20 µs.** Four-load SSB, 72 bpm, 1 ms period, 20 s per run. The tag sends a packet every 2.75 ms, about 7,270 per run:

| Pre-roll | Tag packets synced | Sync rate | All 224 bits right | Bit error rate, first → last 16 bits |
| --- | --- | --- | --- | --- |
| 20 µs (boot default) | 7,048 | ≥ 95% | 99.6% | 0.00% → 0.12% |
| 20 µs (repeat) | 7,036 | ≥ 95% | 99.7% | 0.00% → 0.13% |
| 8 µs | 6,999 | ≥ 95% | 99.4% | 0.01% → 0.09% |
| 0 | 34 | 0.5% | 79% | 1.5% in bits 0–15, then 0% |
| 0 (repeat) | 34 | 0.5% | 77% | 2.0% in bits 0–15, then 0% |

The sync rate is a lower bound: the gaps in the timestamps suggest the receiver misses a tag packet when another device's packet arrives just before it.

Without the pre-roll, the failure is at sync: 99.5% of packets never pass the preamble and access address, and those that do still have errors right after it (PDU header bit 11 is wrong in 21% of them), then none. That is the settling transient caught at the start of the packet. With the pre-roll the small residual error rate rises steadily from the header to the CRC, mostly as whole packets with 10 or more errors rather than scattered bits, which points at something slow later in the packet, possibly the same slow phase drift seen on the analyzer.

The sniffer had been reporting only about 20 of the tag's roughly 365 packets per second, so every sniffer count in this report understates the true packet rate by more than 10×. The comparisons between patterns still hold, because every pattern was counted the same way.

## Antenna layout and post-roll

A first range sweep was abandoned: the antennas and the carrier position changed between points, and at most of them the tag was not backscattering at all. With a Molex antenna on the tag and a Taoglas on the signal generator, 3 inches apart, the link works again, and a 4-bit post-roll removes the last remaining position-specific error: a 2.5–5% error rate on the packet's last bit.

**Range attempts.** Raw receiver, boot-default single-sideband, 30 s per point (about 10,900 packets sent):

| Setup | Tag packets synced | All 224 bits right | RSSI (dBm) |
| --- | --- | --- | --- |
| ~5 in, original antennas and layout (earlier) | ≥ 95% | 99.6% | −40 |
| Receiver at 3 ft | 9 (0.08%) | 9 of 9 | −42 |
| Receiver at 2 ft, then 2 ft with the generator moved away, then 1 ft | 0 | — | — |
| 9 in, swapped antenna | 82% | 40% | −76 |
| 7 in, new antennas, then the generator moved to the middle, then the receiver next to the tag | 0 | — | — |
| 3 in, Molex on the tag, Taoglas on the generator | 92% | 97.8% | −64 |

At the zero points Spike also saw no tag sideband, and a continuous 2 MHz tone came back 30–35 dB below its earlier level, so the tag was getting too little carrier or its antenna path was not connected, not out of range. At 9 inches the errors were spread evenly through the packet (1.1% bit error rate), the signature of a noise-limited link rather than of settling. The −40 dBm RSSI at the original layout included a lot of carrier leaking into the channel. A real range curve needs the carrier antenna fixed relative to the tag while only the receiver moves.

**Post-roll.** In the 3-inch setup the residual errors climbed toward the end of the packet, and the last bit (CRC bit 223) was wrong 10–20× as often as its neighbours. Right after the last bit the rotation returned to 0° at the centre frequency, which spoiled the receiver's decision on that bit. `sw postroll <bits>` (0–16, commit `33c5107` on `pwm_ssb_test`) sends alternating bits after the packet, starting opposite to its last bit, before the return. Raw receiver, 20 µs pre-roll, 30 s per run:

| Post-roll | Synced | All bits right | Last bit wrong | Bits 220–222 wrong |
| --- | --- | --- | --- | --- |
| 0 | 97.0% | 95.3% | 2.52% | 0.20–0.22% |
| 0 (repeat) | 96.6% | 90.9% | 5.01% | 0.24–0.41% |
| 2 bits | 96.5% | 93.6% | 0.26% | 0.23–0.28% |
| 4 bits | 93.9% | 88.9% | 0.28% | 0.16–0.33% |
| 4 bits (repeat) | 91.0% | 97.3% | 0.34% | 0.33–0.40% |
| 8 bits | 94.6% | 95.6% | 0.32% | 0.17–0.24% |

Any post-roll of 2 bits or more brings the last bit down to its neighbours' error rate. The overall bit-exact rate varies too much between runs at this signal level (88.9% and 97.3% for the same 4-bit setting) to rank the settings; the remaining loss is random noise across the packet. A 4-bit post-roll is now the boot default (commit `a0401b9`), adding 4 µs to a burst of about 290 µs.

## Power measurements (PPK2)

Running four-load single-sideband at a 1 ms period, the tag drew about 1.43 mA (4.7 mW at 3.3 V), but these numbers may be incomplete because a second supply was probably also feeding the board.

The Nordic PPK2 powered the tag in source-meter mode at 3.3 V, scripted with `ppk2-api` (10 s at 100 kS/s per measurement).

| Measurement | First | After resolder |
| --- | --- | --- |
| Average current | 1.423 mA | 1.440 mA |
| Average power | 4.70 mW | 4.75 mW |
| Packet cycle | 1.374 ms | 1.374 ms |
| During each burst | ~330 µs at ~3.0 mA | spread wider, ~2.4 mA |
| Lowest point between bursts | 0.52 mA | 0.23 mA |
| Peak | 13.8 mA | 16.8 mA |

The burst current fits the CPU busy-waiting at 64 MHz in `pwm_pattern_send()`, and the floor fits the HFXO being held on permanently; sleeping during the burst, releasing the HFXO and a real advertising interval (20–100 ms) should cut the average substantially. Those are inferences, not yet measured.

**Caveats.** On PPK2 power the debugger never connected: the chip answered only at 4 kHz SWD ("Failed to power up DAP"), unchanged by an added ground wire or a power cycle. With the PPK2 output switched off the J-Link still read 3.3 V, so something else was also powering the tag rail or debug connector. Back on the bench supply the debugger connected normally. The PPK2 figures should be repeated with the PPK2 as the only supply, ideally with the debugger disconnected.

## Open issues and next steps

Double-sideband works for demos and data collection; single-sideband now works too, with an 8–20 µs pre-roll.

| Issue | Status | Suggested next step |
| --- | --- | --- |
| Switch tree settles slowly after a state change | Pairs using it lose 5–150× of packets; clean when held; resolder did not fix it; switching-speed test inconclusive over the air; scope confirms the select lines drive 180° correctly with ~20 ns edges; diagonal pairs 0°↔180° (38 packets) and 90°↔270° (~120) are also bad, so it is not the 180° load; drive strength, spectrum, envelope and slow phase show no fault beyond a 2× slow phase drift; idling on each pair's first code (sw idle base, now the default) fixes the non-00 pairs; a pre-roll of 8–20 µs fixes four-load SSB and 20–64 µs fixes the 0°↔180° diagonal | Find the settling mechanism (HMC190B datasheet); if needed, scope the SP4T RF port or a detector on transitions into 180° (`sw dsbpair 1 1`, `sw pairtone 300000`) vs a good pair |
| Single-sideband over the air | Works: about 1,000 packets per 40 s with an 8–20 µs pre-roll, 2–4% bad CRC, 13–16 dB image suppression | Boot default since a28bebc, confirmed on the sniffer (806–853 packets per 40 s); measure image suppression conducted |
| Residual 3–8% bad CRC on double-sideband | Not signal strength, not timing resolution | Repeat at a quiet time or in a shielded box |
| 32 MHz QSPI failure on the tag PCB | Unexplained; no longer blocking since QSPI is not used for packets | Scope if 32 MHz is ever needed |
| PPK2 power figures | 1.43 mA average, but a second supply was probably present and the debugger could not connect | Repeat with the PPK2 as the only supply and the debugger disconnected |
| Power optimisation | CPU busy-waits during bursts; HFXO always on; 1 ms packet period | Sleep during bursts, release the HFXO, use a 20–100 ms advertising interval |
| Carrier dropouts | The sig gen output was lost several times during testing | Check for an RF-output timeout or loose connector |
| Debugger dropouts | Recur after the bench is handled | Secure the debug cable and grounds |
| Board definition | Firmware is still built for the DK board definition | Give the tag PCB its own board definition |

## Appendix: commands, branches and commits

The SPIM3 work is on `load_cycle_rotation` and `spim_dsb_test` (both on GitHub); the PWM work is on the branch `pwm_ssb_test`, built on Julia's `testing_pwm_arch`, which is unchanged. The board currently runs `pwm_ssb_test`, booting into PWM four-load single-sideband at 72 bpm with a 20 µs pre-roll, a 4-bit post-roll and idle on each pattern's first code (commit a0401b9), with a 1 ms period.

The raw-bit receiver for the nRF52840 dongle and its host tools (`ref.c`, `rx_read.py`, `rx_an.py`) are in `raw_rx/` on the branch `raw_rx`, with a README for building, flashing and restoring the sniffer.

| Shell command | Branch | Purpose |
| --- | --- | --- |
| `sw cycle [s]` | both | Hold each SP4T load in turn |
| `sw tone [hz] [up\|down]` | `spim_dsb_test` | Unmodulated four-load SSB tone (QSPI) |
| `sw adv [bpm]` | both | Four-load packet (QSPI on `spim_dsb_test`, PWM on `pwm_ssb_test`) |
| `sw period [ms]` | both | Gap between bursts; 0 = back-to-back |
| `sw order c0 c90 c180 c270` | `spim_dsb_test` | SP4T code order of the rotation |
| `sw sck [1-16]` | `spim_dsb_test` | QSPI clock divider |
| `sw burstus` | both | Time one burst with the DWT cycle counter |
| `sw dsbadv [bpm]`, `sw dsbtone [hz]`, `sw dsbrate [16\|32]` | `spim_dsb_test` | SPIM3 double-sideband packet, tone and bit rate |
| `sw pwmmode [grp\|dsb\|wave]` | `pwm_ssb_test` | PWM build: Grouped SSB, Grouped DSB or WaveForm |
| `sw dsbpair <line> <other>` | `pwm_ssb_test` | Which adjacent load pair the PWM DSB uses |
| `sw pairtone <hz>` | `pwm_ssb_test` | Square wave on the selected pair |
| `sw pwmdiag`, `sw pwmtop`, `sw pwmgrp` | `pwm_ssb_test` | PWM event timing and period-count diagnostics |
| `sw phase <deg>`, `sw code <0-3>` | both | Hold one load |

| Commit | Branch | Change |
| --- | --- | --- |
| `944c1bb` | `pwm_ssb_test` | `sw pairtone`, back-to-back bursts |
| `b18cb82` | `pwm_ssb_test` | DSB load-pair selection, pair test results |
| `3ad02b0` | `pwm_ssb_test` | PWM Grouped double-sideband mode |
| `5c44ccd` | `pwm_ssb_test` | `sw period`, 1 ms boot period |
| `bf08d7d` | `pwm_ssb_test` | Grouped-decoder single-sideband builder |
| `1b6706e`, `2817aff` | `pwm_ssb_test` | Grouped and WaveForm period diagnostics |
| `2112220` | `pwm_ssb_test` | HFXO boot fix |
| `190a961` | `pwm_ssb_test` | Mod_Sel pin fix, burst timing, boot into adv, UART0 off |
| `5409138` | `testing_pwm_arch` | Julia's PWM WaveForm architecture |
| `e4860b7` | `spim_dsb_test` | Runtime SPIM3 rate, 16 vs 32 MHz results |
| `a238bc1` | `spim_dsb_test` | SPIM3 double-sideband path |
| `5456aea` | `spim_dsb_test` | 16 MHz QSPI tables, bench tools, UART0 off |
| `d0435be` | both SPIM3 branches | Load cycling, SSB tone; select-line bit-order fix |

The RTT input buffer holds 16 bytes, so long commands must be typed slowly or sent in pieces (`CONFIG_SEGGER_RTT_BUFFER_SIZE_DOWN`).

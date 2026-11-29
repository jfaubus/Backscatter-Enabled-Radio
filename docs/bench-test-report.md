# Backscatter BLE Tag — Bench Test Report

2026-11-29 · Julia Faubus

## Summary

The tag's BLE advertising packet now decodes over the air: 899 of 961 packets (93.5%) received with good CRC at about −39 dBm, decoding as name CAPSTO, Heart Rate service data 00 48 (72 bpm). It works on branch `spim_dsb_test`, which sends the packet through SPIM3 on one select line (double sideband) instead of QSPI.

Three findings got it there:

- **QSPI cannot send a whole packet.** It splits every write into 256-byte page programs with ~25 µs gaps, so a 265 µs packet went out as nine 32 µs fragments and receivers never synced.
- **The tag PCB's switch path fails at 32 MHz QSPI clock.** Modulation collapsed ~50 dB at 32 MHz and was clean at 16 MHz and below; the cause on the board is still unknown.
- **The modulator itself is sound.** Select-line bit order, the 0 1 3 2 code order and the rotation direction are confirmed; at 16 MHz the four-load path gives 26–30 dB image suppression.

Residual bad-CRC (3.6–6.5%) is not signal strength or timing resolution; its cause is open.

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

## Open issues and next steps

The link works for demos and data collection. Full single-sideband needs one small hardware addition.

| Issue | Status | Suggested next step |
| --- | --- | --- |
| Single-sideband over the air | QSPI cannot send a full packet; SPIM3 drives only one line | Two-flip-flop Johnson counter (e.g. 74LVC74) clocked by SPIM3 step pulses: it steps 00 → 01 → 11 → 10 and restores the four-load path |
| Residual 3.6–6.5% bad CRC | Not signal strength, not timing resolution | Repeat at a quiet time or in a shielded box (collisions); test the effect of the nearby carrier |
| 32 MHz QSPI failure on the tag PCB | Unexplained; SCK coupling and errata ruled out | Scope Mod_Sel0/1 at the SP4T pins comparing `sw sck 1` and `sw sck 2` |
| Debugger dropouts | Six, each after the bench was handled | Secure the debug cable and the PCB's power leads |
| Mirror copy at 2421.2 MHz | Real emission from the double-sideband path | Acceptable on the bench; address before any compliance testing |
| Board definition | Firmware is built for the DK board definition | Give the tag PCB its own board definition |
| Packet count gap | Tag sends about 780 packets/s; sniffer logs about 16/s | Unverified: sniffer hopping across three channels and its reporting |
| CTRL_SPDT polarity, SP4T port mapping | Still marked provisional in code; order 0 1 3 2 confirmed by measurement | Confirm against the schematic |

## Appendix: commands, branches and commits

All work is on GitHub on `load_cycle_rotation` and `spim_dsb_test`. The board boots straight into the SPIM3 double-sideband packet at 16 MHz with a 1 ms period.

| Shell command | Purpose |
| --- | --- |
| `sw cycle [s]` | Hold each SP4T load in turn |
| `sw tone [hz] [up\|down]` | Unmodulated four-load SSB tone (QSPI) |
| `sw adv [bpm]` | Four-load packet over QSPI (fragmented by page splitting) |
| `sw period [ms]` | Gap between bursts; 0 = back-to-back |
| `sw order c0 c90 c180 c270` | SP4T code order of the rotation |
| `sw sck [1-16]` | QSPI clock divider |
| `sw burstus` | Time one burst (QSPI or SPIM3) with the DWT cycle counter |
| `sw dsbadv [bpm]` | Packet on Mod_Sel0 via SPIM3, gapless |
| `sw dsbtone [hz]` | Mod_Sel0 square wave via SPIM3 |
| `sw dsbrate [16\|32]` | SPIM3 bit rate for the double-sideband path |

| Commit | Branch | Change |
| --- | --- | --- |
| `e4860b7` | `spim_dsb_test` | Runtime SPIM3 rate (`sw dsbrate`), with the 16 vs 32 MHz results |
| `a238bc1` | `spim_dsb_test` | SPIM3 double-sideband path, boot into it |
| `5456aea` | `spim_dsb_test` | 16 MHz QSPI tables, boot into adv, order/sck/period/burstus, UART0 off |
| `d0435be` | both | Load cycling and SSB tone modes; select-line bit-order fix |

The RTT input buffer holds 16 bytes, so long commands must be typed slowly or sent in pieces (`CONFIG_SEGGER_RTT_BUFFER_SIZE_DOWN`).

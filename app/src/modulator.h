/*
 * Frequency plan and SP4T switch codes for SSB backscatter, shared by the
 * PWM modulator (pwm_modulator.c) and the static switch control.
 *
 * The tag cannot make RF; it can only pick which of four reflect loads
 * (0, 90, 180, 270 degrees) the antenna sees. Stepping 0 -> 90 -> 180 -> 270
 * -> 0 rotates the phase of the reflected carrier, which shifts it up in
 * frequency by however fast the rotation goes. BLE's GFSK is then just
 * "rotate a bit faster" for a 1 and "a bit slower" for a 0:
 *
 *   bit 1: 2.400 + 0.250 = 2.650 MHz
 *   bit 0: 2.400 - 0.250 = 2.150 MHz
 *
 * With the receiver on channel 38 (2426 MHz) the carrier has to sit at
 * 2423.6 MHz.
 *
 * This file has no Zephyr dependencies so it can be compiled and tested on a
 * host as-is.
 */

#ifndef MODULATOR_H_
#define MODULATOR_H_

/** Frequency shift of the reflected signal and BLE's GFSK deviation. */
#define MOD_SHIFT_HZ 2400000U
#define MOD_DEVIATION_HZ 250000U

/*
 * SP4T control codes (Mod_Sel1:Mod_Sel0), in rotation order. Gray-code
 * order means every step -- including 270 -> 0 -- changes exactly one
 * control line, so the switch never passes through a wrong load mid-step.
 *
 * The 0 1 3 2 order is confirmed by measurement on the tag PCB (see
 * docs/bench-test-report.md).
 */
#define MOD_CODE_PHASE_0 0x0U
#define MOD_CODE_PHASE_90 0x1U
#define MOD_CODE_PHASE_180 0x3U
#define MOD_CODE_PHASE_270 0x2U

/*
 * Code held before the first bit and after the last. The rectifier/SP4T
 * choice is made by the SPDT, so this only needs to be a steady load.
 */
#define MOD_CODE_IDLE MOD_CODE_PHASE_0

#endif /* MODULATOR_H_ */

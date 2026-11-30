/*
 * PWM1 as a two-line pattern generator for the SP4T (Mod_Sel0/1).
 *
 * Plays a sequence from pwm_modulator.c once, from RAM by EasyDMA, with no
 * gaps, then hands the pins back to GPIO. Between bursts the pins show
 * whatever GPIO OUT holds, so set that to the idle code first.
 *
 * pwm_pattern_send_grouped() is the transmit path. pwm_pattern_send() plays
 * WaveForm sequences, which are a bench diagnostic only (see
 * pwm_modulator.h).
 *
 * PWM0 is left alone because the DK's devicetree gives it to the LEDs.
 */

#ifndef PWM_PATTERN_H_
#define PWM_PATTERN_H_

#include <stddef.h>

#include "pwm_modulator.h"

/** Request the HFXO so the 16 MHz PWM clock is crystal-accurate. */
int pwm_pattern_init(void);

/**
 * Play @p count WaveForm periods on Mod_Sel0/1 and wait for the end.
 *
 * @return 0 on success, -EINVAL for an empty or too-long sequence
 *         (over 8191 periods), -ETIMEDOUT if the PWM never stopped.
 */
int pwm_pattern_send(const struct pwm_mod_period *seq, size_t count);

/**
 * Play a Grouped-decoder sequence from pwm_modulator_build_grouped() (or a
 * DSB builder): @p periods pairs of half-words at a fixed
 * PWM_MOD_GROUPED_TOP ticks, Mod_Sel0 on channel 0 and Mod_Sel1 on
 * channel 2. Waits for the end (~270 us for the advertising packet).
 */
int pwm_pattern_send_grouped(const uint16_t *vals, size_t periods);

/** Event timing of one burst, in 64 MHz CPU cycles from SEQSTART0. */
struct pwm_diag {
	uint32_t started_cyc;	// SEQSTARTED0
	uint32_t seqend_cyc;	// SEQEND0: last value read from RAM
	uint32_t stopped_cyc;	// STOPPED
	uint32_t periods_at_seqend;	// PWM periods ended by SEQEND0
	uint32_t periods_at_stop;	// PWM periods ended by STOPPED
};

/**
 * Play one burst like pwm_pattern_send(), recording event times and the
 * number of PWM periods played. Bench diagnostic; borrows TIMER2 + PPI ch 18.
 */
int pwm_pattern_diag(const struct pwm_mod_period *seq, size_t count,
		     struct pwm_diag *d);

/**
 * Grouped-decoder version of pwm_pattern_diag(): @p periods pairs of
 * half-words (Mod_Sel0 on channel 0, Mod_Sel1 on channel 2) at a fixed
 * COUNTERTOP of @p top.
 */
int pwm_pattern_diag_grouped(const uint16_t *vals, size_t periods, uint16_t top,
			     struct pwm_diag *d);

#endif /* PWM_PATTERN_H_ */

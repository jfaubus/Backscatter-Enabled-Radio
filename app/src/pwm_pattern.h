/*
 * PWM1 as a two-line pattern generator for the SP4T (Mod_Sel0/1).
 *
 * Plays a sequence from pwm_modulator_build() once, from RAM by EasyDMA,
 * with no gaps, then hands the pins back to GPIO. Between bursts the pins
 * show whatever GPIO OUT holds, so set that to the idle code first.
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
 * Play @p count periods on Mod_Sel0/1 and wait for the end (~380 us for a
 * full advertising packet).
 *
 * @return 0 on success, -EINVAL for an empty or too-long sequence
 *         (over 8191 periods), -ETIMEDOUT if the PWM never stopped.
 */
int pwm_pattern_send(const struct pwm_mod_period *seq, size_t count);

#endif /* PWM_PATTERN_H_ */

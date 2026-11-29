/*
 * RF switch control for bench testing, driven from the Zephyr shell.
 *
 * Two switches sit between the antenna and the rest of the tag:
 *
 *   SPDT  (CTRL_SPDT)          antenna -> rectifier (harvest) or -> SP4T
 *   SP4T  (Mod_Sel1:Mod_Sel0)  which of the 0/90/180/270 degree loads
 *
 * Three modes:
 *
 *   static   Mod_Sel0/1 are plain GPIO outputs holding one load, and the
 *            SPDT is held wherever the last command put it.
 *
 *   cycle    Like static, but main() steps the SP4T to the next load
 *            (0 -> 90 -> 180 -> 270 -> 0) every burst period, with the SPDT
 *            held on the SP4T.
 *
 *   pattern  main() fires the loaded burst every few ms on PWM1, which
 *            owns Mod_Sel0/1 only while a burst plays (see switch_ctrl_burst()): either the scope test pattern
 *            or a real advertising packet. The SPDT goes to the SP4T for
 *            each burst and back to harvest in between, as it will in the
 *            real firmware.
 *
 * Shell commands (type "sw" then Tab for help):
 *
 *   sw harvest                SPDT to the rectifier
 *   sw phase <0|90|180|270>   SPDT to the SP4T and hold one load
 *   sw code <0-3>             same, with a raw Mod_Sel1:Mod_Sel0 code
 *   sw spdt <0|1>             drive CTRL_SPDT to a raw level (polarity check)
 *   sw cycle                  step through all four loads continuously
 *   sw test                   start the modulated test bursts
 *   sw adv [bpm]              start sending a heart-rate advertising packet
 *   sw status                 print the current state
 *
 * The tag starts in harvest at boot.
 */

#ifndef SWITCH_CTRL_H_
#define SWITCH_CTRL_H_

#include <stddef.h>
#include <stdint.h>

/** Take Mod_Sel0/1 as GPIO on the 0 degree load and put the SPDT on harvest. */
int switch_ctrl_init(void);

/** Stop any pattern and put the SPDT on harvest. */
void switch_ctrl_harvest(void);

/**
 * Stop any pattern, hold one SP4T load and route the antenna to it.
 *
 * @param code Mod_Sel1:Mod_Sel0, 0..3 (see MOD_CODE_PHASE_* in modulator.h).
 *
 * @return 0 on success, -EINVAL for a code above 3.
 */
int switch_ctrl_hold(uint8_t code);

/**
 * Stop any pattern and drive CTRL_SPDT to a raw level.
 *
 * @return 0 on success, -EINVAL for a level other than 0 or 1.
 */
int switch_ctrl_spdt_level(uint32_t level);

/**
 * Stop any pattern, route the antenna to the SP4T and start stepping through
 * the four loads, one step per switch_ctrl_burst() call.
 *
 * @return 0.
 */
int switch_ctrl_cycle_start(void);

/**
 * Modulate a bitstream into the PWM burst buffer and enter pattern mode.
 * Replaces whatever burst was loaded before.
 *
 * @param bits  Packed bitstream, LSB first (see pwm_modulator_build()).
 * @param nbits Number of bits.
 *
 * @return Burst length in PWM periods, or a negative errno from
 *         pwm_modulator_build(). On failure the tag is left in harvest.
 */
int switch_ctrl_pattern_start(const uint8_t *bits, size_t nbits);

/**
 * Fire the loaded burst once if pattern mode is active, with the SPDT on the
 * SP4T only for the duration of the burst. In cycle mode, step to the next
 * load instead.
 *
 * @return 0 if a burst was sent or the load stepped, -EAGAIN when in static
 *         mode (nothing to do), otherwise whatever pwm_pattern_send()
 *         returned.
 */
int switch_ctrl_burst(void);

/**
 * Build the heart-rate advertising packet (channel 38, same as "sw adv") and
 * start sending it.
 *
 * @return Number of PWM periods, or a negative errno (tag left in harvest).
 */
int switch_ctrl_adv_start(uint8_t bpm);

/** Gap between bursts in pattern mode, in ms. */
#define SWITCH_CTRL_PERIOD_DEFAULT_MS 10U
/* 0 = back-to-back bursts (~30 us gap so the shell still runs). */
#define SWITCH_CTRL_PERIOD_MIN_MS 0U
#define SWITCH_CTRL_PERIOD_MAX_MS 1000U

/** Set the gap main() leaves between bursts. @return 0 or -EINVAL. */
int switch_ctrl_set_period_ms(uint32_t period_ms);

/** Current gap between bursts in ms. */
uint32_t switch_ctrl_period_ms(void);

#endif /* SWITCH_CTRL_H_ */

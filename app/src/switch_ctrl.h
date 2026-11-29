/*
 * RF switch control for bench testing, driven from the Zephyr shell.
 *
 * Two switches sit between the antenna and the rest of the tag:
 *
 *   SPDT  (CTRL_SPDT)          antenna -> rectifier (harvest) or -> SP4T
 *   SP4T  (Mod_Sel1:Mod_Sel0)  which of the 0/90/180/270 degree loads
 *
 * Two modes:
 *
 *   static   Mod_Sel0/1 are plain GPIO outputs holding one load, and the
 *            SPDT is held wherever the last command put it. QSPI is shut
 *            down, because it does not hold its pins between bursts.
 *
 *   pattern  QSPI owns Mod_Sel0/1 and main() fires the loaded burst every
 *            few ms (see switch_ctrl_burst()): either the scope test pattern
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
 *   sw test                   start the modulated test bursts
 *   sw adv [bpm]              start sending a heart-rate advertising packet
 *   sw tone [hz] [up|down]    unmodulated SSB shift: constant-rate rotation,
 *                             carrier +hz (up, default) or -hz (down);
 *                             default 2.4 MHz
 *   sw period [ms]            show or set the gap between bursts (0..1000;
 *                             0 = back-to-back)
 *   sw cycle [seconds]      rotate 0 -> 90 -> 180 -> 270 deg, holding each
 *                             load for [seconds] (default 30); any other sw
 *                             command stops it
 *   sw order [c0 c90 c180 c270]  show or set the SP4T code used for each
 *                             rotation state (default 0 1 3 2); rebuilds
 *                             on the next sw tone / sw adv
 *   sw sck [1-16]             show or set the QSPI SCK divider (32 MHz/div);
 *                             tone/packet frequencies scale by 1/div
 *   sw dsbadv [bpm]           adv packet on Mod_Sel0 only, via SPIM3 (no
 *                             page gaps); double sideband, 0/90 deg loads
 *   sw dsbtone [hz]           Mod_Sel0 square wave via SPIM3
 *   sw dsbrate [16|32]        show or set the DSB SPIM3 bit rate (MHz)
 *   sw status                 print the current state
 *
 * main() starts a lower-sideband tone at boot (see BOOT_TONE_HZ in main.c).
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

/** Default time on each load for switch_ctrl_cycle_start(). */
#define SWITCH_CTRL_CYCLE_DEFAULT_S 30U

/**
 * Stop any pattern and rotate through the four SP4T loads (0, 90, 180,
 * 270 deg), holding each for period_s with the antenna routed to the SP4T.
 * Starts on the 0 degree load immediately and repeats until another
 * switch_ctrl_* mode change.
 *
 * The antenna stays off the rectifier the whole time, so a tag running only
 * on harvested power will not last through it.
 *
 * @return 0 on success, -EINVAL for a period of 0.
 */
int switch_ctrl_cycle_start(uint32_t period_s);

/**
 * Stop any pattern and drive CTRL_SPDT to a raw level.
 *
 * @return 0 on success, -EINVAL for a level other than 0 or 1.
 */
int switch_ctrl_spdt_level(uint32_t level);

/**
 * Modulate a bitstream into the burst buffer, hand Mod_Sel0/1 to QSPI and
 * enter pattern mode. Replaces whatever burst was loaded before.
 *
 * @param bits  Packed bitstream, LSB first (see modulator_build()).
 * @param nbits Number of bits.
 *
 * @return Burst length in bytes, or a negative errno from modulator_build()
 *         or qspi_pattern_init(). On failure the tag is left in harvest.
 */
int switch_ctrl_pattern_start(const uint8_t *bits, size_t nbits);

/**
 * Build a constant-rate SSB rotation (see modulator_build_tone()) as long as
 * one burst allows, hand Mod_Sel0/1 to QSPI and enter pattern mode.
 *
 * @param shift_hz Signed shift: positive moves the carrier up, negative down.
 *
 * @return Burst length in bytes, or a negative errno. On failure the tag is
 *         left in harvest.
 */
int switch_ctrl_tone_start(int32_t shift_hz);

/**
 * Build the heart-rate advertising packet (channel 38, same address and data
 * as "sw adv") and start sending it in pattern mode.
 *
 * @return Burst length in bytes, or a negative errno. On failure the tag is
 *         left in harvest.
 */
int switch_ctrl_adv_start(uint8_t bpm);

/**
 * Send the adv packet on Mod_Sel0 alone via SPIM3, which (unlike QSPI) streams
 * the whole packet without gaps. Mod_Sel1 is held low, so the switch toggles
 * between the 0 and 90 deg loads: copies at carrier +/- 2.4 MHz.
 *
 * @return Burst length in bytes, or a negative errno (tag left in harvest).
 */
int switch_ctrl_dsb_adv_start(uint8_t bpm);

/** Single-line square wave at @p hz via SPIM3 (see switch_ctrl_dsb_adv_start()). */
int switch_ctrl_dsb_tone_start(uint32_t hz);

/** Gap between bursts in pattern mode. */
#define SWITCH_CTRL_PERIOD_DEFAULT_MS 10U
/*
 * 0 = back-to-back bursts (~30 us gap so the shell still runs): a near-
 * continuous tone for spectrum measurements.
 */
#define SWITCH_CTRL_PERIOD_MIN_MS 0U
#define SWITCH_CTRL_PERIOD_MAX_MS 1000U

/**
 * Set the gap main() leaves between bursts.
 *
 * @return 0 on success, -EINVAL outside
 *         SWITCH_CTRL_PERIOD_MIN_MS..SWITCH_CTRL_PERIOD_MAX_MS.
 */
int switch_ctrl_set_period_ms(uint32_t period_ms);

/** Current gap between bursts in ms. */
uint32_t switch_ctrl_period_ms(void);

/**
 * Fire the loaded burst once if pattern mode is active, with the SPDT on the
 * SP4T only for the duration of the burst.
 *
 * @return 0 if the burst was sent, -EAGAIN when in static mode (nothing to
 *         do), otherwise whatever qspi_pattern_burst() returned.
 */
int switch_ctrl_burst(void);

#endif /* SWITCH_CTRL_H_ */

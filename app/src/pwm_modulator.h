/*
 * Bitstream -> PWM sequence for SSB backscatter, two edges per PWM period.
 *
 * Same idea as modulator.h (rotate through the four SP4T loads at
 * 2.4 MHz +/- 250 kHz), but the switch codes come out of the PWM peripheral
 * instead of QSPI, because QSPI breaks every write into 256/512-byte flash
 * pages and the gaps corrupt the packet. PWM streams its EasyDMA buffer
 * without any breaks.
 *
 * Each PWM channel can change level twice per period: once when the period
 * starts (the start level is set per value by its polarity bit) and once at
 * its compare value. Because the codes are in Gray order, every step of the
 * rotation moves exactly one of Mod_Sel0/Mod_Sel1, so one PWM period carries
 * two steps:
 *
 *   period start   step k     (one line changes as the new period begins)
 *   compare        step k+1   (the other line changes mid-period)
 *
 * Two ways of packing that into PWM values:
 *
 *   Grouped (the transmit path, pwm_modulator_build_grouped() and the DSB
 *   builders): fixed 4-tick (250 ns) periods, one half-word per select line.
 *   The packing is lossless -- every tick of the 16 MHz code stream comes out
 *   exactly -- because the same line never needs to change twice within 3
 *   ticks.
 *
 *   WaveForm (pwm_modulator_build(), bench diagnostic only: "sw pwmmode
 *   wave", "sw pwmtop"): every value also sets its own period length, so
 *   periods are whatever the rotation needs (3+ ticks). On the nRF52840 the
 *   WaveForm decoder cannot fetch its 8-byte values faster than every
 *   6 ticks and plays shorter ones twice, which caps the rotation at
 *   ~1.33 MHz, so it cannot send the packet.
 *
 * This file has no Zephyr dependencies so it can be compiled and tested on a
 * host as-is.
 */

#ifndef PWM_MODULATOR_H_
#define PWM_MODULATOR_H_

#include <stddef.h>
#include <stdint.h>

/** PWM base clock the sequences are built for (PRESCALER DIV_1). */
#define PWM_MOD_CLK_HZ 16000000U

/** PWM clocks per 1 us BLE bit. */
#define PWM_MOD_TICKS_PER_BIT 16U

/** Shortest period the PWM accepts (COUNTERTOP minimum). */
#define PWM_MOD_MIN_TOP 3U

/** Idle-code ticks before the first bit and after the rotation returns to 0 deg. */
#define PWM_MOD_LEAD_IN_TICKS 16U
#define PWM_MOD_LEAD_OUT_TICKS 16U

/** Longest DSB-pair lead-in "sw leadin" allows (400 us); sizes the Grouped buffer. */
#define PWM_MOD_LEAD_IN_MAX_TICKS (400U * PWM_MOD_TICKS_PER_BIT)

/** Longest pre-roll "sw preroll" allows, in bits (1 us each). */
#define PWM_MOD_PREROLL_MAX_BITS 64U

/** Pre-roll at boot, in bits: 20 us lets the switch tree settle before the preamble. */
#define PWM_MOD_PREROLL_DEFAULT_BITS 20U

/** Longest post-roll "sw postroll" allows, in bits (1 us each). */
#define PWM_MOD_POSTROLL_MAX_BITS 16U

/** Post-roll at boot, in bits: keeps the last bit clear of the return to 0 deg. */
#define PWM_MOD_POSTROLL_DEFAULT_BITS 4U

/*
 * Bit 15 of each channel value: set means the channel is high from the start
 * of the period until the counter reaches the compare value, then low.
 * Clear means low, then high. (Same encoding as Zephyr's pwm_nrfx driver.)
 */
#define PWM_MOD_POLARITY_HIGH_FIRST 0x8000U

/**
 * One PWM period in WaveForm decoder mode. Layout matches the PWM's
 * {COMP0, COMP1, COMP2, COUNTERTOP} half-words: channel 0 drives Mod_Sel0,
 * channel 1 drives Mod_Sel1, channel 2 is unused.
 */
struct pwm_mod_period {
	uint16_t sel0;
	uint16_t sel1;
	uint16_t unused;
	uint16_t top;
};

/**
 * Number of WaveForm periods pwm_modulator_build() needs for @p nbits bits,
 * usable for sizing static buffers. At most 4 * 2.65 MHz * 1 us = 10.6 steps
 * per bit, two per period, so 6 periods per bit is safe; the 8 cover lead-in,
 * the return to 0 deg, lead-out and the final idle period.
 */
#define PWM_MOD_MAX_PERIODS(nbits) ((nbits) * 6U + 8U)

/** Function form of PWM_MOD_MAX_PERIODS(). */
size_t pwm_modulator_max_periods(size_t nbits);

/**
 * Turn a bitstream into a PWM WaveForm sequence (bench diagnostic; see the
 * top of this file for why it cannot send the packet).
 *
 * @p bits is read in BLE on-air order: bit 0 of bits[0] first, LSB first
 * within each byte. Phase runs continuously across bit boundaries.
 *
 * The sequence starts on MOD_CODE_IDLE, keeps rotating after the last bit
 * until it is back on 0 degrees (so it never jumps two lines at once), and
 * ends with a constant idle period. The PWM repeats the last period until it
 * is stopped, so that one must not have any edges.
 *
 * @param bits     Packed bitstream.
 * @param nbits    Number of bits to send.
 * @param out      Output periods, at least pwm_modulator_max_periods(nbits).
 * @param out_max  Size of @p out in periods.
 *
 * @return Number of periods written, or -EINVAL if @p nbits is 0 or @p out
 *         is too small.
 */
int pwm_modulator_build(const uint8_t *bits, size_t nbits,
			struct pwm_mod_period *out, size_t out_max);

/** Fixed period of the Grouped-decoder sequence, in 16 MHz ticks. */
#define PWM_MOD_GROUPED_TOP 4U

/**
 * Periods pwm_modulator_build_grouped() needs for @p nbits bits: one per
 * 4 ticks of lead-in, bits, return to 0 deg (<= 8 ticks) and lead-out, plus
 * the final idle period. Each period is two half-words.
 */
#define PWM_MOD_GROUPED_MAX_PERIODS(nbits) \
	((((nbits) + PWM_MOD_PREROLL_MAX_BITS + PWM_MOD_POSTROLL_MAX_BITS) * \
	   PWM_MOD_TICKS_PER_BIT + \
	  PWM_MOD_LEAD_IN_MAX_TICKS + 8U + \
	  PWM_MOD_LEAD_OUT_TICKS) / PWM_MOD_GROUPED_TOP + 2U)

/** Function form of PWM_MOD_GROUPED_MAX_PERIODS(). */
size_t pwm_modulator_grouped_max_periods(size_t nbits);

/**
 * Turn a bitstream into a Grouped-decoder PWM sequence: fixed periods of
 * PWM_MOD_GROUPED_TOP ticks, two half-words per period ({Mod_Sel0 on
 * channel 0, Mod_Sel1 on channel 2}). Same tick stream, lead-in/out and
 * return to 0 deg as pwm_modulator_build(); ends with a constant idle period.
 *
 * @param out             Output half-words, 2 per period.
 * @param out_max_periods Capacity of @p out in periods (half-words / 2).
 *
 * @return Number of periods written, -EINVAL if @p nbits is 0 or @p out is
 *         too small, -ERANGE if a line would change twice inside a period.
 */
int pwm_modulator_build_grouped(const uint8_t *bits, size_t nbits,
				uint16_t *out, size_t out_max_periods);

/**
 * Double-sideband version of pwm_modulator_build_grouped(): Mod_Sel0 alone
 * toggles between the 0 and 90 deg loads at the rotation rate (the same
 * waveform the SPIM3 path sends), Mod_Sel1 stays low. Same period format.
 */
int pwm_modulator_build_grouped_dsb(const uint8_t *bits, size_t nbits,
				    uint16_t *out, size_t out_max_periods);

/**
 * Double-sideband on any adjacent pair of loads: select line @p line
 * (0 = Mod_Sel0, 1 = Mod_Sel1) toggles at the rotation rate while the other
 * line is held at @p other (0 or 1). (0, 0) is 0 <-> 90 deg, (0, 1) is
 * 270 <-> 180, (1, 0) is 0 <-> 270, (1, 1) is 90 <-> 180. @p line 2 is a
 * diagonal pair, both lines toggling together: (2, 0) is 0 <-> 180,
 * (2, 1) is 90 <-> 270. Lead-in and
 * lead-out hold the pair's base load; the final period is the idle code.
 */
int pwm_modulator_build_grouped_dsb_pair(const uint8_t *bits, size_t nbits,
					 unsigned int line, unsigned int other,
					 uint16_t *out, size_t out_max_periods);

/**
 * Square wave at @p hz (1..PWM_MOD_CLK_HZ/6) on one select line, the other
 * held (same @p line / @p other meaning as the DSB pair builder), filling
 * the buffer. Grouped periods, ends on the idle period.
 */
int pwm_modulator_build_grouped_pair_tone(uint32_t hz, unsigned int line,
					  unsigned int other, uint16_t *out,
					  size_t out_max_periods);

/**
 * Code (0..3) the Grouped patterns pad with and end on, which GPIO also holds
 * between bursts. Defaults to MOD_CODE_IDLE (00).
 */
void pwm_modulator_set_idle(uint8_t code);
uint8_t pwm_modulator_idle(void);

/** First (base) code of a DSB pair / pair tone, same @p line / @p other as the builders. */
uint8_t pwm_modulator_pair_base(unsigned int line, unsigned int other);

/**
 * Lead-in of the DSB pair builder in ticks (16 per us): how long the pair's
 * first code is held before the first bit. 1..PWM_MOD_LEAD_IN_MAX_TICKS.
 */
int pwm_modulator_set_dsb_lead_in(uint32_t ticks);
uint32_t pwm_modulator_dsb_lead_in(void);

/**
 * Pre-roll: @p nbits alternating bits sent before the packet's first bit,
 * continuing the preamble's 0/1 alternation into it, so the switch is already
 * rotating when the preamble starts. 0 .. PWM_MOD_PREROLL_MAX_BITS, default
 * PWM_MOD_PREROLL_DEFAULT_BITS.
 * Applies to the Grouped SSB and DSB-pair builders.
 */
int pwm_modulator_set_preroll(unsigned int nbits);
unsigned int pwm_modulator_preroll(void);

/**
 * Post-roll: @p nbits alternating bits sent after the packet's last bit
 * (starting opposite to it) before the rotation returns to 0 deg, so the
 * receiver's last-bit decision sees a packet frequency rather than the
 * return. 0 .. PWM_MOD_POSTROLL_MAX_BITS.
 */
int pwm_modulator_set_postroll(unsigned int nbits);
unsigned int pwm_modulator_postroll(void);

#endif /* PWM_MODULATOR_H_ */

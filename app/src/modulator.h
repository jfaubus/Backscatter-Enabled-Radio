/*
 * Bitstream -> SP4T switch-code sequence for SSB backscatter.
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
 * One tick is one QSPI SCK clock, i.e. one nibble on IO0..IO3. With four
 * states, whole-tick state lengths can't hit those rates (3 and 4 ticks give
 * +/-333 kHz, outside BLE's +/-225..275 kHz), so a phase accumulator tracks
 * where the rotation should be and each tick picks the nearest load. States
 * last 3 or 4 ticks and average out to the exact frequency.
 *
 * This file has no Zephyr dependencies so it can be compiled and tested on a
 * host as-is.
 */

#ifndef MODULATOR_H_
#define MODULATOR_H_

#include <stddef.h>
#include <stdint.h>

/*
 * QSPI SCK divider the tables are built for: SCK = 32 MHz / MOD_SCK_DIV.
 *
 * 2 (16 MHz) is the default because the switch path on the tag PCB stops
 * following the burst at 32 MHz (modulation collapses ~50 dB in conducted
 * tests while 16 MHz and below are clean). Ideal-switch simulation of the
 * BLE packet shows no demodulation penalty at 16 MHz; the costs are extra
 * out-of-channel spurs (~-13 dBc at -0.8/-4.0/+8.8 MHz) and more energy at
 * the image. Set to 1 to go back to 32 MHz once that is understood.
 */
#ifndef MOD_SCK_DIV
#define MOD_SCK_DIV 2U
#endif

#if (MOD_SCK_DIV != 1U) && (MOD_SCK_DIV != 2U)
#error "MOD_SCK_DIV must be 1 (32 MHz) or 2 (16 MHz): ticks per bit must stay a whole number >= 16"
#endif

/** QSPI SCK frequency the tables are built for. */
#define MOD_SCK_HZ (32000000U / MOD_SCK_DIV)

/** QSPI SCK clocks per 1 us BLE bit. */
#define MOD_TICKS_PER_BIT (32U / MOD_SCK_DIV)

/** Frequency shift of the reflected signal and BLE's GFSK deviation. */
#define MOD_SHIFT_HZ 2400000U
#define MOD_DEVIATION_HZ 250000U

/*
 * SP4T control codes (Mod_Sel1:Mod_Sel0), in rotation order. Gray-code
 * order means every step -- including 270 -> 0 -- changes exactly one
 * control line, so the switch never passes through a wrong load mid-step.
 *
 * PROVISIONAL: the code-to-load mapping is set by how the PCB wires the
 * loads to the SP4T ports. Confirm with the EEs; ideally the board follows
 * this order.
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

/*
 * Nibble bits for the select lines. Each nibble drives IO3..IO0 (bit 3 on
 * IO3); Mod_Sel0 (code LSB) is wired to IO3 and Mod_Sel1 (code MSB) to IO2.
 * IO0 carries the QSPI opcode and IO1 is an input during the single-line
 * phases, so neither is usable for the switch.
 *
 * PROVISIONAL: assumes high-nibble-first, which is still unconfirmed.
 */
#define MOD_NIB_SEL0_BIT 3U // IO3
#define MOD_NIB_SEL1_BIT 2U // IO2

/** Idle-code nibbles emitted before the first bit. */
#define MOD_LEAD_IN_TICKS 8U

/**
 * Minimum idle-code nibbles emitted after the last bit. More are added as
 * needed, because nrfx_qspi_write() requires a length that is a multiple of
 * 4 bytes.
 */
#define MOD_LEAD_OUT_TICKS 8U

/**
 * Output buffer size in bytes that modulator_build() needs for @p nbits bits:
 * about 16 bytes per bit (a full 376-bit advertising packet is ~6 KB).
 */
size_t modulator_out_size(size_t nbits);

/**
 * Turn a bitstream into a QSPI-ready switch-code buffer.
 *
 * @p bits is read in BLE on-air order: bit 0 of bits[0] goes out first, then
 * bit 1 of bits[0], and so on (LSB first within each byte). Phase runs
 * continuously across bit boundaries; only the rotation rate changes.
 *
 * The output starts and ends on MOD_CODE_IDLE and is padded to a multiple of
 * 4 bytes, so it can be handed straight to qspi_pattern_burst().
 *
 * @param bits     Packed bitstream.
 * @param nbits    Number of bits to send.
 * @param out      Output buffer, at least modulator_out_size(nbits) bytes.
 * @param out_size Size of @p out in bytes.
 *
 * @return Number of bytes written, or -EINVAL if @p nbits is 0 or @p out is
 *         too small.
 */
int modulator_build(const uint8_t *bits, size_t nbits,
		    uint8_t *out, size_t out_size);

/**
 * Largest rotation rate modulator_build_tone() accepts. Each state then lasts
 * one SCK tick; anything faster would alias.
 */
#define MOD_TONE_MAX_HZ (MOD_SCK_HZ / 4U)

/**
 * Fill a QSPI-ready buffer with a single constant-rate rotation: an
 * unmodulated SSB frequency shift, for checking the reflected spectrum.
 *
 * A positive @p shift_hz steps 0 -> 90 -> 180 -> 270 and moves the carrier up
 * by that much (upper sideband); a negative one steps the other way and moves
 * it down (lower sideband). Rates that are not a whole number of ticks per
 * state are hit exactly on average, as in modulator_build().
 *
 * The buffer has no lead-in or lead-out: it is tone from the first nibble to
 * the last, starting on the 0 degree load.
 *
 * @param shift_hz Signed rotation rate, 1..MOD_TONE_MAX_HZ in magnitude.
 * @param out      Output buffer.
 * @param out_size Size of @p out in bytes; rounded down to a multiple of 4.
 *
 * @return Number of bytes written, or -EINVAL for a rate of 0, a rate above
 *         MOD_TONE_MAX_HZ, or a buffer smaller than 4 bytes.
 */
int modulator_build_tone(int32_t shift_hz, uint8_t *out, size_t out_size);

/**
 * Set which SP4T code is used for each rotation state (0, 90, 180, 270 deg).
 * Defaults to MOD_CODE_PHASE_0..270. Affects bursts built after the call.
 *
 * @param codes Four distinct codes, 0..3, in rotation order.
 *
 * @return 0 on success, -EINVAL if @p codes is not a permutation of 0..3.
 */
int modulator_set_order(const uint8_t codes[4]);

/** Copy out the current rotation order (see modulator_set_order()). */
void modulator_get_order(uint8_t codes[4]);

/**
 * Output buffer size in bytes that modulator_build_dsb() needs: one bit per
 * tick (about 2 bytes per BLE bit at 16 MHz).
 */
size_t modulator_dsb_out_size(size_t nbits, uint32_t sck_hz);

/**
 * Like modulator_build(), but for a single select line clocked out MSB first
 * by a serial peripheral at @p sck_hz (independent of MOD_SCK_HZ; a whole
 * number of MHz, >= 8 MHz): the line toggles between two loads at the
 * rotation rate, giving a double-sideband signal (copies at +f and -f).
 *
 * @return Number of bytes written, or -EINVAL.
 */
int modulator_build_dsb(const uint8_t *bits, size_t nbits, uint32_t sck_hz,
			uint8_t *out, size_t out_size);

/**
 * Single-line square wave at @p hz (1..sck_hz/2) for the DSB path.
 *
 * @return Number of bytes written (out_size rounded down to 4), or -EINVAL.
 */
int modulator_build_dsb_tone(uint32_t hz, uint32_t sck_hz, uint8_t *out,
			     size_t out_size);

#endif /* MODULATOR_H_ */

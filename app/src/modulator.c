#include "modulator.h"

#include <errno.h>
#include <stdbool.h>

/*
 * Indexed by rotation state: 0 -> 90 -> 180 -> 270 degrees. Settable at
 * runtime (modulator_set_order()) to find the PCB's port-to-load wiring.
 */
static uint8_t phase_codes[4] = {
	MOD_CODE_PHASE_0,
	MOD_CODE_PHASE_90,
	MOD_CODE_PHASE_180,
	MOD_CODE_PHASE_270,
};

/*
 * The phase accumulator counts one full rotation as 2^32, so it wraps by
 * itself. Each tick advances it by f / SCK of a turn.
 */
#define PHASE_INC(f_hz) ((uint32_t)(((uint64_t)(f_hz) << 32) / MOD_SCK_HZ))

#define PHASE_INC_ONE PHASE_INC(MOD_SHIFT_HZ + MOD_DEVIATION_HZ)
#define PHASE_INC_ZERO PHASE_INC(MOD_SHIFT_HZ - MOD_DEVIATION_HZ)

// Each of the four states covers 2^30; adding half of that rounds to nearest
#define PHASE_HALF_STATE (1UL << 29)

// Nibbles are packed two per byte, high nibble first (it goes out first)
static void put_nibble(uint8_t *out, size_t n, uint8_t code)
{
	uint8_t nib = (uint8_t)((((code >> 0) & 1U) << MOD_NIB_SEL0_BIT) |
				(((code >> 1) & 1U) << MOD_NIB_SEL1_BIT));

	if ((n & 1U) == 0U) {
		out[n / 2U] = (uint8_t)(nib << 4);
	} else {
		out[n / 2U] |= nib;
	}
}

static size_t total_ticks(size_t nbits)
{
	size_t ticks = MOD_LEAD_IN_TICKS + nbits * MOD_TICKS_PER_BIT +
		       MOD_LEAD_OUT_TICKS;

	// 8 nibbles = 4 bytes
	return (ticks + 7U) & ~(size_t)7U;
}

size_t modulator_out_size(size_t nbits)
{
	return total_ticks(nbits) / 2U;
}

int modulator_build(const uint8_t *bits, size_t nbits,
		    uint8_t *out, size_t out_size)
{
	size_t total;
	size_t n = 0;
	uint32_t phase = 0;

	if (nbits == 0U || out_size < modulator_out_size(nbits)) {
		return -EINVAL;
	}

	total = total_ticks(nbits);

	while (n < MOD_LEAD_IN_TICKS) {
		put_nibble(out, n++, MOD_CODE_IDLE);
	}

	for (size_t i = 0; i < nbits; i++) {
		unsigned int bit = (bits[i / 8U] >> (i % 8U)) & 1U;
		uint32_t inc = bit ? PHASE_INC_ONE : PHASE_INC_ZERO;

		for (unsigned int t = 0; t < MOD_TICKS_PER_BIT; t++) {
			unsigned int state = ((phase + PHASE_HALF_STATE) >> 30) & 3U;

			put_nibble(out, n++, phase_codes[state]);
			phase += inc;
		}
	}

	while (n < total) {
		put_nibble(out, n++, MOD_CODE_IDLE);
	}

	return (int)(total / 2U);
}

int modulator_build_tone(int32_t shift_hz, uint8_t *out, size_t out_size)
{
	int64_t mag = (shift_hz < 0) ? -(int64_t)shift_hz : (int64_t)shift_hz;
	size_t len = out_size & ~(size_t)3U;
	uint32_t phase = 0;
	uint32_t inc;

	if (mag == 0 || mag > (int64_t)MOD_TONE_MAX_HZ || len == 0U) {
		return -EINVAL;
	}

	/*
	 * A negative increment is the same as counting backwards round the
	 * circle; the conversion to uint32_t wraps it modulo 2^32.
	 */
	inc = (uint32_t)(((int64_t)shift_hz * ((int64_t)1 << 32)) /
			 (int64_t)MOD_SCK_HZ);

	for (size_t n = 0; n < 2U * len; n++) {
		unsigned int state = ((phase + PHASE_HALF_STATE) >> 30) & 3U;

		put_nibble(out, n, phase_codes[state]);
		phase += inc;
	}

	return (int)len;
}

int modulator_set_order(const uint8_t codes[4])
{
	uint8_t seen = 0;

	for (size_t i = 0; i < 4U; i++) {
		if (codes[i] > 3U || (seen & (1U << codes[i])) != 0U) {
			return -EINVAL;
		}
		seen |= (uint8_t)(1U << codes[i]);
	}

	for (size_t i = 0; i < 4U; i++) {
		phase_codes[i] = codes[i];
	}

	return 0;
}

void modulator_get_order(uint8_t codes[4])
{
	for (size_t i = 0; i < 4U; i++) {
		codes[i] = phase_codes[i];
	}
}

/*
 * Double-sideband variant for a single select line driven by a serial
 * peripheral (SPIM): one bit per tick, MSB first. The line is high for the
 * second half of every rotation cycle, so the switch alternates between two
 * loads at the rotation rate. That puts a copy of the signal at both +f and
 * -f (no image rejection), but the +f copy is the same FSK as the SSB path.
 */
static void put_bit(uint8_t *out, size_t n, unsigned int v)
{
	if ((n & 7U) == 0U) {
		out[n / 8U] = 0U;
	}
	if (v != 0U) {
		out[n / 8U] |= (uint8_t)(0x80U >> (n & 7U));
	}
}

static size_t dsb_total_ticks(size_t nbits, uint32_t sck_hz)
{
	size_t ticks = MOD_LEAD_IN_TICKS + nbits * (sck_hz / 1000000U) +
		       MOD_LEAD_OUT_TICKS;

	return (ticks + 7U) & ~(size_t)7U;
}

static uint32_t dsb_inc(uint32_t f_hz, uint32_t sck_hz)
{
	return (uint32_t)(((uint64_t)f_hz << 32) / sck_hz);
}

static bool dsb_rate_ok(uint32_t sck_hz)
{
	// Whole ticks per 1 us bit, and enough of them for a 2.65 MHz rotation
	return sck_hz >= 8000000U && (sck_hz % 1000000U) == 0U;
}

size_t modulator_dsb_out_size(size_t nbits, uint32_t sck_hz)
{
	return dsb_total_ticks(nbits, sck_hz) / 8U;
}

int modulator_build_dsb(const uint8_t *bits, size_t nbits, uint32_t sck_hz,
			uint8_t *out, size_t out_size)
{
	size_t total;
	size_t n = 0;
	uint32_t phase = 0;
	uint32_t inc_one = dsb_inc(MOD_SHIFT_HZ + MOD_DEVIATION_HZ, sck_hz);
	uint32_t inc_zero = dsb_inc(MOD_SHIFT_HZ - MOD_DEVIATION_HZ, sck_hz);
	unsigned int tpb = sck_hz / 1000000U;

	if (!dsb_rate_ok(sck_hz) || nbits == 0U ||
	    out_size < modulator_dsb_out_size(nbits, sck_hz)) {
		return -EINVAL;
	}

	total = dsb_total_ticks(nbits, sck_hz);

	while (n < MOD_LEAD_IN_TICKS) {
		put_bit(out, n++, 0U);
	}

	for (size_t i = 0; i < nbits; i++) {
		unsigned int bit = (bits[i / 8U] >> (i % 8U)) & 1U;
		uint32_t inc = bit ? inc_one : inc_zero;

		for (unsigned int t = 0; t < tpb; t++) {
			put_bit(out, n++, phase >> 31);
			phase += inc;
		}
	}

	while (n < total) {
		put_bit(out, n++, 0U);
	}

	return (int)(total / 8U);
}

int modulator_build_dsb_tone(uint32_t hz, uint32_t sck_hz, uint8_t *out,
			     size_t out_size)
{
	size_t len = out_size & ~(size_t)3U;
	uint32_t phase = 0;
	uint32_t inc;

	if (!dsb_rate_ok(sck_hz) || hz == 0U || hz > sck_hz / 2U || len == 0U) {
		return -EINVAL;
	}

	inc = dsb_inc(hz, sck_hz);
	for (size_t n = 0; n < 8U * len; n++) {
		put_bit(out, n, phase >> 31);
		phase += inc;
	}

	return (int)len;
}

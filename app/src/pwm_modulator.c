#include "pwm_modulator.h"

#include <errno.h>
#include <stdbool.h>

// For the SP4T codes and the 2.4 MHz +/- 250 kHz plan; no QSPI code is used
#include "modulator.h"

// The sequence returns to rotation state 0 at the end, so that must be idle
_Static_assert(MOD_CODE_IDLE == MOD_CODE_PHASE_0, "idle must be the 0 deg load");

// Indexed by rotation state: 0 -> 90 -> 180 -> 270 degrees
static const uint8_t phase_codes[4] = {
	MOD_CODE_PHASE_0,
	MOD_CODE_PHASE_90,
	MOD_CODE_PHASE_180,
	MOD_CODE_PHASE_270,
};

/*
 * Same phase accumulator as modulator.c: one full rotation is 2^32, and each
 * PWM tick advances it by f / 16 MHz of a turn.
 */
#define PHASE_INC(f_hz) ((uint32_t)(((uint64_t)(f_hz) << 32) / PWM_MOD_CLK_HZ))

#define PHASE_INC_ONE PHASE_INC(MOD_SHIFT_HZ + MOD_DEVIATION_HZ)
#define PHASE_INC_ZERO PHASE_INC(MOD_SHIFT_HZ - MOD_DEVIATION_HZ)
#define PHASE_INC_CENTRE PHASE_INC(MOD_SHIFT_HZ)

// Each of the four states covers 2^30; adding half of that rounds to nearest
#define PHASE_HALF_STATE (1UL << 29)

// COUNTERTOP is 15 bits
#define TOP_MAX 0x7FFFU

/*
 * Turns the per-tick code stream into periods. A period starts on one
 * transition and may hold one more (the "mid" one) at its compare value;
 * the transition after that starts the next period.
 */
struct builder {
	struct pwm_mod_period *out;
	size_t max;
	size_t n;
	uint32_t tick;
	uint8_t code;
	uint32_t start_tick;
	uint8_t start_code;
	bool has_mid;
	uint32_t mid_tick;
	uint8_t mid_code;
	int err;
};

static uint16_t line_value(unsigned int start_level, unsigned int end_level,
			   uint32_t compare)
{
	if (start_level != end_level) {
		// Start level until the compare value, then the other one
		return (uint16_t)((start_level ? PWM_MOD_POLARITY_HIGH_FIRST : 0U) |
				  compare);
	}

	// Compare 0: the "after" level for the whole period
	return start_level ? 0U : PWM_MOD_POLARITY_HIGH_FIRST;
}

static void push(struct builder *b, uint16_t sel0, uint16_t sel1, uint32_t top)
{
	if (b->err != 0) {
		return;
	}

	if (b->n >= b->max) {
		b->err = -EINVAL;
		return;
	}

	if (top < PWM_MOD_MIN_TOP || top > TOP_MAX) {
		b->err = -ERANGE;
		return;
	}

	b->out[b->n++] = (struct pwm_mod_period){
		.sel0 = sel0,
		.sel1 = sel1,
		.unused = PWM_MOD_POLARITY_HIGH_FIRST, // constant low, not connected
		.top = (uint16_t)top,
	};
}

// Close the open period at @p end_tick
static void emit(struct builder *b, uint32_t end_tick)
{
	uint8_t end_code = b->has_mid ? b->mid_code : b->start_code;
	uint32_t compare = b->has_mid ? b->mid_tick - b->start_tick : 0U;

	push(b,
	     line_value(b->start_code & 1U, end_code & 1U, compare),
	     line_value((b->start_code >> 1) & 1U, (end_code >> 1) & 1U, compare),
	     end_tick - b->start_tick);
}

// Feed the code for the next tick
static void step(struct builder *b, uint8_t code)
{
	if (code != b->code) {
		if (!b->has_mid) {
			b->has_mid = true;
			b->mid_tick = b->tick;
			b->mid_code = code;
		} else {
			emit(b, b->tick);
			b->start_tick = b->tick;
			b->start_code = code;
			b->has_mid = false;
		}
		b->code = code;
	}

	b->tick++;
}

size_t pwm_modulator_max_periods(size_t nbits)
{
	return PWM_MOD_MAX_PERIODS(nbits);
}

int pwm_modulator_build(const uint8_t *bits, size_t nbits,
			struct pwm_mod_period *out, size_t out_max)
{
	struct builder b = {
		.out = out,
		.max = out_max,
		.code = MOD_CODE_IDLE,
		.start_code = MOD_CODE_IDLE,
	};
	uint32_t phase = 0;
	unsigned int state;

	if (nbits == 0U || out_max < pwm_modulator_max_periods(nbits)) {
		return -EINVAL;
	}

	for (unsigned int t = 0; t < PWM_MOD_LEAD_IN_TICKS; t++) {
		step(&b, MOD_CODE_IDLE);
	}

	for (size_t i = 0; i < nbits; i++) {
		unsigned int bit = (bits[i / 8U] >> (i % 8U)) & 1U;
		uint32_t inc = bit ? PHASE_INC_ONE : PHASE_INC_ZERO;

		for (unsigned int t = 0; t < PWM_MOD_TICKS_PER_BIT; t++) {
			state = ((phase + PHASE_HALF_STATE) >> 30) & 3U;
			step(&b, phase_codes[state]);
			phase += inc;
		}
	}

	// Keep rotating until back on 0 deg, so the end is a single-line step
	for (;;) {
		state = ((phase + PHASE_HALF_STATE) >> 30) & 3U;
		if (state == 0U) {
			break;
		}
		step(&b, phase_codes[state]);
		phase += PHASE_INC_CENTRE;
	}

	for (unsigned int t = 0; t < PWM_MOD_LEAD_OUT_TICKS; t++) {
		step(&b, MOD_CODE_IDLE);
	}

	emit(&b, b.tick);

	// Repeated by the PWM until it stops, so no edges
	push(&b, line_value(MOD_CODE_IDLE & 1U, MOD_CODE_IDLE & 1U, 0U),
	     line_value((MOD_CODE_IDLE >> 1) & 1U, (MOD_CODE_IDLE >> 1) & 1U, 0U),
	     PWM_MOD_LEAD_OUT_TICKS);

	return (b.err != 0) ? b.err : (int)b.n;
}

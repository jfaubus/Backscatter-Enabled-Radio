#include "pwm_modulator.h"

#include <errno.h>
#include <stdbool.h>

// For the SP4T codes and the 2.4 MHz +/- 250 kHz plan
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

/*
 * Grouped-decoder variant: fixed 4-tick periods, one half-word per line per
 * period (Mod_Sel0 -> group 0 / channel 0, Mod_Sel1 -> group 1 / channel 2).
 *
 * The WaveForm decoder cannot fetch a new 8-byte value faster than every
 * ~6 ticks (shorter periods play twice), but the Grouped decoder fetches a
 * 4-byte value every 4 ticks cleanly. Same-line changes are at least 3 ticks
 * apart, so within one 4-tick period each line changes at most once inside
 * the period (its compare) plus optionally at the period start (its start
 * level). The tick stream is the same one pwm_modulator_build() uses.
 */
// Default 20 us: covers the switch tree's 5-20 us settling for four-load SSB
static unsigned int preroll_bits = PWM_MOD_PREROLL_DEFAULT_BITS;

int pwm_modulator_set_preroll(unsigned int nbits)
{
	if (nbits > PWM_MOD_PREROLL_MAX_BITS) {
		return -EINVAL;
	}
	preroll_bits = nbits;
	return 0;
}

unsigned int pwm_modulator_preroll(void)
{
	return preroll_bits;
}

static unsigned int postroll_bits = PWM_MOD_POSTROLL_DEFAULT_BITS;
static size_t stream_nbits;	// packet bits of the build in progress

int pwm_modulator_set_postroll(unsigned int nbits)
{
	if (nbits > PWM_MOD_POSTROLL_MAX_BITS) {
		return -EINVAL;
	}
	postroll_bits = nbits;
	return 0;
}

unsigned int pwm_modulator_postroll(void)
{
	return postroll_bits;
}

/*
 * Bit value at virtual index @p i of pre-roll + packet: pre-roll bits
 * alternate and end opposite to the packet's first bit, like an extended
 * preamble.
 */
static unsigned int stream_bit(const uint8_t *bits, size_t i)
{
	unsigned int b0 = bits[0] & 1U;

	if (i < preroll_bits) {
		return b0 ^ ((unsigned int)(preroll_bits - i) & 1U);
	}
	i -= preroll_bits;
	if (i >= stream_nbits) {
		// Post-roll: alternate, starting opposite to the last packet bit
		size_t last = stream_nbits - 1U;
		unsigned int bl = (bits[last / 8U] >> (last % 8U)) & 1U;

		return bl ^ ((unsigned int)(i - last) & 1U);
	}
	return (bits[i / 8U] >> (i % 8U)) & 1U;
}

struct tick_gen {
	const uint8_t *bits;
	size_t nbits;
	size_t bit;
	unsigned int sub;
	unsigned int lead_in;
	unsigned int lead_out;
	bool returning;
	bool done;
	uint32_t phase;
};

// Next switch code on the 16 MHz grid; false once the stream has ended
static bool tick_next(struct tick_gen *g, uint8_t *code)
{
	unsigned int state;

	if (g->lead_in < PWM_MOD_LEAD_IN_TICKS) {
		g->lead_in++;
		*code = MOD_CODE_IDLE;
		return true;
	}

	if (g->bit < g->nbits + preroll_bits + postroll_bits) {
		unsigned int b = stream_bit(g->bits, g->bit);

		state = ((g->phase + PHASE_HALF_STATE) >> 30) & 3U;
		*code = phase_codes[state];
		g->phase += b ? PHASE_INC_ONE : PHASE_INC_ZERO;
		if (++g->sub == PWM_MOD_TICKS_PER_BIT) {
			g->sub = 0;
			g->bit++;
		}
		return true;
	}

	// Keep rotating until back on 0 deg, so the end is a single-line step
	state = ((g->phase + PHASE_HALF_STATE) >> 30) & 3U;
	if (!g->returning && state != 0U) {
		*code = phase_codes[state];
		g->phase += PHASE_INC_CENTRE;
		return true;
	}
	g->returning = true;

	if (g->lead_out < PWM_MOD_LEAD_OUT_TICKS) {
		g->lead_out++;
		*code = MOD_CODE_IDLE;
		return true;
	}

	return false;
}

// One line's half-word for a period: start level, optional change at compare
static uint16_t grouped_value(unsigned int start_level, unsigned int end_level,
			      unsigned int compare)
{
	return line_value(start_level, end_level, compare);
}

size_t pwm_modulator_grouped_max_periods(size_t nbits)
{
	return PWM_MOD_GROUPED_MAX_PERIODS(nbits);
}

/*
 * Pack a tick stream into Grouped periods: per line, a start level plus at
 * most one change at the compare. @p next returns false when the stream ends.
 */
/*
 * Code the Grouped patterns pad with and end on (and that GPIO holds between
 * bursts). MOD_CODE_IDLE (00) by default; "sw idle" changes it to test whether
 * the state held between bursts matters.
 */
static uint8_t grouped_idle = MOD_CODE_IDLE;

static void pair_codes(unsigned int line, unsigned int other, uint8_t *base,
		       uint8_t *mask);

uint8_t pwm_modulator_pair_base(unsigned int line, unsigned int other)
{
	uint8_t base, mask;

	pair_codes(line, other, &base, &mask);
	return base;
}

void pwm_modulator_set_idle(uint8_t code)
{
	grouped_idle = code & 0x3U;
}

uint8_t pwm_modulator_idle(void)
{
	return grouped_idle;
}

static int pack_grouped(bool (*next)(void *ctx, uint8_t *code), void *ctx,
			uint16_t *out, size_t out_max_periods)
{
	size_t n = 0;
	bool more = true;

	while (more) {
		uint8_t c[PWM_MOD_GROUPED_TOP];

		for (unsigned int t = 0; t < PWM_MOD_GROUPED_TOP; t++) {
			if (more) {
				more = next(ctx, &c[t]);
			}
			if (!more) {
				c[t] = grouped_idle; // pad the last period
			}
		}

		if (n >= out_max_periods) {
			return -EINVAL;
		}

		for (unsigned int line = 0; line < 2U; line++) {
			unsigned int start = (c[0] >> line) & 1U;
			unsigned int end = start;
			unsigned int compare = 0;

			for (unsigned int t = 1; t < PWM_MOD_GROUPED_TOP; t++) {
				unsigned int lv = (c[t] >> line) & 1U;

				if (lv != end) {
					if (compare != 0U) {
						return -ERANGE; // two changes inside one period
					}
					compare = t;
					end = lv;
				}
			}
			out[2U * n + line] = grouped_value(start, end, compare);
		}
		n++;
	}

	// Constant idle period: the PWM stops after this one
	if (n >= out_max_periods) {
		return -EINVAL;
	}
	out[2U * n] = grouped_value(grouped_idle & 1U, grouped_idle & 1U, 0U);
	out[2U * n + 1U] = grouped_value((grouped_idle >> 1) & 1U,
					 (grouped_idle >> 1) & 1U, 0U);
	n++;

	return (int)n;
}

static bool ssb_next(void *ctx, uint8_t *code)
{
	return tick_next((struct tick_gen *)ctx, code);
}

int pwm_modulator_build_grouped(const uint8_t *bits, size_t nbits,
				uint16_t *out, size_t out_max_periods)
{
	struct tick_gen g = { .bits = bits, .nbits = nbits };

	if (nbits == 0U || out_max_periods < pwm_modulator_grouped_max_periods(nbits)) {
		return -EINVAL;
	}

	stream_nbits = nbits;
	return pack_grouped(ssb_next, &g, out, out_max_periods);
}

/*
 * Double-sideband tick streams: one select line (or both, for the diagonal
 * pairs) toggles between two loads at the rotation rate, high for the second
 * half of every rotation cycle. The 0 <-> 90 deg pair is the same waveform
 * the SPIM3 tests sent (spim_dsb_test branch), so it doubles as the
 * double-sideband fallback.
 */
/*
 * Base code and toggling mask for a load pair. line 0/1: that select line
 * toggles, the other is held at @p other. line 2 (diagonal): both lines
 * toggle together, other = 0 for 0 <-> 180 deg (00 <-> 11), other = 1 for
 * 90 <-> 270 deg (01 <-> 10).
 */
static void pair_codes(unsigned int line, unsigned int other, uint8_t *base,
		       uint8_t *mask)
{
	if (line == 2U) {
		*base = (uint8_t)(other & 1U);
		*mask = 0x3U;
	} else {
		*base = (uint8_t)((other & 1U) << (line ? 0U : 1U));
		*mask = (uint8_t)(1U << (line & 1U));
	}
}

struct dsb_gen {
	uint8_t base;	// code with the toggling line low
	uint8_t mask;	// the toggling line's bit
	const uint8_t *bits;
	size_t nbits;
	size_t bit;
	unsigned int sub;
	unsigned int lead_in;
	unsigned int lead_out;
	uint32_t phase;
};

static uint32_t dsb_lead_in = PWM_MOD_LEAD_IN_TICKS;

int pwm_modulator_set_dsb_lead_in(uint32_t ticks)
{
	if (ticks == 0U || ticks > PWM_MOD_LEAD_IN_MAX_TICKS) {
		return -EINVAL;
	}
	dsb_lead_in = ticks;
	return 0;
}

uint32_t pwm_modulator_dsb_lead_in(void)
{
	return dsb_lead_in;
}

static bool dsb_next(void *ctx, uint8_t *code)
{
	struct dsb_gen *g = ctx;

	if (g->lead_in < dsb_lead_in) {
		g->lead_in++;
		*code = g->base;
		return true;
	}

	if (g->bit < g->nbits + preroll_bits + postroll_bits) {
		unsigned int b = stream_bit(g->bits, g->bit);

		*code = (g->phase >> 31) ? (uint8_t)(g->base | g->mask) : g->base;
		g->phase += b ? PHASE_INC_ONE : PHASE_INC_ZERO;
		if (++g->sub == PWM_MOD_TICKS_PER_BIT) {
			g->sub = 0;
			g->bit++;
		}
		return true;
	}

	if (g->lead_out < PWM_MOD_LEAD_OUT_TICKS) {
		g->lead_out++;
		*code = g->base;
		return true;
	}

	return false;
}

int pwm_modulator_build_grouped_dsb_pair(const uint8_t *bits, size_t nbits,
					 unsigned int line, unsigned int other,
					 uint16_t *out, size_t out_max_periods)
{
	struct dsb_gen g = {
		.bits = bits,
		.nbits = nbits,
	};

	pair_codes(line, other, &g.base, &g.mask);
	if (line > 2U || other > 1U || nbits == 0U ||
	    out_max_periods < pwm_modulator_grouped_max_periods(nbits)) {
		return -EINVAL;
	}

	stream_nbits = nbits;
	return pack_grouped(dsb_next, &g, out, out_max_periods);
}

int pwm_modulator_build_grouped_dsb(const uint8_t *bits, size_t nbits,
				    uint16_t *out, size_t out_max_periods)
{
	// Mod_Sel0 toggles, Mod_Sel1 low: the 0 <-> 90 deg pair
	return pwm_modulator_build_grouped_dsb_pair(bits, nbits, 0U, 0U, out,
						    out_max_periods);
}


/*
 * Constant-rate square wave on one select line (the other held), for
 * measuring how each load pair handles fast switching: the sideband at
 * carrier + hz should keep its level as hz rises unless a load settles
 * slowly.
 */
struct tone_gen {
	uint8_t base;
	uint8_t mask;
	uint32_t inc;
	uint32_t phase;
	uint32_t ticks;
	uint32_t t;
};

static bool tone_next(void *ctx, uint8_t *code)
{
	struct tone_gen *g = ctx;
	uint32_t total = PWM_MOD_LEAD_IN_TICKS + g->ticks + PWM_MOD_LEAD_OUT_TICKS;

	if (g->t >= total) {
		return false;
	}
	if (g->t < PWM_MOD_LEAD_IN_TICKS || g->t >= PWM_MOD_LEAD_IN_TICKS + g->ticks) {
		*code = g->base;
	} else {
		*code = (g->phase >> 31) ? (uint8_t)(g->base | g->mask) : g->base;
		g->phase += g->inc;
	}
	g->t++;
	return true;
}

int pwm_modulator_build_grouped_pair_tone(uint32_t hz, unsigned int line,
					  unsigned int other, uint16_t *out,
					  size_t out_max_periods)
{
	struct tone_gen g = { 0 };
	size_t ticks;

	pair_codes(line, other, &g.base, &g.mask);
	// Same-line changes must stay >= 3 ticks apart: hz <= 16 MHz / 6
	if (line > 2U || other > 1U || hz == 0U || hz > PWM_MOD_CLK_HZ / 6U ||
	    out_max_periods < 3U) {
		return -EINVAL;
	}

	g.inc = (uint32_t)(((uint64_t)hz << 32) / PWM_MOD_CLK_HZ);
	// Fill the buffer, leaving room for lead-in/out and the idle period
	ticks = (out_max_periods - 2U) * PWM_MOD_GROUPED_TOP;
	ticks -= PWM_MOD_LEAD_IN_TICKS + PWM_MOD_LEAD_OUT_TICKS;
	g.ticks = (uint32_t)ticks;

	return pack_grouped(tone_next, &g, out, out_max_periods);
}

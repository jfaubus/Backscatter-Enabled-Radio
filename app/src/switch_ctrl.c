#include "switch_ctrl.h"

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>

#include <hal/nrf_gpio.h>

#include "ble_adv.h"
#include "board_pins.h"
#include "modulator.h"
#include "pwm_modulator.h"
#include "pwm_pattern.h"
#include "rf_switch.h"

LOG_MODULE_REGISTER(switch_ctrl, LOG_LEVEL_INF);

/*
 * Code bit 0 is Mod_Sel0 (PWM channel 0, P0.23 = QSPI IO3) and bit 1 is
 * Mod_Sel1 (PWM channel 1, P0.22 = IO2), matching pwm_pattern.c, so static
 * mode drives the SP4T exactly the way the PWM bursts do.
 */
#define SW_PIN_SEL0 PIN_QSPI_IO3
#define SW_PIN_SEL1 PIN_QSPI_IO2

BUILD_ASSERT((SW_PIN_SEL0 >> 5) == (SW_PIN_SEL1 >> 5),
	     "Mod_Sel0/1 must share a GPIO port so both change in one write");

#define SW_PORT ((SW_PIN_SEL0 >> 5) ? NRF_P1 : NRF_P0)
#define SW_SEL0_BIT (SW_PIN_SEL0 & 0x1FU)
#define SW_SEL1_BIT (SW_PIN_SEL1 & 0x1FU)
#define SW_MASK ((1UL << SW_SEL0_BIT) | (1UL << SW_SEL1_BIT))

enum sw_mode {
	SW_MODE_STATIC,
	SW_MODE_PATTERN,
	SW_MODE_CYCLE,
};

// The shell runs in its own thread, so every mode change goes through this
static K_MUTEX_DEFINE(sw_lock);

static enum sw_mode mode = SW_MODE_STATIC;
static uint8_t held_code = MOD_CODE_IDLE;
static uint32_t spdt_level = SPDT_HARVEST_LEVEL;

// PWM periods for the current pattern, ready for pwm_pattern_send()
static struct pwm_mod_period burst_buf[PWM_MOD_MAX_PERIODS(8U * BLE_ADV_PACKET_MAX)];
static size_t burst_len;

/*
 * Grouped-decoder sequence: fixed 4-tick periods, 2 half-words each. The
 * WaveForm decoder replays every value whose period is under ~6 ticks, which
 * halves the rotation; Grouped fetches a value every 4 ticks cleanly.
 * "sw pwmmode" picks which one the next pattern is built for.
 */
static uint16_t grp_buf[2U * PWM_MOD_GROUPED_MAX_PERIODS(8U * BLE_ADV_PACKET_MAX)];
static bool use_grouped = true;
static bool burst_grouped;
// Grouped double-sideband (Mod_Sel0 only, 0/90 deg) instead of four-load SSB
static bool use_dsb;
static bool burst_dsb;
// Which adjacent load pair the DSB pattern uses ("sw dsbpair")
static unsigned int dsb_line;
static unsigned int dsb_other;
// "sw idle base": hold each pattern's first code between bursts
static bool idle_base = true;

// Pick the idle code for the next build (call with sw_lock held)
static uint8_t idle_for_build(bool pair)
{
	if (idle_base) {
		pwm_modulator_set_idle(pair ? pwm_modulator_pair_base(dsb_line, dsb_other)
					    : MOD_CODE_PHASE_0);
	}
	return pwm_modulator_idle();
}

// Gap main() leaves between bursts; "sw period" changes it
static atomic_t burst_period_ms = ATOMIC_INIT(SWITCH_CTRL_PERIOD_DEFAULT_MS);

int switch_ctrl_set_period_ms(uint32_t period_ms)
{
	if (period_ms < SWITCH_CTRL_PERIOD_MIN_MS ||
	    period_ms > SWITCH_CTRL_PERIOD_MAX_MS) {
		return -EINVAL;
	}

	atomic_set(&burst_period_ms, (atomic_val_t)period_ms);

	return 0;
}

uint32_t switch_ctrl_period_ms(void)
{
	return (uint32_t)atomic_get(&burst_period_ms);
}

/*
 * Scope test bitstream, sent LSB first: 8 ones, 8 zeros, then 1010... for
 * 16 bits. Mod_Sel1:Mod_Sel0 should step 00 -> 01 -> 11 -> 10 with each
 * state lasting 3 or 4 SCK clocks: a full rotation every ~377 ns (2.65 MHz)
 * for the first 8 us and every ~465 ns (2.15 MHz) for the next 8 us, then a
 * mix of the two.
 */
static const uint8_t test_bits[] = { 0xFF, 0x00, 0x55, 0x55 };

/*
 * Advertising packets go out for channel 38 (2426 MHz), so the carrier has
 * to sit at 2426 - 2.4 = 2423.6 MHz. Same random static address as the
 * radio test, C0:BE:AC:00:00:01, least significant byte first.
 */
#define ADV_CHANNEL BLE_ADV_CHANNEL_38
#define ADV_DEFAULT_BPM 72U

static const uint8_t adv_addr[BLE_ADDR_LEN] = {
	0x01, 0x00, 0x00, 0xAC, 0xBE, 0xC0
};

// Load after @p code in the 0 -> 90 -> 180 -> 270 -> 0 rotation
static uint8_t next_code(uint8_t code)
{
	switch (code) {
	case MOD_CODE_PHASE_0:
		return MOD_CODE_PHASE_90;
	case MOD_CODE_PHASE_90:
		return MOD_CODE_PHASE_180;
	case MOD_CODE_PHASE_180:
		return MOD_CODE_PHASE_270;
	default:
		return MOD_CODE_PHASE_0;
	}
}

static const char *code_name(uint8_t code)
{
	switch (code) {
	case MOD_CODE_PHASE_0:
		return "0 deg";
	case MOD_CODE_PHASE_90:
		return "90 deg";
	case MOD_CODE_PHASE_180:
		return "180 deg";
	case MOD_CODE_PHASE_270:
		return "270 deg";
	default:
		return "?";
	}
}

static const char *spdt_name(uint32_t level)
{
	return (level == SPDT_HARVEST_LEVEL) ? "harvest" : "SP4T";
}

/*
 * Both lines change in one write to OUT, so the SP4T never sees a
 * half-updated code between the old and new load.
 */
static void gpio_write_code(uint8_t code)
{
	uint32_t bits = ((code & 0x1U) ? (1UL << SW_SEL0_BIT) : 0U) |
			((code & 0x2U) ? (1UL << SW_SEL1_BIT) : 0U);

	SW_PORT->OUT = (SW_PORT->OUT & ~SW_MASK) | bits;
}

// Select-line drive strength ("sw drive"): standard (S0S1) or high (H0H1)
static nrf_gpio_pin_drive_t sel_drive = NRF_GPIO_PIN_S0S1;

static void sel_pins_cfg(void)
{
	nrf_gpio_cfg(SW_PIN_SEL0, NRF_GPIO_PIN_DIR_OUTPUT, NRF_GPIO_PIN_INPUT_DISCONNECT,
		     NRF_GPIO_PIN_NOPULL, sel_drive, NRF_GPIO_PIN_NOSENSE);
	nrf_gpio_cfg(SW_PIN_SEL1, NRF_GPIO_PIN_DIR_OUTPUT, NRF_GPIO_PIN_INPUT_DISCONNECT,
		     NRF_GPIO_PIN_NOPULL, sel_drive, NRF_GPIO_PIN_NOSENSE);
}

static void gpio_take_pins(uint8_t code)
{
	// Set the level before enabling the outputs so they come up correct
	gpio_write_code(code);
	sel_pins_cfg();
}

// Call with sw_lock held. Gives Mod_Sel0/1 back to GPIO on the held load
static void pattern_stop_locked(void)
{
	/*
	 * The PWM only owns the pins during a burst, and cycling drives them
	 * as GPIO, so there is nothing to hand back; just stop.
	 */
	mode = SW_MODE_STATIC;
}

static void harvest_locked(void)
{
	rf_switch_harvest();
	spdt_level = SPDT_HARVEST_LEVEL;
}

int switch_ctrl_init(void)
{
	int err;

	k_mutex_lock(&sw_lock, K_FOREVER);

	err = rf_switch_init();
	if (err == 0) {
		err = pwm_pattern_init();
	}
	spdt_level = SPDT_HARVEST_LEVEL;
	gpio_take_pins(MOD_CODE_IDLE);
	held_code = MOD_CODE_IDLE;
	mode = SW_MODE_STATIC;

	k_mutex_unlock(&sw_lock);

	return err;
}

void switch_ctrl_harvest(void)
{
	k_mutex_lock(&sw_lock, K_FOREVER);
	pattern_stop_locked();
	harvest_locked();
	k_mutex_unlock(&sw_lock);
}

int switch_ctrl_hold(uint8_t code)
{
	if (code > 3U) {
		return -EINVAL;
	}

	k_mutex_lock(&sw_lock, K_FOREVER);

	pattern_stop_locked();

	// Pick the load first, then route the antenna to it
	gpio_write_code(code);
	held_code = code;
	rf_switch_modulate();
	spdt_level = !SPDT_HARVEST_LEVEL;

	k_mutex_unlock(&sw_lock);

	return 0;
}

int switch_ctrl_spdt_level(uint32_t level)
{
	if (level > 1U) {
		return -EINVAL;
	}

	k_mutex_lock(&sw_lock, K_FOREVER);
	pattern_stop_locked();
	rf_switch_set_level(level);
	spdt_level = level;
	k_mutex_unlock(&sw_lock);

	return 0;
}

int switch_ctrl_cycle_start(void)
{
	k_mutex_lock(&sw_lock, K_FOREVER);

	pattern_stop_locked();

	// Start on 0 degrees, and stay on the SP4T the whole time
	gpio_write_code(MOD_CODE_PHASE_0);
	held_code = MOD_CODE_PHASE_0;
	rf_switch_modulate();
	spdt_level = !SPDT_HARVEST_LEVEL;
	mode = SW_MODE_CYCLE;

	k_mutex_unlock(&sw_lock);

	return 0;
}

int switch_ctrl_pattern_start(const uint8_t *bits, size_t nbits)
{
	int len;
	int err = 0;

	k_mutex_lock(&sw_lock, K_FOREVER);

	// Bursts route the antenna themselves; between them it harvests
	harvest_locked();

	// Each burst starts on the idle code, so GPIO must hold it in between
	held_code = use_grouped ? idle_for_build(use_dsb) : MOD_CODE_IDLE;
	gpio_write_code(held_code);

	if (use_grouped && use_dsb) {
		len = pwm_modulator_build_grouped_dsb_pair(bits, nbits, dsb_line, dsb_other,
							   grp_buf, ARRAY_SIZE(grp_buf) / 2U);
	} else if (use_grouped) {
		len = pwm_modulator_build_grouped(bits, nbits, grp_buf,
						  ARRAY_SIZE(grp_buf) / 2U);
	} else {
		len = pwm_modulator_build(bits, nbits, burst_buf, ARRAY_SIZE(burst_buf));
	}
	if (len < 0) {
		err = len;
	}

	if (err == 0) {
		burst_len = (size_t)len;
		burst_grouped = use_grouped;
		burst_dsb = use_grouped && use_dsb;
		mode = SW_MODE_PATTERN;
	} else {
		pattern_stop_locked();
	}

	k_mutex_unlock(&sw_lock);

	return (err == 0) ? len : err;
}

int switch_ctrl_burst(void)
{
	int err = -EAGAIN;

	k_mutex_lock(&sw_lock, K_FOREVER);

	if (mode == SW_MODE_PATTERN) {
		rf_switch_modulate();
		err = burst_grouped ? pwm_pattern_send_grouped(grp_buf, burst_len)
				    : pwm_pattern_send(burst_buf, burst_len);
		rf_switch_harvest();
	} else if (mode == SW_MODE_CYCLE) {
		held_code = next_code(held_code);
		gpio_write_code(held_code);
		err = 0;
	}

	k_mutex_unlock(&sw_lock);

	return err;
}

/* ---- shell -------------------------------------------------------------- */

static int cmd_harvest(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	switch_ctrl_harvest();
	shell_print(sh, "SPDT on harvest");

	return 0;
}

static int cmd_phase(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t code;

	ARG_UNUSED(argc);

	if (strcmp(argv[1], "0") == 0) {
		code = MOD_CODE_PHASE_0;
	} else if (strcmp(argv[1], "90") == 0) {
		code = MOD_CODE_PHASE_90;
	} else if (strcmp(argv[1], "180") == 0) {
		code = MOD_CODE_PHASE_180;
	} else if (strcmp(argv[1], "270") == 0) {
		code = MOD_CODE_PHASE_270;
	} else {
		shell_error(sh, "phase must be 0, 90, 180 or 270");
		return -EINVAL;
	}

	switch_ctrl_hold(code);
	shell_print(sh, "SPDT on SP4T, holding %s (Mod_Sel1:Mod_Sel0 = %u%u)",
		    code_name(code), (code >> 1) & 1U, code & 1U);

	return 0;
}

static int cmd_code(const struct shell *sh, size_t argc, char **argv)
{
	char *end;
	unsigned long code;

	ARG_UNUSED(argc);

	code = strtoul(argv[1], &end, 0);
	if (*end != '\0' || code > 3U) {
		shell_error(sh, "code must be 0..3 (Mod_Sel1:Mod_Sel0)");
		return -EINVAL;
	}

	switch_ctrl_hold((uint8_t)code);
	shell_print(sh, "SPDT on SP4T, holding code %lu%lu (%s)",
		    (code >> 1) & 1U, code & 1U, code_name((uint8_t)code));

	return 0;
}

static int cmd_spdt(const struct shell *sh, size_t argc, char **argv)
{
	char *end;
	unsigned long level;

	ARG_UNUSED(argc);

	level = strtoul(argv[1], &end, 0);
	if (*end != '\0' || level > 1U) {
		shell_error(sh, "level must be 0 or 1");
		return -EINVAL;
	}

	switch_ctrl_spdt_level((uint32_t)level);
	shell_print(sh, "CTRL_SPDT = %lu (firmware assumes this is %s)", level,
		    spdt_name((uint32_t)level));

	return 0;
}

static int cmd_test(const struct shell *sh, size_t argc, char **argv)
{
	int len;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	len = switch_ctrl_pattern_start(test_bits, 8U * sizeof(test_bits));
	if (len < 0) {
		shell_error(sh, "failed to start (%d); back on harvest", len);
		return len;
	}

	shell_print(sh, "running %u bit test pattern (%d PWM periods); SPDT goes "
		    "to SP4T for each burst", 8U * sizeof(test_bits), len);

	return 0;
}

int switch_ctrl_adv_start(uint8_t bpm)
{
	uint8_t ad[BLE_ADV_DATA_MAX];
	uint8_t pkt[BLE_ADV_PACKET_MAX];
	int ad_len;
	int pkt_len;

	ad_len = ble_adv_hr_data(bpm, ad, sizeof(ad));
	if (ad_len < 0) {
		return ad_len;
	}

	pkt_len = ble_adv_build(adv_addr, ad, (size_t)ad_len, ADV_CHANNEL,
				pkt, sizeof(pkt));
	if (pkt_len < 0) {
		return pkt_len;
	}

	return switch_ctrl_pattern_start(pkt, 8U * (size_t)pkt_len);
}

/*
 * Fixed-length period test: n identical periods of @p top ticks, each with
 * an edge at the start (Mod_Sel0) and one mid-period (Mod_Sel1), then one
 * idle period, played through pwm_pattern_diag(). Shows whether the PWM can
 * play one value per period at that length.
 */
static struct pwm_mod_period top_test_buf[2001];

static int cmd_pwmtop(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long top, n = 200;
	struct pwm_diag d;
	char *end;
	int err;

	top = strtoul(argv[1], &end, 0);
	if (*end != '\0' || top < PWM_MOD_MIN_TOP || top > 0x7FFFU) {
		shell_error(sh, "ticks must be %u..32767", PWM_MOD_MIN_TOP);
		return -EINVAL;
	}
	if (argc > 2) {
		n = strtoul(argv[2], &end, 0);
		if (*end != '\0' || n == 0U || n > ARRAY_SIZE(top_test_buf) - 1U) {
			shell_error(sh, "periods must be 1..%u", ARRAY_SIZE(top_test_buf) - 1U);
			return -EINVAL;
		}
	}

	for (size_t i = 0; i < n; i++) {
		// Sel0: start level alternates (edge at each period start), no mid edge
		// Sel1: edge at top/2, start level alternates so it stays continuous
		uint16_t pol = (i & 1U) ? PWM_MOD_POLARITY_HIGH_FIRST : 0U;

		top_test_buf[i] = (struct pwm_mod_period){
			.sel0 = (uint16_t)(pol ? 0U : PWM_MOD_POLARITY_HIGH_FIRST),
			.sel1 = (uint16_t)(pol | (top / 2U)),
			.unused = PWM_MOD_POLARITY_HIGH_FIRST,
			.top = (uint16_t)top,
		};
	}
	top_test_buf[n] = (struct pwm_mod_period){
		.sel0 = PWM_MOD_POLARITY_HIGH_FIRST, .sel1 = PWM_MOD_POLARITY_HIGH_FIRST,
		.unused = PWM_MOD_POLARITY_HIGH_FIRST, .top = 16U,
	};

	k_mutex_lock(&sw_lock, K_FOREVER);
	err = pwm_pattern_diag(top_test_buf, n + 1U, &d);
	gpio_write_code(held_code);
	k_mutex_unlock(&sw_lock);

	shell_print(sh, "top %lu: %lu+1 values, %u periods by SEQEND0 (%u.%02u periods/value), "
		    "SEQEND0 %u us, expected %lu us (err %d)", top, n,
		    d.periods_at_seqend, (unsigned int)(d.periods_at_seqend / (n + 1U)),
		    (unsigned int)((d.periods_at_seqend * 100U / (n + 1U)) % 100U),
		    d.seqend_cyc / 64U, (n * top + 16U) / 16U, err);

	return 0;
}

// Same as pwmtop, but in the Grouped decoder: 4 bytes per period, fixed top
static uint16_t grp_test_buf[2 * 2001];

static int cmd_pwmgrp(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long top, n = 200;
	struct pwm_diag d;
	char *end;
	int err;

	top = strtoul(argv[1], &end, 0);
	if (*end != '\0' || top < PWM_MOD_MIN_TOP || top > 0x7FFFU) {
		shell_error(sh, "ticks must be %u..32767", PWM_MOD_MIN_TOP);
		return -EINVAL;
	}
	if (argc > 2) {
		n = strtoul(argv[2], &end, 0);
		if (*end != '\0' || n == 0U || n > 2000U) {
			shell_error(sh, "periods must be 1..2000");
			return -EINVAL;
		}
	}

	for (size_t i = 0; i < n; i++) {
		uint16_t pol = (i & 1U) ? PWM_MOD_POLARITY_HIGH_FIRST : 0U;

		// Mod_Sel0: start-level edge every period; Mod_Sel1: edge at top/2
		grp_test_buf[2 * i] = (uint16_t)(pol ? 0U : PWM_MOD_POLARITY_HIGH_FIRST);
		grp_test_buf[2 * i + 1] = (uint16_t)(pol | (top / 2U));
	}
	// Idle period: both lines constant
	grp_test_buf[2 * n] = PWM_MOD_POLARITY_HIGH_FIRST;
	grp_test_buf[2 * n + 1] = PWM_MOD_POLARITY_HIGH_FIRST;

	k_mutex_lock(&sw_lock, K_FOREVER);
	err = pwm_pattern_diag_grouped(grp_test_buf, n + 1U, (uint16_t)top, &d);
	gpio_write_code(held_code);
	k_mutex_unlock(&sw_lock);

	shell_print(sh, "grouped top %lu: %lu+1 values, %u periods by SEQEND0 (%u.%02u periods/value), "
		    "SEQEND0 %u us, expected %lu us (err %d)", top, n,
		    d.periods_at_seqend, (unsigned int)(d.periods_at_seqend / (n + 1U)),
		    (unsigned int)((d.periods_at_seqend * 100U / (n + 1U)) % 100U),
		    d.seqend_cyc / 64U, ((n + 1U) * top) / 16U, err);

	return 0;
}

// Play one burst with event timestamps and a count of PWM periods played
static int cmd_pwmdiag(const struct shell *sh, size_t argc, char **argv)
{
	struct pwm_diag d;
	uint32_t ticks = 0;
	size_t len;
	int err;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	k_mutex_lock(&sw_lock, K_FOREVER);
	if (mode != SW_MODE_PATTERN) {
		k_mutex_unlock(&sw_lock);
		shell_error(sh, "no pattern loaded (run sw adv first)");
		return -EAGAIN;
	}
	len = burst_len;
	if (burst_grouped) {
		ticks = (uint32_t)(len * PWM_MOD_GROUPED_TOP);
	} else {
		for (size_t i = 0; i < len; i++) {
			ticks += burst_buf[i].top;
		}
	}
	rf_switch_modulate();
	err = burst_grouped
		? pwm_pattern_diag_grouped(grp_buf, burst_len, PWM_MOD_GROUPED_TOP, &d)
		: pwm_pattern_diag(burst_buf, burst_len, &d);
	rf_switch_harvest();
	k_mutex_unlock(&sw_lock);

	shell_print(sh, "%s sequence: %u periods, %u ticks = %u.%02u us at 16 MHz (err %d)",
		    burst_grouped ? "grouped" : "waveform", len, ticks, ticks / 16U, (ticks % 16U) * 100U / 16U, err);
	shell_print(sh, "SEQSTARTED0 at %u.%02u us", d.started_cyc / 64U,
		    (d.started_cyc % 64U) * 100U / 64U);
	shell_print(sh, "SEQEND0     at %u.%02u us, %u periods ended", d.seqend_cyc / 64U,
		    (d.seqend_cyc % 64U) * 100U / 64U, d.periods_at_seqend);
	shell_print(sh, "STOPPED     at %u.%02u us, %u periods ended", d.stopped_cyc / 64U,
		    (d.stopped_cyc % 64U) * 100U / 64U, d.periods_at_stop);

	return 0;
}

// Time one burst of the loaded pattern with the 64 MHz DWT cycle counter
static int cmd_burstus(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t t0, t1, ticks = 0;
	size_t len;
	int err;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
	DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

	k_mutex_lock(&sw_lock, K_FOREVER);
	if (mode != SW_MODE_PATTERN) {
		k_mutex_unlock(&sw_lock);
		shell_error(sh, "no pattern loaded (run sw adv first)");
		return -EAGAIN;
	}
	len = burst_len;
	if (burst_grouped) {
		ticks = (uint32_t)(len * PWM_MOD_GROUPED_TOP);
	} else {
		for (size_t i = 0; i < len; i++) {
			ticks += burst_buf[i].top;
		}
	}
	rf_switch_modulate();
	t0 = DWT->CYCCNT;
	err = burst_grouped ? pwm_pattern_send_grouped(grp_buf, burst_len)
			    : pwm_pattern_send(burst_buf, burst_len);
	t1 = DWT->CYCCNT;
	rf_switch_harvest();
	k_mutex_unlock(&sw_lock);

	shell_print(sh, "PWM burst %u periods: %u us measured, %u us of sequence "
		    "at 16 MHz (err %d)", len, (unsigned int)((t1 - t0) / 64U),
		    (unsigned int)(ticks / 16U), err);

	return 0;
}

static int cmd_adv(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t ad[BLE_ADV_DATA_MAX];
	uint8_t pkt[BLE_ADV_PACKET_MAX];
	unsigned long bpm = ADV_DEFAULT_BPM;
	char *end;
	int ad_len;
	int pkt_len;
	int len;

	if (argc > 1) {
		bpm = strtoul(argv[1], &end, 0);
		if (*end != '\0' || bpm > 255U) {
			shell_error(sh, "bpm must be 0..255");
			return -EINVAL;
		}
	}

	ad_len = ble_adv_hr_data((uint8_t)bpm, ad, sizeof(ad));
	if (ad_len < 0) {
		shell_error(sh, "ble_adv_hr_data failed (%d)", ad_len);
		return ad_len;
	}

	pkt_len = ble_adv_build(adv_addr, ad, (size_t)ad_len, ADV_CHANNEL,
				pkt, sizeof(pkt));
	if (pkt_len < 0) {
		shell_error(sh, "ble_adv_build failed (%d)", pkt_len);
		return pkt_len;
	}

	len = switch_ctrl_pattern_start(pkt, 8U * (size_t)pkt_len);
	if (len < 0) {
		shell_error(sh, "failed to start (%d); back on harvest", len);
		return len;
	}

	shell_print(sh, "sending advertising packet: %lu bpm, channel %u, "
		    "%d bytes = %d bits (~%d us on air), %d PWM periods",
		    bpm, ADV_CHANNEL, pkt_len, 8 * pkt_len, 8 * pkt_len, len);
	shell_print(sh, "carrier must be at 2423.6 MHz for the receiver on "
		    "2426 MHz");
	shell_hexdump(sh, pkt, (size_t)pkt_len);

	return 0;
}

static int cmd_cycle(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	switch_ctrl_cycle_start();
	shell_print(sh, "SPDT on SP4T, stepping 0 -> 90 -> 180 -> 270 deg, one "
		    "step per burst period; any other sw command stops it");

	return 0;
}

static int cmd_pwmmode(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		if (strcmp(argv[1], "grp") == 0) {
			use_grouped = true;
			use_dsb = false;
		} else if (strcmp(argv[1], "dsb") == 0) {
			use_grouped = true;
			use_dsb = true;
		} else if (strcmp(argv[1], "wave") == 0) {
			use_grouped = false;
			use_dsb = false;
		} else {
			shell_error(sh, "mode must be grp, dsb or wave");
			return -EINVAL;
		}
	}

	shell_print(sh, "next pattern builds as %s%s",
		    !use_grouped ? "WaveForm four-load SSB" :
		    use_dsb ? "Grouped double-sideband (Mod_Sel0 only, 0/90 deg)" :
			      "Grouped four-load SSB",
		    argc > 1 ? "; re-run sw adv / sw test" : "");

	return 0;
}

static int cmd_period(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long ms;
	char *end;

	if (argc > 1) {
		ms = strtoul(argv[1], &end, 0);
		if (*end != '\0' || switch_ctrl_set_period_ms((uint32_t)ms) != 0) {
			shell_error(sh, "period must be %u..%u ms",
				    SWITCH_CTRL_PERIOD_MIN_MS, SWITCH_CTRL_PERIOD_MAX_MS);
			return -EINVAL;
		}
	}

	shell_print(sh, "burst period %u ms", switch_ctrl_period_ms());

	return 0;
}

static int cmd_dsbpair(const struct shell *sh, size_t argc, char **argv)
{
	static const char *const pair_name[3][2] = {
		{ "0 <-> 90 deg", "270 <-> 180 deg" },	// Mod_Sel0 toggles, Sel1 = 0 / 1
		{ "0 <-> 270 deg", "90 <-> 180 deg" },	// Mod_Sel1 toggles, Sel0 = 0 / 1
		{ "0 <-> 180 deg", "90 <-> 270 deg" },	// both toggle, from 00 / 01
	};
	static const char usage[] =
		"usage: dsbpair <toggling line 0|1, or 2 for both> <other line 0|1>";

	if (argc == 3) {
		char *e1, *e2;
		unsigned long l = strtoul(argv[1], &e1, 0), o = strtoul(argv[2], &e2, 0);

		if (*e1 != '\0' || *e2 != '\0' || l > 2U || o > 1U) {
			shell_error(sh, "%s", usage);
			return -EINVAL;
		}
		dsb_line = (unsigned int)l;
		dsb_other = (unsigned int)o;
	} else if (argc != 1) {
		shell_error(sh, "%s", usage);
		return -EINVAL;
	}

	if (dsb_line == 2U) {
		shell_print(sh, "DSB pair: both lines toggle (diagonal, %s)%s",
			    pair_name[2][dsb_other],
			    argc > 1 ? "; sw pwmmode dsb then sw adv to use it" : "");
	} else {
		shell_print(sh, "DSB pair: Mod_Sel%u toggles, Mod_Sel%u = %u (%s)%s",
			    dsb_line, 1U - dsb_line, dsb_other,
			    pair_name[dsb_line][dsb_other],
			    argc > 1 ? "; sw pwmmode dsb then sw adv to use it" : "");
	}

	return 0;
}

static int cmd_postroll(const struct shell *sh, size_t argc, char **argv)
{
	if (argc == 2) {
		char *end;
		unsigned long n = strtoul(argv[1], &end, 0);

		if (*end != '\0' || pwm_modulator_set_postroll((unsigned int)n) != 0) {
			shell_error(sh, "usage: postroll [0..%u]  (bits, 1 us each)",
				    PWM_MOD_POSTROLL_MAX_BITS);
			return -EINVAL;
		}
	}
	shell_print(sh, "post-roll %u bits (%u us) after the packet%s", pwm_modulator_postroll(),
		    pwm_modulator_postroll(),
		    argc > 1 ? "; rebuild the pattern (sw adv) to use it" : "");
	return 0;
}

static int cmd_preroll(const struct shell *sh, size_t argc, char **argv)
{
	if (argc == 2) {
		char *end;
		unsigned long n = strtoul(argv[1], &end, 0);

		if (*end != '\0' || pwm_modulator_set_preroll((unsigned int)n) != 0) {
			shell_error(sh, "usage: preroll [0..%u]  (bits, 1 us each)",
				    PWM_MOD_PREROLL_MAX_BITS);
			return -EINVAL;
		}
	}
	shell_print(sh, "pre-roll %u bits (%u us) before the packet%s", pwm_modulator_preroll(),
		    pwm_modulator_preroll(),
		    argc > 1 ? "; rebuild the pattern (sw adv) to use it" : "");
	return 0;
}

static int cmd_leadin(const struct shell *sh, size_t argc, char **argv)
{
	if (argc == 2) {
		char *end;
		unsigned long us = strtoul(argv[1], &end, 0);

		if (*end != '\0' || us == 0U ||
		    pwm_modulator_set_dsb_lead_in((uint32_t)us * PWM_MOD_TICKS_PER_BIT) != 0) {
			shell_error(sh, "usage: leadin [1..%u]  (us)",
				    PWM_MOD_LEAD_IN_MAX_TICKS / PWM_MOD_TICKS_PER_BIT);
			return -EINVAL;
		}
	}
	shell_print(sh, "DSB pair lead-in %u us%s",
		    pwm_modulator_dsb_lead_in() / PWM_MOD_TICKS_PER_BIT,
		    argc > 1 ? "; rebuild the pattern (sw adv) to use it" : "");
	return 0;
}

static int cmd_idle(const struct shell *sh, size_t argc, char **argv)
{
	static const char usage[] =
		"usage: idle [0..3 | base]  (code Sel1:Sel0, or each pattern's first code)";

	if (argc == 2) {
		if (strcmp(argv[1], "base") == 0) {
			idle_base = true;
		} else {
			char *end;
			unsigned long c = strtoul(argv[1], &end, 0);

			if (*end != '\0' || c > 3U) {
				shell_error(sh, "%s", usage);
				return -EINVAL;
			}
			idle_base = false;
			pwm_modulator_set_idle((uint8_t)c);
		}
	}
	if (idle_base) {
		shell_print(sh, "Grouped idle code: each pattern's first code%s",
			    argc > 1 ? "; rebuild the pattern (sw adv / sw pairtone) to use it" : "");
	} else {
		shell_print(sh, "Grouped idle code %u%u (%s)%s", (pwm_modulator_idle() >> 1) & 1U,
			    pwm_modulator_idle() & 1U, code_name(pwm_modulator_idle()),
			    argc > 1 ? "; rebuild the pattern (sw adv / sw pairtone) to use it" : "");
	}
	return 0;
}

static int cmd_drive(const struct shell *sh, size_t argc, char **argv)
{
	if (argc == 2) {
		if (strcmp(argv[1], "std") == 0) {
			sel_drive = NRF_GPIO_PIN_S0S1;
		} else if (strcmp(argv[1], "high") == 0) {
			sel_drive = NRF_GPIO_PIN_H0H1;
		} else {
			shell_error(sh, "usage: drive [std|high]");
			return -EINVAL;
		}
		k_mutex_lock(&sw_lock, K_FOREVER);
		sel_pins_cfg();	// PWM and GPIO both use these pin settings
		k_mutex_unlock(&sw_lock);
	}
	shell_print(sh, "Mod_Sel0/1 drive: %s",
		    sel_drive == NRF_GPIO_PIN_H0H1 ? "high (H0H1)" : "standard (S0S1)");
	return 0;
}

static int cmd_pairtone(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long hz;
	char *end;
	int len;

	hz = strtoul(argv[1], &end, 0);
	if (*end != '\0' || hz == 0U || hz > PWM_MOD_CLK_HZ / 6U) {
		shell_error(sh, "hz must be 1..%u", PWM_MOD_CLK_HZ / 6U);
		return -EINVAL;
	}

	k_mutex_lock(&sw_lock, K_FOREVER);
	harvest_locked();
	held_code = idle_for_build(true);
	gpio_write_code(held_code);
	len = pwm_modulator_build_grouped_pair_tone((uint32_t)hz, dsb_line, dsb_other,
						    grp_buf, ARRAY_SIZE(grp_buf) / 2U);
	if (len > 0) {
		burst_len = (size_t)len;
		burst_grouped = true;
		burst_dsb = true;
		mode = SW_MODE_PATTERN;
	}
	k_mutex_unlock(&sw_lock);

	if (len < 0) {
		shell_error(sh, "build failed (%d)", len);
		return len;
	}

	if (dsb_line == 2U) {
		shell_print(sh, "pair tone %lu Hz on both lines (diagonal from %u%u): %d periods (%u us) every %u ms",
			    hz, 0U, dsb_other, len,
			    (unsigned int)(len * PWM_MOD_GROUPED_TOP / 16U), switch_ctrl_period_ms());
	} else {
		shell_print(sh, "pair tone %lu Hz on Mod_Sel%u (Mod_Sel%u = %u): %d periods (%u us) every %u ms",
			    hz, dsb_line, 1U - dsb_line, dsb_other, len,
			    (unsigned int)(len * PWM_MOD_GROUPED_TOP / 16U), switch_ctrl_period_ms());
	}

	return 0;
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	k_mutex_lock(&sw_lock, K_FOREVER);

	if (mode == SW_MODE_PATTERN) {
		shell_print(sh, "pattern: %u PWM period %s burst, SPDT on SP4T only "
			    "during bursts", burst_len,
			    burst_dsb ? "grouped-dsb" : burst_grouped ? "grouped" : "waveform");
	} else if (mode == SW_MODE_CYCLE) {
		shell_print(sh, "cycle: SPDT on SP4T, stepping through the four "
			    "loads, now on %s", code_name(held_code));
	} else {
		shell_print(sh, "static: SPDT on %s (CTRL_SPDT = %u), SP4T on %s "
			    "(Mod_Sel1:Mod_Sel0 = %u%u)", spdt_name(spdt_level),
			    spdt_level, code_name(held_code),
			    (held_code >> 1) & 1U, held_code & 1U);
	}

	k_mutex_unlock(&sw_lock);

	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sw_cmds,
	SHELL_CMD_ARG(harvest, NULL, "SPDT to the rectifier", cmd_harvest, 1, 0),
	SHELL_CMD_ARG(phase, NULL, "Hold a load: phase <0|90|180|270>",
		      cmd_phase, 2, 0),
	SHELL_CMD_ARG(code, NULL, "Hold a raw Mod_Sel1:Mod_Sel0 code: code <0-3>",
		      cmd_code, 2, 0),
	SHELL_CMD_ARG(spdt, NULL, "Drive CTRL_SPDT to a raw level: spdt <0|1>",
		      cmd_spdt, 2, 0),
	SHELL_CMD_ARG(cycle, NULL, "Step through all four loads continuously",
		      cmd_cycle, 1, 0),
	SHELL_CMD_ARG(test, NULL, "Run the modulated test bursts", cmd_test, 1, 0),
	SHELL_CMD_ARG(adv, NULL, "Send a heart-rate advertising packet: adv [bpm]",
		      cmd_adv, 1, 1),
	SHELL_CMD_ARG(period, NULL, "Show or set the gap between bursts: period [ms]",
		      cmd_period, 1, 1),
	SHELL_CMD_ARG(postroll, NULL, "Alternating bits after the packet: postroll [0..16]",
		      cmd_postroll, 1, 1),
	SHELL_CMD_ARG(preroll, NULL, "Alternating bits before the packet: preroll [0..64]",
		      cmd_preroll, 1, 1),
	SHELL_CMD_ARG(leadin, NULL, "DSB pair lead-in before the first bit: leadin [us]",
		      cmd_leadin, 1, 1),
	SHELL_CMD_ARG(idle, NULL, "Idle code between Grouped bursts: idle [0..3 | base]",
		      cmd_idle, 1, 1),
	SHELL_CMD_ARG(drive, NULL, "Select-line drive strength: drive [std|high]",
		      cmd_drive, 1, 1),
	SHELL_CMD_ARG(pairtone, NULL, "Square wave on the sw dsbpair pair: pairtone <hz>",
		      cmd_pairtone, 2, 0),
	SHELL_CMD_ARG(dsbpair, NULL, "Pick the DSB load pair: dsbpair <toggling line 0|1, 2 = both> <other line 0|1>",
		      cmd_dsbpair, 1, 2),
	SHELL_CMD_ARG(pwmmode, NULL, "Show or set how new patterns are built: pwmmode [grp|dsb|wave]",
		      cmd_pwmmode, 1, 1),
	SHELL_CMD_ARG(pwmgrp, NULL, "Fixed-length period test, Grouped decoder: pwmgrp <ticks> [periods]",
		      cmd_pwmgrp, 2, 1),
	SHELL_CMD_ARG(pwmtop, NULL, "Fixed-length PWM period test: pwmtop <ticks> [periods]",
		      cmd_pwmtop, 2, 1),
	SHELL_CMD_ARG(pwmdiag, NULL, "Play one burst with PWM event times and a "
		      "period count", cmd_pwmdiag, 1, 0),
	SHELL_CMD_ARG(burstus, NULL, "Time one burst of the loaded pattern",
		      cmd_burstus, 1, 0),
	SHELL_CMD_ARG(status, NULL, "Show the current switch state", cmd_status, 1, 0),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(sw, &sw_cmds, "RF switch control (SPDT + SP4T)", NULL);

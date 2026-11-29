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
#include "qspi_pattern.h"
#include "spim_pattern.h"
#include "rf_switch.h"

LOG_MODULE_REGISTER(switch_ctrl, LOG_LEVEL_INF);

/*
 * Mod_Sel0/1 are the same pins QSPI uses for IO3/IO2: code bit 0 (Mod_Sel0)
 * on IO3 and bit 1 (Mod_Sel1) on IO2, matching MOD_NIB_SEL*_BIT, so static
 * mode drives the SP4T exactly the way the modulator's bursts do.
 */
#define SW_PIN_SEL0 PIN_QSPI_IO3
#define SW_PIN_SEL1 PIN_QSPI_IO2

BUILD_ASSERT(MOD_NIB_SEL0_BIT == 3U && MOD_NIB_SEL1_BIT == 2U,
	     "static GPIO pins must match the QSPI nibble mapping");

BUILD_ASSERT((SW_PIN_SEL0 >> 5) == (SW_PIN_SEL1 >> 5),
	     "Mod_Sel0/1 must share a GPIO port so both change in one write");

#define SW_PORT ((SW_PIN_SEL0 >> 5) ? NRF_P1 : NRF_P0)
#define SW_SEL0_BIT (SW_PIN_SEL0 & 0x1FU)
#define SW_SEL1_BIT (SW_PIN_SEL1 & 0x1FU)
#define SW_MASK ((1UL << SW_SEL0_BIT) | (1UL << SW_SEL1_BIT))

enum sw_mode {
	SW_MODE_STATIC,
	SW_MODE_PATTERN,
	// SPIM3 streams one select line (Mod_Sel0); Mod_Sel1 held low
	SW_MODE_DSB,
};

/*
 * DSB path: SPIM3 MOSI drives Mod_Sel0, so the switch toggles between the
 * 0 deg (00) and 90 deg (01) loads. Its SCK has to go somewhere; P0.20 (the
 * QSPI IO0 pin) is unconnected on the tag PCB.
 */
#define DSB_SCK_PIN PIN_QSPI_IO0

// SPIM3 bit rate for the DSB path (16 or 32 MHz); "sw dsbrate" changes it
static uint32_t dsb_hz = 16000000U;

// The shell runs in its own thread, so every mode change goes through this
static K_MUTEX_DEFINE(sw_lock);

static enum sw_mode mode = SW_MODE_STATIC;
static uint8_t held_code = MOD_CODE_IDLE;
static uint32_t spdt_level = SPDT_HARVEST_LEVEL;

/*
 * Load cycling: hold each SP4T load in turn for cycle_period_s, driven from
 * the system workqueue. Any other mode change stops it.
 */
static const uint8_t cycle_codes[] = {
	MOD_CODE_PHASE_0, MOD_CODE_PHASE_90,
	MOD_CODE_PHASE_180, MOD_CODE_PHASE_270,
};
static struct k_work_delayable cycle_work;
static bool cycle_active;
static uint32_t cycle_period_s;
static size_t cycle_idx;

// Gap between bursts, read by main() every loop; set from the shell
static atomic_t burst_period_ms = ATOMIC_INIT(SWITCH_CTRL_PERIOD_DEFAULT_MS);

// Switch codes for the current pattern, ready for qspi_pattern_burst()
static uint8_t burst_buf[QSPI_PATTERN_MAX_BURST];

/*
 * QSPI SCK divider for pattern mode. Starts at the divider the burst tables
 * are built for (MOD_SCK_DIV); any other clock plays the same buffer faster
 * or slower, so every output frequency scales by SCK / MOD_SCK_HZ.
 */
static nrf_qspi_frequency_t sck_div = (nrf_qspi_frequency_t)(MOD_SCK_DIV - 1U);
static size_t burst_len;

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

static void gpio_take_pins(uint8_t code)
{
	// Set the level before enabling the outputs so they come up correct
	gpio_write_code(code);
	nrf_gpio_cfg_output(SW_PIN_SEL0);
	nrf_gpio_cfg_output(SW_PIN_SEL1);
}

// Call with sw_lock held. Gives Mod_Sel0/1 back to GPIO on the held load
static void pattern_stop_locked(void)
{
	if (mode == SW_MODE_PATTERN) {
		// nrfx_qspi_uninit() disconnects the pins; GPIO takes them back
		qspi_pattern_stop();
		gpio_take_pins(held_code);
		mode = SW_MODE_STATIC;
	} else if (mode == SW_MODE_DSB) {
		spim_pattern_stop();
		gpio_take_pins(held_code);
		mode = SW_MODE_STATIC;
	}
}

static void harvest_locked(void)
{
	rf_switch_harvest();
	spdt_level = SPDT_HARVEST_LEVEL;
}

// Call with sw_lock held. A handler already running sees the flag and exits
static void cycle_stop_locked(void)
{
	if (cycle_active) {
		cycle_active = false;
		(void)k_work_cancel_delayable(&cycle_work);
	}
}

// Call with sw_lock held. Code must already be checked to be 0..3
static void hold_locked(uint8_t code)
{
	pattern_stop_locked();

	// Pick the load first, then route the antenna to it
	gpio_write_code(code);
	held_code = code;
	rf_switch_modulate();
	spdt_level = !SPDT_HARVEST_LEVEL;
}

static void cycle_handler(struct k_work *work)
{
	uint8_t code;

	ARG_UNUSED(work);

	k_mutex_lock(&sw_lock, K_FOREVER);

	if (cycle_active) {
		code = cycle_codes[cycle_idx];
		hold_locked(code);
		LOG_INF("cycle: holding %s (Mod_Sel1:Mod_Sel0 = %u%u) for %u s",
			code_name(code), (code >> 1) & 1U, code & 1U,
			cycle_period_s);

		cycle_idx = (cycle_idx + 1U) % ARRAY_SIZE(cycle_codes);
		k_work_reschedule(&cycle_work, K_SECONDS(cycle_period_s));
	}

	k_mutex_unlock(&sw_lock);
}

int switch_ctrl_init(void)
{
	int err;

	k_work_init_delayable(&cycle_work, cycle_handler);

	k_mutex_lock(&sw_lock, K_FOREVER);

	err = rf_switch_init();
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
	cycle_stop_locked();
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
	cycle_stop_locked();
	hold_locked(code);
	k_mutex_unlock(&sw_lock);

	return 0;
}

int switch_ctrl_cycle_start(uint32_t period_s)
{
	if (period_s == 0U) {
		return -EINVAL;
	}

	k_mutex_lock(&sw_lock, K_FOREVER);
	cycle_period_s = period_s;
	cycle_idx = 0U;
	cycle_active = true;
	// First load goes on now; the handler reschedules itself from there
	k_work_reschedule(&cycle_work, K_NO_WAIT);
	k_mutex_unlock(&sw_lock);

	return 0;
}

int switch_ctrl_spdt_level(uint32_t level)
{
	if (level > 1U) {
		return -EINVAL;
	}

	k_mutex_lock(&sw_lock, K_FOREVER);
	cycle_stop_locked();
	pattern_stop_locked();
	rf_switch_set_level(level);
	spdt_level = level;
	k_mutex_unlock(&sw_lock);

	return 0;
}

/*
 * Call with sw_lock held, after the new burst has been built into burst_buf
 * (len bytes, or a negative errno from the builder). Hands Mod_Sel0/1 to
 * QSPI and enters pattern mode; on failure leaves the tag in static harvest.
 */
static int pattern_enter_locked(int len)
{
	int err = 0;

	if (mode == SW_MODE_DSB) {
		pattern_stop_locked();
	}

	if (len < 0) {
		err = len;
	} else if (mode != SW_MODE_PATTERN) {
		err = qspi_pattern_init(sck_div);
	}

	if (err == 0) {
		burst_len = (size_t)len;
		mode = SW_MODE_PATTERN;
	} else {
		pattern_stop_locked();
	}

	return (err == 0) ? len : err;
}

int switch_ctrl_pattern_start(const uint8_t *bits, size_t nbits)
{
	int len;

	k_mutex_lock(&sw_lock, K_FOREVER);

	cycle_stop_locked();

	// Bursts route the antenna themselves; between them it harvests
	harvest_locked();

	len = modulator_build(bits, nbits, burst_buf, sizeof(burst_buf));
	len = pattern_enter_locked(len);

	k_mutex_unlock(&sw_lock);

	return len;
}

int switch_ctrl_tone_start(int32_t shift_hz)
{
	int len;

	k_mutex_lock(&sw_lock, K_FOREVER);

	cycle_stop_locked();
	harvest_locked();

	len = modulator_build_tone(shift_hz, burst_buf, sizeof(burst_buf));
	len = pattern_enter_locked(len);

	k_mutex_unlock(&sw_lock);

	return len;
}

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

int switch_ctrl_burst(void)
{
	int err = -EAGAIN;

	k_mutex_lock(&sw_lock, K_FOREVER);

	if (mode == SW_MODE_PATTERN) {
		rf_switch_modulate();
		err = qspi_pattern_burst(burst_buf, burst_len);
		rf_switch_harvest();
	} else if (mode == SW_MODE_DSB) {
		rf_switch_modulate();
		err = spim_pattern_burst(burst_buf, burst_len);
		rf_switch_harvest();
	}

	k_mutex_unlock(&sw_lock);

	return err;
}

/*
 * Call with sw_lock held, after the DSB bitstream is in burst_buf (len bytes
 * or a negative errno). Stops QSPI, parks Mod_Sel1 low, hands Mod_Sel0 to
 * SPIM3 and enters DSB mode; on failure leaves the tag in static harvest.
 */
static int dsb_enter_locked(int len)
{
	int err;

	if (len < 0) {
		pattern_stop_locked();
		return len;
	}

	if (mode != SW_MODE_DSB) {
		pattern_stop_locked();
		// Both lines low (0 deg load); SPIM3 then takes Mod_Sel0
		held_code = MOD_CODE_PHASE_0;
		gpio_take_pins(held_code);
		err = spim_pattern_init(SW_PIN_SEL0, DSB_SCK_PIN, dsb_hz);
		if (err != 0) {
			return err;
		}
		mode = SW_MODE_DSB;
	}

	burst_len = (size_t)len;

	return len;
}

int switch_ctrl_dsb_adv_start(uint8_t bpm)
{
	uint8_t ad[BLE_ADV_DATA_MAX];
	uint8_t pkt[BLE_ADV_PACKET_MAX];
	int ad_len;
	int pkt_len;
	int len;

	ad_len = ble_adv_hr_data(bpm, ad, sizeof(ad));
	if (ad_len < 0) {
		return ad_len;
	}

	pkt_len = ble_adv_build(adv_addr, ad, (size_t)ad_len, ADV_CHANNEL,
				pkt, sizeof(pkt));
	if (pkt_len < 0) {
		return pkt_len;
	}

	k_mutex_lock(&sw_lock, K_FOREVER);
	cycle_stop_locked();
	harvest_locked();
	len = modulator_build_dsb(pkt, 8U * (size_t)pkt_len, dsb_hz, burst_buf,
				  MIN(sizeof(burst_buf), SPIM_PATTERN_MAX_BURST));
	len = dsb_enter_locked(len);
	k_mutex_unlock(&sw_lock);

	return len;
}

int switch_ctrl_dsb_tone_start(uint32_t hz)
{
	int len;

	k_mutex_lock(&sw_lock, K_FOREVER);
	cycle_stop_locked();
	harvest_locked();
	len = modulator_build_dsb_tone(hz, dsb_hz, burst_buf,
				       MIN(sizeof(burst_buf), SPIM_PATTERN_MAX_BURST));
	len = dsb_enter_locked(len);
	k_mutex_unlock(&sw_lock);

	return len;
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

	shell_print(sh, "running %u bit test pattern (%d bytes); SPDT goes to "
		    "SP4T for each burst", 8U * sizeof(test_bits), len);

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
		    "%d bytes = %d bits (~%d us on air), %d byte burst",
		    bpm, ADV_CHANNEL, pkt_len, 8 * pkt_len, 8 * pkt_len, len);
	shell_print(sh, "carrier must be at 2423.6 MHz for the receiver on "
		    "2426 MHz");
	shell_hexdump(sh, pkt, (size_t)pkt_len);

	return 0;
}

static int cmd_tone(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long freq = MOD_SHIFT_HZ;
	bool down = false;
	char *end;
	int32_t shift;
	int len;

	if (argc > 1) {
		freq = strtoul(argv[1], &end, 0);
		if (*end != '\0' || freq == 0U || freq > MOD_TONE_MAX_HZ) {
			shell_error(sh, "freq must be 1..%u Hz", MOD_TONE_MAX_HZ);
			return -EINVAL;
		}
	}

	if (argc > 2) {
		if (strcmp(argv[2], "down") == 0) {
			down = true;
		} else if (strcmp(argv[2], "up") != 0) {
			shell_error(sh, "direction must be up or down");
			return -EINVAL;
		}
	}

	shift = down ? -(int32_t)freq : (int32_t)freq;

	len = switch_ctrl_tone_start(shift);
	if (len < 0) {
		shell_error(sh, "failed to start (%d); back on harvest", len);
		return len;
	}

	shell_print(sh, "SSB tone: carrier %c %lu Hz (%s, %s), %d byte bursts "
		    "(%u us) every %u ms", down ? '-' : '+', freq,
		    down ? "lower sideband" : "upper sideband",
		    down ? "0 -> 270 -> 180 -> 90" : "0 -> 90 -> 180 -> 270",
		    len, (unsigned int)((2ULL * len * 1000000ULL) / MOD_SCK_HZ),
		    switch_ctrl_period_ms());
	// Fixed point: no float printf in this build
	uint32_t centi = (uint32_t)((100ULL * MOD_SCK_HZ) / (4ULL * freq));

	shell_print(sh, "%u.%02u ticks per load; image at carrier %c %lu Hz "
		    "should be suppressed", centi / 100U, centi % 100U,
		    down ? '+' : '-', freq);

	return 0;
}

static int cmd_period(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long ms;
	char *end;

	if (argc < 2) {
		shell_print(sh, "burst period %u ms", switch_ctrl_period_ms());
		return 0;
	}

	ms = strtoul(argv[1], &end, 0);
	if (*end != '\0' || switch_ctrl_set_period_ms((uint32_t)ms) != 0) {
		shell_error(sh, "period must be %u..%u ms",
			    SWITCH_CTRL_PERIOD_MIN_MS, SWITCH_CTRL_PERIOD_MAX_MS);
		return -EINVAL;
	}

	shell_print(sh, "burst period %lu ms", ms);

	return 0;
}

static int cmd_cycle(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long period_s = SWITCH_CTRL_CYCLE_DEFAULT_S;
	char *end;

	if (argc > 1) {
		period_s = strtoul(argv[1], &end, 0);
		if (*end != '\0' || period_s == 0U || period_s > 86400U) {
			shell_error(sh, "seconds must be 1..86400");
			return -EINVAL;
		}
	}

	switch_ctrl_cycle_start((uint32_t)period_s);
	shell_print(sh, "cycling 0 -> 90 -> 180 -> 270 deg, %lu s per load; "
		    "any other sw command stops it", period_s);

	return 0;
}

// Time one burst of the loaded pattern with the 64 MHz DWT cycle counter
static int cmd_burstus(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t t0, t1;
	size_t len;
	int err;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
	DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

	k_mutex_lock(&sw_lock, K_FOREVER);
	if (mode == SW_MODE_DSB) {
		len = burst_len;
		rf_switch_modulate();
		t0 = DWT->CYCCNT;
		err = spim_pattern_burst(burst_buf, burst_len);
		t1 = DWT->CYCCNT;
		rf_switch_harvest();
		k_mutex_unlock(&sw_lock);
		shell_print(sh, "DSB burst %u bytes: %u us measured, %u us of bits at "
			    "%u Hz (err %d)", len, (unsigned int)((t1 - t0) / 64U),
			    (unsigned int)((8ULL * len * 1000000ULL) / dsb_hz),
			    dsb_hz, err);
		return 0;
	}
	if (mode != SW_MODE_PATTERN) {
		k_mutex_unlock(&sw_lock);
		shell_error(sh, "no pattern loaded (run sw tone / sw adv first)");
		return -EAGAIN;
	}
	len = burst_len;
	rf_switch_modulate();
	t0 = DWT->CYCCNT;
	err = qspi_pattern_burst(burst_buf, burst_len);
	t1 = DWT->CYCCNT;
	rf_switch_harvest();
	k_mutex_unlock(&sw_lock);

	shell_print(sh, "burst %u bytes: %u us measured, %u us of payload at %u Hz "
		    "(err %d, %u pages of 256 B)", len,
		    (unsigned int)((t1 - t0) / 64U),
		    (unsigned int)((2ULL * len * 1000000ULL) / qspi_pattern_sck_hz(sck_div)),
		    qspi_pattern_sck_hz(sck_div), err, (unsigned int)((len + 255U) / 256U));

	return 0;
}

static int cmd_sck(const struct shell *sh, size_t argc, char **argv)
{
	int err = 0;

	if (argc > 1) {
		char *end;
		unsigned long div = strtoul(argv[1], &end, 0);

		if (*end != '\0' || div < 1U || div > 16U) {
			shell_error(sh, "divider must be 1..16 (SCK = 32 MHz / div)");
			return -EINVAL;
		}

		k_mutex_lock(&sw_lock, K_FOREVER);
		sck_div = (nrf_qspi_frequency_t)(div - 1U);
		if (mode == SW_MODE_PATTERN) {
			err = qspi_pattern_set_freq(sck_div);
		}
		k_mutex_unlock(&sw_lock);

		if (err != 0) {
			shell_error(sh, "set_freq failed (%d)", err);
			return err;
		}
	}

	shell_print(sh, "QSPI SCK %u Hz (div %u); tables built for %u Hz, so "
		    "output frequencies are x%u/%u", qspi_pattern_sck_hz(sck_div),
		    (unsigned int)sck_div + 1U, MOD_SCK_HZ, (unsigned int)MOD_SCK_DIV,
		    (unsigned int)sck_div + 1U);

	return 0;
}

static int cmd_order(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t codes[4];

	if (argc == 5) {
		for (size_t i = 0; i < 4U; i++) {
			char *end;
			unsigned long c = strtoul(argv[1 + i], &end, 0);

			if (*end != '\0' || c > 3U) {
				shell_error(sh, "codes must be 0..3");
				return -EINVAL;
			}
			codes[i] = (uint8_t)c;
		}

		if (modulator_set_order(codes) != 0) {
			shell_error(sh, "codes must be 4 distinct values 0..3");
			return -EINVAL;
		}
	} else if (argc != 1) {
		shell_error(sh, "usage: sw order [c0 c90 c180 c270]");
		return -EINVAL;
	}

	modulator_get_order(codes);
	shell_print(sh, "rotation order (Mod_Sel1:Mod_Sel0): %u -> %u -> %u -> %u",
		    codes[0], codes[1], codes[2], codes[3]);
	if (argc == 5) {
		shell_print(sh, "re-run sw tone / sw adv to rebuild the burst");
	}

	return 0;
}

static int cmd_dsbadv(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long bpm = ADV_DEFAULT_BPM;
	char *end;
	int len;

	if (argc > 1) {
		bpm = strtoul(argv[1], &end, 0);
		if (*end != '\0' || bpm > 255U) {
			shell_error(sh, "bpm must be 0..255");
			return -EINVAL;
		}
	}

	len = switch_ctrl_dsb_adv_start((uint8_t)bpm);
	if (len < 0) {
		shell_error(sh, "failed to start (%d); back on harvest", len);
		return len;
	}

	shell_print(sh, "DSB adv packet: %lu bpm, ch %u, %d byte SPIM3 burst "
		    "(%u us) every %u ms; copies at carrier +/-2.4 MHz", bpm,
		    ADV_CHANNEL, len,
		    (unsigned int)((8ULL * len * 1000000ULL) / dsb_hz),
		    switch_ctrl_period_ms());

	return 0;
}

static int cmd_dsbtone(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long hz = MOD_SHIFT_HZ;
	char *end;
	int len;

	if (argc > 1) {
		hz = strtoul(argv[1], &end, 0);
		if (*end != '\0' || hz == 0U || hz > dsb_hz / 2U) {
			shell_error(sh, "hz must be 1..%u", dsb_hz / 2U);
			return -EINVAL;
		}
	}

	len = switch_ctrl_dsb_tone_start((uint32_t)hz);
	if (len < 0) {
		shell_error(sh, "failed to start (%d); back on harvest", len);
		return len;
	}

	shell_print(sh, "DSB tone: Mod_Sel0 square wave at %lu Hz, %d byte bursts "
		    "(%u us); sidebands at carrier +/-%lu Hz", hz, len,
		    (unsigned int)((8ULL * len * 1000000ULL) / dsb_hz), hz);

	return 0;
}

static int cmd_dsbrate(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		char *end;
		unsigned long mhz = strtoul(argv[1], &end, 0);

		if (*end != '\0' || (mhz != 16U && mhz != 32U)) {
			shell_error(sh, "rate must be 16 or 32 (MHz)");
			return -EINVAL;
		}

		// The loaded burst was built for the old rate: drop it
		k_mutex_lock(&sw_lock, K_FOREVER);
		if (mode == SW_MODE_DSB) {
			pattern_stop_locked();
			harvest_locked();
		}
		dsb_hz = mhz * 1000000U;
		k_mutex_unlock(&sw_lock);
	}

	shell_print(sh, "DSB SPIM3 rate %u MHz (%u ticks per BLE bit)%s",
		    dsb_hz / 1000000U, dsb_hz / 1000000U,
		    argc > 1 ? "; re-run sw dsbadv / sw dsbtone" : "");

	return 0;
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	k_mutex_lock(&sw_lock, K_FOREVER);

	if (cycle_active) {
		shell_print(sh, "cycle: on %s (Mod_Sel1:Mod_Sel0 = %u%u), %u s per "
			    "load, SPDT on SP4T", code_name(held_code),
			    (held_code >> 1) & 1U, held_code & 1U,
			    cycle_period_s);
	} else if (mode == SW_MODE_PATTERN) {
		shell_print(sh, "pattern: %u byte burst, SPDT on SP4T only during "
			    "bursts", burst_len);
	} else if (mode == SW_MODE_DSB) {
		shell_print(sh, "dsb: %u byte SPIM3 burst on Mod_Sel0 (0/90 deg), "
			    "Mod_Sel1 low, %u MHz, SPDT on SP4T only during bursts",
			    burst_len, dsb_hz / 1000000U);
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
	SHELL_CMD_ARG(test, NULL, "Run the modulated test bursts", cmd_test, 1, 0),
	SHELL_CMD_ARG(adv, NULL, "Send a heart-rate advertising packet: adv [bpm]",
		      cmd_adv, 1, 1),
	SHELL_CMD_ARG(tone, NULL,
		      "Unmodulated SSB frequency shift: tone [freq_hz] [up|down]",
		      cmd_tone, 1, 2),
	SHELL_CMD_ARG(period, NULL, "Show or set the gap between bursts: "
		      "period [ms]", cmd_period, 1, 1),
	SHELL_CMD_ARG(cycle, NULL, "Rotate through all 4 loads: cycle [seconds]",
		      cmd_cycle, 1, 1),
	SHELL_CMD_ARG(dsbadv, NULL, "Send the adv packet on one line via SPIM3 "
		      "(double sideband): dsbadv [bpm]", cmd_dsbadv, 1, 1),
	SHELL_CMD_ARG(dsbtone, NULL, "Single-line square wave via SPIM3: "
		      "dsbtone [hz]", cmd_dsbtone, 1, 1),
	SHELL_CMD_ARG(dsbrate, NULL, "Show or set the DSB SPIM3 rate: dsbrate [16|32]",
		      cmd_dsbrate, 1, 1),
	SHELL_CMD_ARG(burstus, NULL, "Time one burst of the loaded pattern",
		      cmd_burstus, 1, 0),
	SHELL_CMD_ARG(sck, NULL, "Show or set the QSPI clock divider (scales all "
		      "output frequencies): sck [1-16]", cmd_sck, 1, 1),
	SHELL_CMD_ARG(order, NULL, "Show or set the rotation's SP4T code order: "
		      "order [c0 c90 c180 c270]", cmd_order, 1, 4),
	SHELL_CMD_ARG(status, NULL, "Show the current switch state", cmd_status, 1, 0),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(sw, &sw_cmds, "RF switch control (SPDT + SP4T)", NULL);

#include "pwm_pattern.h"

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <hal/nrf_pwm.h>
#include <hal/nrf_timer.h>
#include <hal/nrf_ppi.h>

#include "board_pins.h"
#include "hfxo.h"

LOG_MODULE_REGISTER(pwm_pattern, LOG_LEVEL_INF);

#define PWM_REG NRF_PWM1

/*
 * Mod_Sel0 (code bit 0) is wired to P0.23 (QSPI IO3) and Mod_Sel1 (bit 1) to
 * P0.22 (IO2). Swapping them reverses the Gray rotation and puts the packet
 * on the wrong sideband (carrier - 2.4 MHz).
 */
#define PWM_PIN_SEL0 PIN_QSPI_IO3
#define PWM_PIN_SEL1 PIN_QSPI_IO2

// SEQ[0].CNT is 15 bits of half-words, four per period
#define PWM_MAX_PERIODS (0x7FFFU / 4U)

// A full packet takes ~380 us; anything past this means the PWM is stuck
#define PWM_STOP_TIMEOUT_US 10000U

static const uint32_t pins_none[NRF_PWM_CHANNEL_COUNT] = {
	NRF_PWM_PIN_NOT_CONNECTED, NRF_PWM_PIN_NOT_CONNECTED,
	NRF_PWM_PIN_NOT_CONNECTED, NRF_PWM_PIN_NOT_CONNECTED,
};

BUILD_ASSERT(sizeof(struct pwm_mod_period) == sizeof(nrf_pwm_values_wave_form_t),
	     "pwm_mod_period must match the WaveForm layout");

int pwm_pattern_init(void)
{
	// The PWM's 16 MHz comes off HFCLK; without the crystal it is the RC's
	return hfxo_request();
}

int pwm_pattern_send(const struct pwm_mod_period *seq, size_t count)
{
	const uint32_t pins[NRF_PWM_CHANNEL_COUNT] = {
		PWM_PIN_SEL0,
		PWM_PIN_SEL1,
		NRF_PWM_PIN_NOT_CONNECTED,
		NRF_PWM_PIN_NOT_CONNECTED,
	};
	int err = 0;

	if (count == 0U || count > PWM_MAX_PERIODS) {
		return -EINVAL;
	}

	nrf_pwm_pins_set(PWM_REG, pins);
	nrf_pwm_enable(PWM_REG);

	// COUNTERTOP here is a placeholder: WaveForm mode sets it per period
	nrf_pwm_configure(PWM_REG, NRF_PWM_CLK_16MHz, NRF_PWM_MODE_UP,
			  PWM_MOD_MIN_TOP);
	nrf_pwm_decoder_set(PWM_REG, NRF_PWM_LOAD_WAVE_FORM, NRF_PWM_STEP_AUTO);

	nrf_pwm_seq_ptr_set(PWM_REG, 0, (const uint16_t *)seq);
	nrf_pwm_seq_cnt_set(PWM_REG, 0, (uint16_t)(count * 4U));
	nrf_pwm_seq_refresh_set(PWM_REG, 0, 0);
	nrf_pwm_seq_end_delay_set(PWM_REG, 0, 0);
	nrf_pwm_loop_set(PWM_REG, 0);

	/*
	 * Stop at the end of the period playing when the last value has been
	 * read. That last value is a constant idle period, so wherever the stop
	 * lands the lines are already on the idle code.
	 */
	nrf_pwm_shorts_set(PWM_REG, NRF_PWM_SHORT_SEQEND0_STOP_MASK);

	nrf_pwm_event_clear(PWM_REG, NRF_PWM_EVENT_STOPPED);
	nrf_pwm_event_clear(PWM_REG, NRF_PWM_EVENT_SEQEND0);
	nrf_pwm_task_trigger(PWM_REG, NRF_PWM_TASK_SEQSTART0);

	for (unsigned int us = 0; !nrf_pwm_event_check(PWM_REG, NRF_PWM_EVENT_STOPPED); us++) {
		if (us >= PWM_STOP_TIMEOUT_US) {
			nrf_pwm_task_trigger(PWM_REG, NRF_PWM_TASK_STOP);
			LOG_ERR("PWM did not stop");
			err = -ETIMEDOUT;
			break;
		}
		k_busy_wait(1);
	}

	// Give the pins back to GPIO, which holds the idle code
	nrf_pwm_disable(PWM_REG);
	nrf_pwm_pins_set(PWM_REG, pins_none);

	return err;
}

/*
 * Diagnostic version of pwm_pattern_send(): same setup and stop, but polls
 * the PWM events itself and timestamps them with the DWT cycle counter, and
 * counts the PWM periods actually played (PWMPERIODEND -> PPI -> TIMER2 in
 * counter mode). Bench use only: TIMER2 and PPI channel 18 are borrowed.
 */
#define DIAG_TIMER NRF_TIMER2
#define DIAG_PPI_CH NRF_PPI_CHANNEL18

static int diag_run(const uint16_t *vals, size_t halfwords, nrf_pwm_dec_load_t load,
		    uint16_t top, const uint32_t pins[NRF_PWM_CHANNEL_COUNT],
		    struct pwm_diag *d)
{
	uint32_t t0, now, limit;
	unsigned int key;
	int err = 0;

	if (halfwords == 0U || halfwords > 0x7FFFU) {
		return -EINVAL;
	}

	*d = (struct pwm_diag){0};
	CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
	DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

	// Period counter
	nrf_timer_task_trigger(DIAG_TIMER, NRF_TIMER_TASK_STOP);
	nrf_timer_mode_set(DIAG_TIMER, NRF_TIMER_MODE_COUNTER);
	nrf_timer_bit_width_set(DIAG_TIMER, NRF_TIMER_BIT_WIDTH_32);
	nrf_timer_task_trigger(DIAG_TIMER, NRF_TIMER_TASK_CLEAR);
	nrf_timer_task_trigger(DIAG_TIMER, NRF_TIMER_TASK_START);
	nrf_ppi_channel_endpoint_setup(NRF_PPI, DIAG_PPI_CH,
		nrf_pwm_event_address_get(PWM_REG, NRF_PWM_EVENT_PWMPERIODEND),
		nrf_timer_task_address_get(DIAG_TIMER, NRF_TIMER_TASK_COUNT));
	nrf_ppi_channel_enable(NRF_PPI, DIAG_PPI_CH);

	nrf_pwm_pins_set(PWM_REG, pins);
	nrf_pwm_enable(PWM_REG);
	nrf_pwm_configure(PWM_REG, NRF_PWM_CLK_16MHz, NRF_PWM_MODE_UP, top);
	nrf_pwm_decoder_set(PWM_REG, load, NRF_PWM_STEP_AUTO);
	nrf_pwm_seq_ptr_set(PWM_REG, 0, vals);
	nrf_pwm_seq_cnt_set(PWM_REG, 0, (uint16_t)halfwords);
	nrf_pwm_seq_refresh_set(PWM_REG, 0, 0);
	nrf_pwm_seq_end_delay_set(PWM_REG, 0, 0);
	nrf_pwm_loop_set(PWM_REG, 0);
	nrf_pwm_shorts_set(PWM_REG, NRF_PWM_SHORT_SEQEND0_STOP_MASK);

	nrf_pwm_event_clear(PWM_REG, NRF_PWM_EVENT_STOPPED);
	nrf_pwm_event_clear(PWM_REG, NRF_PWM_EVENT_SEQEND0);
	nrf_pwm_event_clear(PWM_REG, NRF_PWM_EVENT_SEQSTARTED0);
	nrf_pwm_event_clear(PWM_REG, NRF_PWM_EVENT_PWMPERIODEND);

	// Interrupts off so the polling loop sees every event promptly
	key = irq_lock();
	limit = PWM_STOP_TIMEOUT_US * 64U;
	t0 = DWT->CYCCNT;
	nrf_pwm_task_trigger(PWM_REG, NRF_PWM_TASK_SEQSTART0);

	for (;;) {
		now = DWT->CYCCNT - t0;
		if (d->started_cyc == 0U &&
		    nrf_pwm_event_check(PWM_REG, NRF_PWM_EVENT_SEQSTARTED0)) {
			d->started_cyc = now;
		}
		if (d->seqend_cyc == 0U &&
		    nrf_pwm_event_check(PWM_REG, NRF_PWM_EVENT_SEQEND0)) {
			d->seqend_cyc = now;
			nrf_timer_task_trigger(DIAG_TIMER, nrf_timer_capture_task_get(0));
		}
		if (nrf_pwm_event_check(PWM_REG, NRF_PWM_EVENT_STOPPED)) {
			d->stopped_cyc = now;
			nrf_timer_task_trigger(DIAG_TIMER, nrf_timer_capture_task_get(1));
			break;
		}
		if (now > limit) {
			nrf_pwm_task_trigger(PWM_REG, NRF_PWM_TASK_STOP);
			err = -ETIMEDOUT;
			break;
		}
	}
	irq_unlock(key);

	d->periods_at_seqend = nrf_timer_cc_get(DIAG_TIMER, NRF_TIMER_CC_CHANNEL0);
	d->periods_at_stop = nrf_timer_cc_get(DIAG_TIMER, NRF_TIMER_CC_CHANNEL1);

	nrf_ppi_channel_disable(NRF_PPI, DIAG_PPI_CH);
	nrf_timer_task_trigger(DIAG_TIMER, NRF_TIMER_TASK_STOP);

	nrf_pwm_disable(PWM_REG);
	nrf_pwm_pins_set(PWM_REG, pins_none);

	return err;
}

int pwm_pattern_diag(const struct pwm_mod_period *seq, size_t count,
		     struct pwm_diag *d)
{
	const uint32_t pins[NRF_PWM_CHANNEL_COUNT] = {
		PWM_PIN_SEL0, PWM_PIN_SEL1,
		NRF_PWM_PIN_NOT_CONNECTED, NRF_PWM_PIN_NOT_CONNECTED,
	};

	if (count == 0U || count > PWM_MAX_PERIODS) {
		return -EINVAL;
	}

	// COUNTERTOP here is a placeholder: WaveForm mode sets it per period
	return diag_run((const uint16_t *)seq, count * 4U, NRF_PWM_LOAD_WAVE_FORM,
			PWM_MOD_MIN_TOP, pins, d);
}

int pwm_pattern_diag_grouped(const uint16_t *vals, size_t periods, uint16_t top,
			     struct pwm_diag *d)
{
	// Grouped: value 0 -> channels 0+1, value 1 -> channels 2+3
	const uint32_t pins[NRF_PWM_CHANNEL_COUNT] = {
		PWM_PIN_SEL0, NRF_PWM_PIN_NOT_CONNECTED,
		PWM_PIN_SEL1, NRF_PWM_PIN_NOT_CONNECTED,
	};

	if (periods == 0U || periods > 0x7FFFU / 2U) {
		return -EINVAL;
	}

	return diag_run(vals, periods * 2U, NRF_PWM_LOAD_GROUPED, top, pins, d);
}

int pwm_pattern_send_grouped(const uint16_t *vals, size_t periods)
{
	// Grouped: value 0 -> channels 0+1 (Mod_Sel0 on 0), value 1 -> 2+3 (Mod_Sel1 on 2)
	const uint32_t pins[NRF_PWM_CHANNEL_COUNT] = {
		PWM_PIN_SEL0, NRF_PWM_PIN_NOT_CONNECTED,
		PWM_PIN_SEL1, NRF_PWM_PIN_NOT_CONNECTED,
	};
	int err = 0;

	if (periods == 0U || periods > 0x7FFFU / 2U) {
		return -EINVAL;
	}

	nrf_pwm_pins_set(PWM_REG, pins);
	nrf_pwm_enable(PWM_REG);
	nrf_pwm_configure(PWM_REG, NRF_PWM_CLK_16MHz, NRF_PWM_MODE_UP,
			  PWM_MOD_GROUPED_TOP);
	nrf_pwm_decoder_set(PWM_REG, NRF_PWM_LOAD_GROUPED, NRF_PWM_STEP_AUTO);
	nrf_pwm_seq_ptr_set(PWM_REG, 0, vals);
	nrf_pwm_seq_cnt_set(PWM_REG, 0, (uint16_t)(periods * 2U));
	nrf_pwm_seq_refresh_set(PWM_REG, 0, 0);
	nrf_pwm_seq_end_delay_set(PWM_REG, 0, 0);
	nrf_pwm_loop_set(PWM_REG, 0);
	// The last period is constant idle, so stopping after it is clean
	nrf_pwm_shorts_set(PWM_REG, NRF_PWM_SHORT_SEQEND0_STOP_MASK);

	nrf_pwm_event_clear(PWM_REG, NRF_PWM_EVENT_STOPPED);
	nrf_pwm_event_clear(PWM_REG, NRF_PWM_EVENT_SEQEND0);
	nrf_pwm_task_trigger(PWM_REG, NRF_PWM_TASK_SEQSTART0);

	for (unsigned int us = 0; !nrf_pwm_event_check(PWM_REG, NRF_PWM_EVENT_STOPPED); us++) {
		if (us >= PWM_STOP_TIMEOUT_US) {
			nrf_pwm_task_trigger(PWM_REG, NRF_PWM_TASK_STOP);
			LOG_ERR("PWM did not stop");
			err = -ETIMEDOUT;
			break;
		}
		k_busy_wait(1);
	}

	nrf_pwm_disable(PWM_REG);
	nrf_pwm_pins_set(PWM_REG, pins_none);

	return err;
}

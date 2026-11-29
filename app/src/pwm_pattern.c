#include "pwm_pattern.h"

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <hal/nrf_pwm.h>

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

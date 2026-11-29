/*
 * Capstone framework: nRF52840 DK
 *
 * PWM1 drives the SP4T (Mod_Sel0/1) from an EasyDMA sequence built by
 * pwm_modulator.c, two switch steps per PWM period at 16 MHz. (QSPI was
 * dropped because it splits every write into 256/512-byte flash pages.)
 * The SPDT keeps the antenna on the rectifier except for the duration of
 * each burst.
 *
 * Boots in harvest. Use the shell ("sw" + Tab) to hold
 * a reflect load, run the scope test pattern, or send a real advertising
 * packet; see switch_ctrl.h.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "switch_ctrl.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

/* 10 ms between bursts keeps the scope easy to trigger, and is an ordinary
 * advertising interval for a phone to pick up.
 */
#define BURST_PERIOD_MS 10U

/*
 * Nonzero: boot straight into sending the heart-rate advertising packet, so
 * an over-the-air test keeps running across resets and without the debugger.
 */
#define BOOT_ADV 1
#define BOOT_ADV_BPM 72U

int main(void)
{
	int err;

	err = switch_ctrl_init();
	if (err != 0) {
		LOG_ERR("switch_ctrl_init failed (%d)", err);
		return err;
	}

	if (BOOT_ADV) {
		err = switch_ctrl_adv_start(BOOT_ADV_BPM);
		if (err < 0) {
			LOG_ERR("boot adv failed (%d)", err);
		} else {
			LOG_INF("sending adv packet (%u bpm, ch 38), %d PWM periods "
				"every %u ms", BOOT_ADV_BPM, err, BURST_PERIOD_MS);
		}
	} else {
		LOG_INF("SPDT on harvest; \"sw test\" or \"sw adv\" starts bursts "
			"every %u ms", BURST_PERIOD_MS);
	}

	while (true) {
		// -EAGAIN just means a static state is being held
		err = switch_ctrl_burst();
		if (err != 0 && err != -EAGAIN) {
			LOG_ERR("burst failed (%d); back to harvest", err);
			switch_ctrl_harvest();
		}

		k_msleep(BURST_PERIOD_MS);
	}

	return 0;
}

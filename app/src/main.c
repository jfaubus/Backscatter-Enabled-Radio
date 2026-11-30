/*
 * Capstone framework: nRF52840 DK
 *
 * PWM1 drives the SP4T (Mod_Sel0/1) from an EasyDMA sequence built by
 * pwm_modulator.c: Grouped decoder, fixed 4-tick (250 ns) periods at 16 MHz,
 * up to two switch steps per period. The SPDT keeps the antenna on the
 * rectifier except for the duration of each burst.
 *
 * Boots straight into sending the heart-rate advertising packet (BOOT_ADV).
 * Use the shell ("sw" + Tab) to hold a reflect load, run the scope test
 * pattern, or change how the packet is built and sent; see switch_ctrl.h.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "switch_ctrl.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

// Gap between bursts at boot; "sw period" changes it at runtime
#define BOOT_PERIOD_MS 1U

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

	(void)switch_ctrl_set_period_ms(BOOT_PERIOD_MS);

	if (BOOT_ADV) {
		err = switch_ctrl_adv_start(BOOT_ADV_BPM);
		if (err < 0) {
			LOG_ERR("boot adv failed (%d)", err);
		} else {
			LOG_INF("sending adv packet (%u bpm, ch 38), %d PWM periods "
				"every %u ms", BOOT_ADV_BPM, err, switch_ctrl_period_ms());
		}
	} else {
		LOG_INF("SPDT on harvest; \"sw test\" or \"sw adv\" starts bursts "
			"every %u ms", switch_ctrl_period_ms());
	}

	while (true) {
		// -EAGAIN just means a static state is being held
		err = switch_ctrl_burst();
		if (err != 0 && err != -EAGAIN) {
			LOG_ERR("burst failed (%d); back to harvest", err);
			switch_ctrl_harvest();
		}

		if (switch_ctrl_period_ms() == 0U) {
			// Back-to-back: one tick (~30 us) is enough for the shell
			k_usleep(30);
		} else {
			k_msleep(switch_ctrl_period_ms());
		}
	}

	return 0;
}

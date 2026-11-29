/*
 * Capstone framework: nRF52840 DK
 *
 * QSPI driven directly by nrfx as a 4-bit-wide pattern generator at the
 * fastest clock the chip has (SCK up to 32 MHz off HFCLK128M), fed with
 * SP4T switch codes from the modulator. The SPDT keeps the antenna on the
 * rectifier except for the duration of each burst.
 *
 * Boots straight into an unmodulated SSB tone (BOOT_TONE_HZ, BOOT_PERIOD_MS)
 * so the tag can sit on the spectrum-analyzer bench with no debugger
 * attached. Use the shell ("sw" + Tab) to change the tone, cycle the loads,
 * hold one load, run the scope test pattern, or send a real advertising
 * packet; see switch_ctrl.h.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "switch_ctrl.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

/*
 * Tone the tag comes up on: carrier - 4 MHz (lower sideband). 4 MHz is
 * exactly 2 SCK ticks per load, so there is no 3/4-tick jitter. Negative
 * means the rotation runs 0 -> 270 -> 180 -> 90.
 */
#define BOOT_TONE_HZ (-4000000)

// 1 ms between 512 us bursts: ~34% duty cycle, dense on max-hold
#define BOOT_PERIOD_MS 1U

/*
 * Nonzero: boot into "sw cycle" instead of the tone, holding each SP4T load
 * (0 -> 90 -> 180 -> 270 deg) for this many seconds. 0 restores the tone.
 */
#define BOOT_CYCLE_S 30U

/*
 * Nonzero: boot straight into sending the heart-rate advertising packet
 * (BOOT_ADV_BPM, channel 38), so the over-the-air test keeps running across
 * resets and without the debugger. Takes priority over BOOT_CYCLE_S.
 */
#define BOOT_ADV 1
#define BOOT_ADV_BPM 72U

/*
 * With BOOT_ADV: 1 sends the packet on one select line via SPIM3 (gapless,
 * double sideband); 0 uses the QSPI four-load path (single sideband, but
 * QSPI splits the packet into 256-byte pages with ~25 us gaps).
 */
#define BOOT_ADV_DSB 1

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
		err = BOOT_ADV_DSB ? switch_ctrl_dsb_adv_start(BOOT_ADV_BPM)
				   : switch_ctrl_adv_start(BOOT_ADV_BPM);
		if (err < 0) {
			LOG_ERR("boot adv failed (%d)", err);
		} else {
			LOG_INF("sending adv packet (%u bpm, ch 38), %d byte bursts "
				"every %u ms; carrier must be at 2423.6 MHz",
				BOOT_ADV_BPM, err, switch_ctrl_period_ms());
		}
	} else if (BOOT_CYCLE_S != 0U) {
		err = switch_ctrl_cycle_start(BOOT_CYCLE_S);
		if (err < 0) {
			LOG_ERR("boot cycle failed (%d)", err);
		} else {
			LOG_INF("cycling loads, %u s each; \"sw\" + Tab for "
				"other modes", BOOT_CYCLE_S);
		}
	} else if ((err = switch_ctrl_tone_start(BOOT_TONE_HZ)) < 0) {
		// Left in harvest; the shell still works
		LOG_ERR("boot tone failed (%d)", err);
	} else {
		LOG_INF("SSB tone: carrier %d Hz (%s sideband), %d byte bursts "
			"every %u ms; \"sw tone\" changes it, \"sw cycle\" "
			"rotates the loads", BOOT_TONE_HZ,
			(BOOT_TONE_HZ < 0) ? "lower" : "upper", err,
			switch_ctrl_period_ms());
	}

	while (true) {
		// -EAGAIN just means a static state is being held
		err = switch_ctrl_burst();
		if (err != 0 && err != -EAGAIN) {
			LOG_ERR("burst failed (%d); back to harvest", err);
			switch_ctrl_harvest();
		}

		/* 10 ms by default keeps the scope easy to trigger and is an
		 * ordinary advertising interval; "sw period" shortens it for a
		 * denser spectrum during tone tests.
		 */
		if (switch_ctrl_period_ms() == 0U) {
			// Back-to-back: one tick (~30 us) is enough for the shell
			k_usleep(30);
		} else {
			k_msleep(switch_ctrl_period_ms());
		}
	}

	return 0;
}

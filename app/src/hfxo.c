#include "hfxo.h"

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/logging/log.h>
#include <zephyr/drivers/clock_control.h>
#include <zephyr/drivers/clock_control/nrf_clock_control.h>

LOG_MODULE_REGISTER(hfxo, LOG_LEVEL_INF);

// The reservation is never released, so only take it once
static bool hfxo_held;

int hfxo_request(void)
{
	/* Each clock is its own clock-control device in current Zephyr. The
	 * older CLOCK_CONTROL_NRF_SUBSYS_HF enumerator on the parent "clock"
	 * node is deprecated and not compiled in on this tree.
	 */
	const struct device *clk = DEVICE_DT_GET(DT_NODELABEL(hfclk));
	int err;

	if (hfxo_held) {
		return 0;
	}

	if (!device_is_ready(clk)) {
		LOG_ERR("hfclk device not ready");
		return -ENODEV;
	}

	/*
	 * Go through the reference-counted on/off service, not
	 * clock_control_on(). With the LFCLK on the RC oscillator, calibration
	 * periodically takes HFCLK through this same service, and while it
	 * holds it a direct clock_control_on() is refused with -EPERM -- right
	 * at boot in particular. A shared reservation coexists with it and
	 * keeps the crystal running after calibration lets go.
	 *
	 * Blocks until the crystal has actually started.
	 */
	err = nrf_clock_control_request_sync(clk, NULL, K_FOREVER);
	if (err < 0) {
		LOG_ERR("HFXO request failed (%d)", err);
		return err;
	}

	hfxo_held = true;
	LOG_INF("HFXO running; HFCLK is now crystal-accurate");

	return 0;
}

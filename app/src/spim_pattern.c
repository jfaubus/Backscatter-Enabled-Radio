#include "spim_pattern.h"

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <nrfx_spim.h>

#include "hfxo.h"

LOG_MODULE_REGISTER(spim_pattern, LOG_LEVEL_INF);

static nrfx_spim_t spim = NRFX_SPIM_INSTANCE(NRF_SPIM3);
static bool initialised;

int spim_pattern_init(uint32_t mosi_pin, uint32_t sck_pin, uint32_t freq_hz)
{
	nrfx_spim_config_t cfg = NRFX_SPIM_DEFAULT_CONFIG(
		sck_pin, mosi_pin, NRF_SPIM_PIN_NOT_CONNECTED,
		NRF_SPIM_PIN_NOT_CONNECTED);
	int err;

	if (initialised) {
		return 0;
	}

	// Bit timing comes straight from HFCLK; keep it crystal-accurate
	err = hfxo_request();
	if (err != 0) {
		return err;
	}

	cfg.frequency = freq_hz;
	cfg.mode = NRF_SPIM_MODE_0;
	cfg.bit_order = NRF_SPIM_BIT_ORDER_MSB_FIRST;
	cfg.orc = 0x00;

	// No handler: blocking mode, so no IRQ needs to be connected
	err = nrfx_spim_init(&spim, &cfg, NULL, NULL);
	if (err != 0) {
		LOG_ERR("nrfx_spim_init failed (%d)", err);
		return err;
	}

	initialised = true;
	LOG_INF("SPIM3 pattern generator up: %u Hz, MOSI P%u.%02u, SCK P%u.%02u",
		freq_hz, mosi_pin >> 5, mosi_pin & 0x1FU, sck_pin >> 5,
		sck_pin & 0x1FU);

	return 0;
}

int spim_pattern_burst(const uint8_t *data, size_t len)
{
	nrfx_spim_xfer_desc_t xfer = NRFX_SPIM_XFER_TX(data, len);

	if (!initialised) {
		return -EPERM;
	}

	if (len == 0U || len > SPIM_PATTERN_MAX_BURST) {
		return -EINVAL;
	}

	/*
	 * EasyDMA reads straight from the caller's buffer, which must be in RAM
	 * (switch_ctrl's burst_buf is). No copy: a byte-wise memcpy here cost
	 * ~5 cycles per byte of dead time before every burst.
	 */
	return nrfx_spim_xfer(&spim, &xfer, 0);
}

void spim_pattern_stop(void)
{
	if (initialised) {
		nrfx_spim_uninit(&spim);
		initialised = false;
	}
}

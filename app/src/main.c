/*
 * Capstone MVP: backscatter heart-rate tag.
 *
 * Two modes, picked from the shell:
 *
 *   mode tx        sensor -> heart rate -> advertising packet (ble_adv.c)
 *                  -> switch pattern (modulator.c) -> QSPI bursts, then
 *                  back to harvest and measure again
 *   mode harvest   antenna on the rectifier; AEM30940 status pin changes
 *                  are logged, and "pmic" reads them on demand
 *
 * Boots in harvest. The "sw" bench commands (switch_ctrl.h) still work in
 * harvest mode.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>

#include "hr.h"
#include "pmic.h"
#include "switch_ctrl.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

/* 10 ms between bursts keeps the scope easy to trigger, and is an ordinary
 * advertising interval for a phone to pick up.
 */
#define BURST_PERIOD_MS 10U

// Bursts sent per heart-rate reading, so a scanning phone catches one
#define TX_BURSTS 20U

enum app_mode {
	MODE_HARVEST,
	MODE_TX,
};

// Set from the shell thread, read by the main loop
static atomic_t mode = ATOMIC_INIT(MODE_HARVEST);

// One measure-and-send cycle. The antenna is on harvest except during bursts
static void tx_cycle(void)
{
	int bpm;
	int err;

	bpm = hr_measure();
	if (bpm < 0) {
		LOG_WRN("no heart rate (%d); not sending", bpm);
		return;
	}

	LOG_INF("heart rate %d bpm; sending %u bursts", bpm, TX_BURSTS);

	err = switch_ctrl_adv_start((uint8_t)bpm);
	if (err < 0) {
		LOG_ERR("packet build / QSPI start failed (%d)", err);
		switch_ctrl_harvest();
		return;
	}

	for (unsigned int i = 0; i < TX_BURSTS; i++) {
		// -EAGAIN: "mode harvest" stopped the pattern mid-way
		err = switch_ctrl_burst();
		if (err != 0) {
			if (err != -EAGAIN) {
				LOG_ERR("burst failed (%d)", err);
			}
			break;
		}
		k_msleep(BURST_PERIOD_MS);
	}

	// Stops QSPI and leaves the antenna on the rectifier
	switch_ctrl_harvest();
}

static void harvest_tick(void)
{
	static int last_status = -1;
	int status;
	int err;

	// Runs any "sw test" / "sw adv" pattern; -EAGAIN means nothing to do
	err = switch_ctrl_burst();
	if (err != 0 && err != -EAGAIN) {
		LOG_ERR("burst failed (%d); back to harvest", err);
		switch_ctrl_harvest();
	}

	status = pmic_read();
	if (status >= 0 && status != last_status) {
		LOG_INF("PMIC STATUS[2:0] = %d%d%d (LDOs ready %d, battery low %d)",
			(status >> 2) & 1, (status >> 1) & 1, status & 1,
			status & 1, (status >> 1) & 1);
		last_status = status;
	}

	k_msleep(BURST_PERIOD_MS);
}

int main(void)
{
	int err;

	err = pmic_init();
	if (err != 0) {
		LOG_ERR("pmic_init failed (%d)", err);
	}

	err = switch_ctrl_init();
	if (err != 0) {
		LOG_ERR("switch_ctrl_init failed (%d)", err);
		return err;
	}

	// tx mode reports the failure on every cycle, so carry on regardless
	err = hr_init();
	if (err != 0) {
		LOG_ERR("hr_init failed (%d)", err);
	}

	LOG_INF("harvest mode; \"mode tx\" to start sending heart rate");

	while (true) {
		if (atomic_get(&mode) == MODE_TX) {
			tx_cycle();
		} else {
			harvest_tick();
		}
	}

	return 0;
}

/* ---- shell -------------------------------------------------------------- */

static int cmd_tx(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	switch_ctrl_harvest();
	atomic_set(&mode, MODE_TX);
	shell_print(sh, "tx mode: measuring heart rate (~7 s), then sending");

	return 0;
}

static int cmd_harvest(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	atomic_set(&mode, MODE_HARVEST);
	switch_ctrl_harvest();
	shell_print(sh, "harvest mode (takes effect after any measurement in "
		    "progress)");

	return 0;
}

static int cmd_mode(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(sh, "%s mode", atomic_get(&mode) == MODE_TX ? "tx" : "harvest");

	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(mode_cmds,
	SHELL_CMD_ARG(tx, NULL, "Measure heart rate and send it, repeatedly",
		      cmd_tx, 1, 0),
	SHELL_CMD_ARG(harvest, NULL, "Antenna on the rectifier, log PMIC status",
		      cmd_harvest, 1, 0),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(mode, &mode_cmds, "Show or set the operating mode", cmd_mode);

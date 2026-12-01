#include "hr.h"

#include <errno.h>
#include <stdbool.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>

#include "maxm86161.h"

LOG_MODULE_REGISTER(hr, LOG_LEVEL_INF);

// Set by the sensor configuration in maxm86161.c
#define HR_FS_HZ MAXM86161_FS_HZ
#define HR_WINDOW_S 6
#define HR_NSAMPLES (HR_FS_HZ * HR_WINDOW_S)

/*
 * The FIFO is flushed before each run, but the ambient light cancellation
 * and the finger settle over the first moments. Throw the first second away.
 */
#define HR_DISCARD (HR_FS_HZ)

// FIFO poll interval, and how long without a new sample counts as dead
#define HR_POLL_MS 20
#define HR_STALL_MS 500

// Moving averages: 1 s for the baseline, 100 ms to smooth out noise
#define HR_BASE_HALF (HR_FS_HZ / 2)
#define HR_SMOOTH_HALF 2

// No two beats closer than 0.3 s (200 bpm)
#define HR_REFRACTORY (HR_FS_HZ * 3 / 10)

#define HR_MIN_BPM 40
#define HR_MAX_BPM 200

// Set once maxm86161_init() succeeds
static bool sensor_ok;

static const struct gpio_dt_spec sensor_en =
	GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), sensor_en_gpios);

// Longest "hr raw" run: 10 s
#define HR_RAW_MAX (HR_FS_HZ * 10)

static int32_t samples[HR_NSAMPLES];
static int32_t pulse[HR_NSAMPLES];

// The shell and tx mode's main loop both use the sensor and the buffers
static K_MUTEX_DEFINE(hr_lock);

int hr_init(void)
{
	int err;

	err = gpio_pin_configure_dt(&sensor_en, GPIO_OUTPUT_ACTIVE);
	if (err != 0) {
		return err;
	}

	// Let the sensor's supply come up before the driver talks to it
	k_msleep(10);

	err = maxm86161_init();
	if (err != 0) {
		LOG_ERR("MAXM86161 init failed (%d)", err);
		return err;
	}

	sensor_ok = true;

	return 0;
}

/*
 * Fill out[0..n-1] with consecutive samples from the FIFO, flushing it first
 * if @p fresh. Blocks for about n / HR_FS_HZ seconds.
 */
static int read_samples(int32_t *out, int n, bool fresh)
{
	int got = 0;
	int idle_ms = 0;
	int ret;

	if (fresh) {
		ret = maxm86161_flush();
		if (ret != 0) {
			return ret;
		}
	}

	while (got < n) {
		k_msleep(HR_POLL_MS);

		ret = maxm86161_read(&out[got], (size_t)(n - got));
		if (ret < 0) {
			return ret;
		}

		if (ret == 0) {
			idle_ms += HR_POLL_MS;
			if (idle_ms >= HR_STALL_MS) {
				LOG_ERR("no samples for %d ms", idle_ms);
				return -EIO;
			}
		} else {
			idle_ms = 0;
			got += ret;
		}
	}

	ret = maxm86161_overflow();
	if (ret > 0) {
		LOG_WRN("FIFO overflowed (%d samples lost)", ret);
	}

	return 0;
}

static int32_t mean(const int32_t *x, int from, int to)
{
	int32_t sum = 0;

	for (int i = from; i <= to; i++) {
		sum += x[i];
	}

	return sum / (to - from + 1);
}

static int collect(void)
{
	int err;

	BUILD_ASSERT(HR_DISCARD <= HR_NSAMPLES, "discard uses pulse[] as scratch");

	// Settling samples go into pulse[], which measure_locked() overwrites
	err = read_samples(pulse, HR_DISCARD, true);
	if (err == 0) {
		err = read_samples(samples, HR_NSAMPLES, false);
	}

	return err;
}

static int measure_locked(void)
{
	int first = -1;
	int last = -1;
	int beats = 0;
	int32_t peak = 0;
	int32_t threshold;
	int bpm;
	int err;

	if (!sensor_ok) {
		return -ENODEV;
	}

	err = collect();
	if (err != 0) {
		LOG_ERR("sensor read failed (%d)", err);
		return err;
	}

	/*
	 * More blood absorbs more light, so each beat is a dip in the raw
	 * signal. Subtract the raw signal from its slow baseline to turn the
	 * dips into peaks centred on zero.
	 */
	for (int i = HR_BASE_HALF; i < HR_NSAMPLES - HR_BASE_HALF; i++) {
		pulse[i] = mean(samples, i - HR_BASE_HALF, i + HR_BASE_HALF) -
			   mean(samples, i - HR_SMOOTH_HALF, i + HR_SMOOTH_HALF);
		if (pulse[i] > peak) {
			peak = pulse[i];
		}
	}

	// A beat is a local maximum above half the tallest one
	threshold = peak / 2;

	for (int i = HR_BASE_HALF + 1; i < HR_NSAMPLES - HR_BASE_HALF - 1; i++) {
		bool is_peak = pulse[i] > threshold && pulse[i] >= pulse[i - 1] &&
			       pulse[i] > pulse[i + 1];

		if (is_peak && (last < 0 || i - last >= HR_REFRACTORY)) {
			if (first < 0) {
				first = i;
			}
			last = i;
			beats++;
		}
	}

	LOG_INF("signal DC %d, pulse amplitude %d, %d beats",
		mean(samples, 0, HR_NSAMPLES - 1), peak, beats);

	if (beats < 3) {
		return -ENODATA;
	}

	// Average interval across all the beats found
	bpm = (60 * HR_FS_HZ * (beats - 1)) / (last - first);
	if (bpm < HR_MIN_BPM || bpm > HR_MAX_BPM) {
		return -ERANGE;
	}

	return bpm;
}

int hr_measure(void)
{
	int ret;

	k_mutex_lock(&hr_lock, K_FOREVER);
	ret = measure_locked();
	k_mutex_unlock(&hr_lock);

	return ret;
}

/* ---- shell -------------------------------------------------------------- */

static int cmd_measure(const struct shell *sh, size_t argc, char **argv)
{
	int bpm;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(sh, "measuring for %d s, keep still...", HR_WINDOW_S + 1);

	// The DC / amplitude / beats line comes out of the log
	bpm = hr_measure();
	if (bpm == -ENODATA) {
		shell_print(sh, "no heart rate: fewer than 3 beats (no finger, or too noisy)");
	} else if (bpm == -ERANGE) {
		shell_print(sh, "no heart rate: result outside %d..%d bpm",
			    HR_MIN_BPM, HR_MAX_BPM);
	} else if (bpm < 0) {
		shell_error(sh, "sensor error %d", bpm);
	} else {
		shell_print(sh, "heart rate %d bpm", bpm);
	}

	return 0;
}

static int cmd_raw(const struct shell *sh, size_t argc, char **argv)
{
	int n = HR_FS_HZ;
	int64_t t0;
	int64_t ms;
	int err = 0;

	if (argc > 1) {
		n = (int)shell_strtol(argv[1], 10, &err);
		if (err != 0 || n < 1 || n > HR_RAW_MAX) {
			shell_error(sh, "count must be 1..%d", HR_RAW_MAX);
			return -EINVAL;
		}
	}

	if (!sensor_ok) {
		shell_error(sh, "MAXM86161 not ready");
		return -ENODEV;
	}

	k_mutex_lock(&hr_lock, K_FOREVER);

	// Collect first, print after, so shell output cannot stall the FIFO
	BUILD_ASSERT(HR_RAW_MAX <= 2 * HR_NSAMPLES, "raw uses samples[] + pulse[]");
	t0 = k_uptime_get();
	err = read_samples(samples, MIN(n, HR_NSAMPLES), true);
	if (err == 0 && n > HR_NSAMPLES) {
		err = read_samples(pulse, n - HR_NSAMPLES, false);
	}
	ms = k_uptime_get() - t0;

	if (err != 0) {
		shell_error(sh, "sensor read failed (%d)", err);
	} else {
		// One "<sample index>,<ir>" line per sample, easy to paste into a plot
		shell_print(sh, "n,ir");
		for (int i = 0; i < n; i++) {
			int32_t v = (i < HR_NSAMPLES) ? samples[i] : pulse[i - HR_NSAMPLES];

			shell_print(sh, "%d,%d", i, v);
		}
		shell_print(sh, "%d samples in %lld ms", n, ms);
	}

	k_mutex_unlock(&hr_lock);

	return err;
}

static int cmd_regs(const struct shell *sh, size_t argc, char **argv)
{
	static const uint8_t regs[] = {
		0x00, 0x07, 0x0A, 0x0D, 0x11, 0x12, 0x13, 0x15,
		0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x2A, 0xFE, 0xFF,
	};
	uint8_t v;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	for (size_t i = 0; i < ARRAY_SIZE(regs); i++) {
		if (maxm86161_reg_read(regs[i], &v) != 0) {
			shell_error(sh, "read 0x%02x failed", regs[i]);
			return -EIO;
		}
		shell_print(sh, "0x%02x = 0x%02x", regs[i], v);
	}

	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(hr_cmds,
	SHELL_CMD_ARG(measure, NULL, "Measure the heart rate once (~7 s)",
		      cmd_measure, 1, 0),
	SHELL_CMD_ARG(raw, NULL, "[count] Print raw IR samples at 50/s (default 50, max 500)",
		      cmd_raw, 1, 1),
	SHELL_CMD_ARG(regs, NULL, "Dump the MAXM86161 configuration registers",
		      cmd_regs, 1, 0),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(hr, &hr_cmds, "Heart-rate sensor (MAXM86161, IR)", NULL);

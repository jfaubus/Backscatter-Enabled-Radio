#include "hr.h"

#include <errno.h>
#include <stdbool.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(hr, LOG_LEVEL_INF);

// Must match smp-sr on the max30101 node in the overlay
#define HR_FS_HZ 50
#define HR_WINDOW_S 6
#define HR_NSAMPLES (HR_FS_HZ * HR_WINDOW_S)

/*
 * The driver reads the FIFO without checking its pointers, and the FIFO
 * holds up to 32 samples from before this measurement. Throw the first
 * second away so only fresh, continuous samples are used.
 */
#define HR_DISCARD (HR_FS_HZ)

// Moving averages: 1 s for the baseline, 100 ms to smooth out noise
#define HR_BASE_HALF (HR_FS_HZ / 2)
#define HR_SMOOTH_HALF 2

// No two beats closer than 0.3 s (200 bpm)
#define HR_REFRACTORY (HR_FS_HZ * 3 / 10)

#define HR_MIN_BPM 40
#define HR_MAX_BPM 200

static const struct device *const sensor = DEVICE_DT_GET(DT_NODELABEL(max30101));
static const struct gpio_dt_spec sensor_en =
	GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), sensor_en_gpios);

static int32_t samples[HR_NSAMPLES];
static int32_t pulse[HR_NSAMPLES];

int hr_init(void)
{
	int err;

	err = gpio_pin_configure_dt(&sensor_en, GPIO_OUTPUT_ACTIVE);
	if (err != 0) {
		return err;
	}

	// Let the sensor's supply come up before the driver talks to it
	k_msleep(10);

	err = device_init(sensor);
	if (err != 0 && err != -EALREADY) {
		LOG_ERR("MAX30101 init failed (%d)", err);
		return err;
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
	struct k_timer tick;
	struct sensor_value red;
	int err = 0;

	k_timer_init(&tick, NULL, NULL);
	k_timer_start(&tick, K_MSEC(1000 / HR_FS_HZ), K_MSEC(1000 / HR_FS_HZ));

	for (int i = -HR_DISCARD; i < HR_NSAMPLES; i++) {
		k_timer_status_sync(&tick);

		err = sensor_sample_fetch(sensor);
		if (err == 0) {
			err = sensor_channel_get(sensor, SENSOR_CHAN_RED, &red);
		}
		if (err != 0) {
			break;
		}

		if (i >= 0) {
			samples[i] = red.val1;
		}
	}

	k_timer_stop(&tick);

	return err;
}

int hr_measure(void)
{
	int first = -1;
	int last = -1;
	int beats = 0;
	int32_t peak = 0;
	int32_t threshold;
	int bpm;
	int err;

	if (!device_is_ready(sensor)) {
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

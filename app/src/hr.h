/*
 * Heart rate from the MAX30101 (red channel, 50 samples/s).
 *
 * hr_measure() blocks for HR_WINDOW_S seconds while it collects samples,
 * then finds the pulse peaks and returns beats per minute.
 */

#ifndef HR_H_
#define HR_H_

/** Power the sensor (Sensor_EN) and start its driver. */
int hr_init(void);

/**
 * Collect a window of samples and estimate the heart rate.
 *
 * @return BPM (40..200), -ENODATA if too few beats were found (no finger,
 *         or too noisy), -ERANGE for an implausible result, or a negative
 *         errno from the sensor.
 */
int hr_measure(void);

#endif /* HR_H_ */

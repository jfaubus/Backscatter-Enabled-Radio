/*
 * Heart rate from the MAX30101 (IR LED only, 50 samples/s).
 *
 * hr_measure() blocks for HR_WINDOW_S seconds while it collects samples,
 * then finds the pulse peaks and returns beats per minute.
 *
 * Shell:
 *   hr measure     one heart-rate measurement, no packets sent
 *   hr raw [n]     n raw IR samples at 50/s as "index,ir" lines
 *                  (default 50, max 500); the first ~32 can be stale
 *                  FIFO samples from before the command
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

/*
 * Heart rate from the MAXM86161 at I2C 0x62 (IR LED only, 50 samples/s;
 * see maxm86161.c).
 *
 * hr_measure() blocks for HR_WINDOW_S seconds while it collects samples,
 * then finds the pulse peaks and returns beats per minute.
 *
 * Shell:
 *   hr measure     one heart-rate measurement, no packets sent
 *   hr raw [n]     n raw IR samples at 50/s as "index,ir" lines
 *                  (default 50, max 500), collected from a freshly flushed
 *                  FIFO, then printed with the time they took
 *   hr regs        dump the MAXM86161 configuration registers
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

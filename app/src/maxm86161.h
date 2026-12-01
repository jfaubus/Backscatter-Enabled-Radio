/*
 * Minimal MAXM86161 optical module driver: one LED (IR), polled FIFO.
 *
 * The tag PCB carries a MAXM86161 at I2C address 0x62 (part ID 0x36), not
 * the MAX30101 that Zephyr has a driver for, and Zephyr has no standalone
 * MAXM86161 driver, so this talks to the registers directly.
 *
 * Configuration (see maxm86161.c):
 *   LED sequence slot 1 = LED2 (IR, confirmed on camera), ~15 mA,
 *   all other slots off
 *   ~50 samples/s, 117 us integration, 16 uA ADC range, ALC on
 *   FIFO in roll-over mode; samples are 19-bit counts
 */

#ifndef MAXM86161_H_
#define MAXM86161_H_

#include <stddef.h>
#include <stdint.h>

#define MAXM86161_I2C_ADDR 0x62
#define MAXM86161_PART_ID 0x36

/** Nominal sample rate the driver configures (the part runs at 50.027/s). */
#define MAXM86161_FS_HZ 50

/**
 * Check the part ID, reset, configure IR-only PPG at 50/s and start sampling.
 * The sensor must already be powered.
 *
 * @return 0, -ENODEV if the bus is not ready or the part ID is wrong, -EIO
 *         on an I2C failure, -ETIMEDOUT if power-ready never came up.
 */
int maxm86161_init(void);

/** Discard everything in the FIFO. */
int maxm86161_flush(void);

/**
 * Read up to @p max IR samples that are waiting in the FIFO.
 *
 * @return Number of samples written to @p out (0 if none yet), or a negative
 *         errno on an I2C failure.
 */
int maxm86161_read(int32_t *out, size_t max);

/** FIFO overflow counter (samples lost since the last flush; saturates). */
int maxm86161_overflow(void);

/** Read one register, for the "hr regs" bring-up dump. */
int maxm86161_reg_read(uint8_t reg, uint8_t *val);

#endif /* MAXM86161_H_ */

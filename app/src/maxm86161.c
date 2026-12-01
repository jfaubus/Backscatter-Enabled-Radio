#include "maxm86161.h"

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(maxm86161, LOG_LEVEL_INF);

/* Register map (MAXM86161 datasheet) */
#define REG_IRQ_STATUS1 0x00 /* bit 0 PWR_RDY; read clears */
#define REG_FIFO_OVF 0x06    /* overflow counter */
#define REG_FIFO_COUNT 0x07  /* samples in the FIFO, 0..128 */
#define REG_FIFO_DATA 0x08
#define REG_FIFO_CFG2 0x0A
#define REG_SYS_CTRL 0x0D
#define REG_PPG_CFG1 0x11
#define REG_PPG_CFG2 0x12
#define REG_PPG_CFG3 0x13
#define REG_PD_BIAS 0x15
#define REG_LED_SEQ1 0x20
#define REG_LED_SEQ2 0x21
#define REG_LED_SEQ3 0x22
#define REG_LED1_PA 0x23 /* green */
#define REG_LED2_PA 0x24 /* IR */
#define REG_LED3_PA 0x25 /* red */
#define REG_LED_RANGE1 0x2A
#define REG_PART_ID 0xFF

#define IRQ1_PWR_RDY BIT(0)

#define SYS_RESET BIT(0)
#define SYS_SHDN BIT(1)

#define FIFO_FLUSH BIT(4)
#define FIFO_STAT_CLR BIT(3)
#define FIFO_RO BIT(1)

/*
 * PPG_CFG1: ALC on, PPG1_ADC_RGE = 16 uA (0b10 << 2), PPG_TINT = 117 us
 * (0b11). Longest integration gives the best SNR at a low LED current.
 */
#define PPG_CFG1_VAL ((0x2 << 2) | 0x3)

/* PPG_CFG2: PPG_SR = 0x01 (50.027 samples/s) << 3, no sample averaging */
#define PPG_CFG2_VAL (0x01 << 3)

/* PPG_CFG3: LED settling 12 us (0b01 << 6), no burst mode */
#define PPG_CFG3_VAL (0x1 << 6)

/* PD1 bias for the module's photodiode capacitance (0-65 pF) */
#define PD_BIAS_VAL 0x01

/* LED sequence: slot 1 = LED2 (IR); code 0x2 selects LED2 */
#define LEDC_IR 0x2

/*
 * IR current: LED2 range 31 mA full scale (0b00), 0.12 mA per LSB, so
 * 0x80 = ~15 mA. On a fingertip this fills ~58% of the ADC; the earlier
 * ~6 mA (0x32) only reached ~21% and the pulse drowned in movement. The
 * LED is lit 117 us per 20 ms sample (0.6%), so the average is < 0.1 mA.
 */
#define LED_RANGE1_VAL 0x00
#define LED2_PA_VAL 0x80

/* FIFO entries are 3 bytes: tag[23:19], data[18:0] */
#define FIFO_TAG_PPG1_LEDC1 0x01
#define FIFO_MAX_PER_READ 32

static const struct device *const bus = DEVICE_DT_GET(DT_NODELABEL(i2c0));

static int wr(uint8_t reg, uint8_t val)
{
	return i2c_reg_write_byte(bus, MAXM86161_I2C_ADDR, reg, val) ? -EIO : 0;
}

int maxm86161_reg_read(uint8_t reg, uint8_t *val)
{
	return i2c_reg_read_byte(bus, MAXM86161_I2C_ADDR, reg, val) ? -EIO : 0;
}

int maxm86161_flush(void)
{
	return wr(REG_FIFO_CFG2, FIFO_FLUSH | FIFO_STAT_CLR | FIFO_RO);
}

int maxm86161_init(void)
{
	static const struct {
		uint8_t reg;
		uint8_t val;
	} cfg[] = {
		{ REG_SYS_CTRL, SYS_SHDN },	/* hold off while configuring */
		{ REG_PPG_CFG1, PPG_CFG1_VAL },
		{ REG_PPG_CFG2, PPG_CFG2_VAL },
		{ REG_PPG_CFG3, PPG_CFG3_VAL },
		{ REG_PD_BIAS, PD_BIAS_VAL },
		{ REG_LED_RANGE1, LED_RANGE1_VAL },
		{ REG_LED1_PA, 0 },
		{ REG_LED2_PA, LED2_PA_VAL },
		{ REG_LED3_PA, 0 },
		{ REG_LED_SEQ1, LEDC_IR },	/* slot 1 IR, slot 2 off */
		{ REG_LED_SEQ2, 0 },
		{ REG_LED_SEQ3, 0 },
	};
	uint8_t id;
	uint8_t st;
	int err;

	if (!device_is_ready(bus)) {
		LOG_ERR("I2C bus not ready");
		return -ENODEV;
	}

	err = maxm86161_reg_read(REG_PART_ID, &id);
	if (err != 0) {
		LOG_ERR("no reply at 0x%02x", MAXM86161_I2C_ADDR);
		return err;
	}
	if (id != MAXM86161_PART_ID) {
		LOG_ERR("part ID 0x%02x, expected 0x%02x", id, MAXM86161_PART_ID);
		return -ENODEV;
	}

	/* Soft reset; the bit clears itself and PWR_RDY is set again */
	err = wr(REG_SYS_CTRL, SYS_RESET);
	if (err != 0) {
		return err;
	}
	k_msleep(2);

	for (int i = 0; i < 50; i++) {
		err = maxm86161_reg_read(REG_IRQ_STATUS1, &st);
		if (err == 0 && (st & IRQ1_PWR_RDY)) {
			break;
		}
		k_msleep(1);
	}
	if (err != 0) {
		return err;
	}
	if (!(st & IRQ1_PWR_RDY)) {
		LOG_ERR("power-ready never set after reset");
		return -ETIMEDOUT;
	}

	for (size_t i = 0; i < ARRAY_SIZE(cfg); i++) {
		err = wr(cfg[i].reg, cfg[i].val);
		if (err != 0) {
			LOG_ERR("write 0x%02x failed", cfg[i].reg);
			return err;
		}
	}

	err = maxm86161_flush();
	if (err == 0) {
		err = wr(REG_SYS_CTRL, 0);	/* out of shutdown: start sampling */
	}
	if (err != 0) {
		return err;
	}

	LOG_INF("MAXM86161 up: IR only, ~15 mA, %d samples/s", MAXM86161_FS_HZ);

	return 0;
}

int maxm86161_overflow(void)
{
	uint8_t v;
	int err = maxm86161_reg_read(REG_FIFO_OVF, &v);

	return err ? err : v;
}

int maxm86161_read(int32_t *out, size_t max)
{
	uint8_t raw[FIFO_MAX_PER_READ * 3];
	uint8_t count;
	size_t got = 0;
	size_t n;
	int err;

	err = maxm86161_reg_read(REG_FIFO_COUNT, &count);
	if (err != 0) {
		return err;
	}

	n = MIN((size_t)count, MIN(max, (size_t)FIFO_MAX_PER_READ));
	if (n == 0U) {
		return 0;
	}

	if (i2c_burst_read(bus, MAXM86161_I2C_ADDR, REG_FIFO_DATA, raw, n * 3U)) {
		return -EIO;
	}

	for (size_t i = 0; i < n; i++) {
		const uint8_t *p = &raw[i * 3U];
		uint8_t tag = (p[0] >> 3) & 0x1FU;

		/* Only slot 1 is enabled; skip anything else the FIFO carries */
		if (tag == FIFO_TAG_PPG1_LEDC1) {
			out[got++] = ((int32_t)(p[0] & 0x07U) << 16) |
				     ((int32_t)p[1] << 8) | p[2];
		}
	}

	return (int)got;
}

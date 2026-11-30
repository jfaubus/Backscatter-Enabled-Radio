/*
 * Raw-bit BLE receiver for the backscatter tag (nRF52840 dongle).
 *
 * The RADIO runs in BLE 1M mode on one advertising channel and syncs on the
 * advertising access address 0x8E89BED6, but with CRC checking and
 * de-whitening OFF and a fixed packet length (PCNF1.STATLEN), so every
 * access-address match returns the raw on-air bits that followed it. The
 * host compares them with the bits the tag sent to get errors per bit
 * position.
 *
 * Output, one line per access-address match, over the USB CDC ACM console:
 *   P <seq> <t_us> <rssi_dBm> <hex bytes, as received>
 * Commands are not needed: it starts receiving at boot.
 */
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/sys/printk.h>
#include <zephyr/drivers/clock_control.h>
#include <zephyr/drivers/clock_control/nrf_clock_control.h>
#include <hal/nrf_radio.h>

#define RX_CHANNEL_MHZ_OFFSET 26U     // 2426 MHz = BLE channel 38
#define RX_ACCESS_ADDRESS 0x8E89BED6UL
// PDU header + AdvA + max AdvData + CRC: whatever follows the access address
#define RX_LEN (2U + 6U + 31U + 3U)

static uint8_t rx_buf[RX_LEN + 4];

// Crystal HFCLK for the RADIO (shared, reference-counted request; never released)
static void hfxo_on(void)
{
	const struct device *clk = DEVICE_DT_GET(DT_NODELABEL(hfclk));

	(void)nrf_clock_control_request_sync(clk, NULL, K_FOREVER);
}

static void radio_setup(void)
{
	NRF_RADIO->POWER = 1;
	NRF_RADIO->MODE = RADIO_MODE_MODE_Ble_1Mbit;
	NRF_RADIO->FREQUENCY = RX_CHANNEL_MHZ_OFFSET;
	// No length or S0/S1 fields: fixed-length raw receive
	NRF_RADIO->PCNF0 = (0UL << RADIO_PCNF0_LFLEN_Pos) | (0UL << RADIO_PCNF0_S0LEN_Pos) |
			   (0UL << RADIO_PCNF0_S1LEN_Pos) |
			   (RADIO_PCNF0_PLEN_8bit << RADIO_PCNF0_PLEN_Pos);
	NRF_RADIO->PCNF1 = (RX_LEN << RADIO_PCNF1_MAXLEN_Pos) | (RX_LEN << RADIO_PCNF1_STATLEN_Pos) |
			   (3UL << RADIO_PCNF1_BALEN_Pos) |
			   (RADIO_PCNF1_ENDIAN_Little << RADIO_PCNF1_ENDIAN_Pos) |
			   (RADIO_PCNF1_WHITEEN_Disabled << RADIO_PCNF1_WHITEEN_Pos);
	NRF_RADIO->BASE0 = (RX_ACCESS_ADDRESS << 8) & 0xFFFFFF00UL;
	NRF_RADIO->PREFIX0 = (RX_ACCESS_ADDRESS >> 24) & 0xFFUL;
	NRF_RADIO->RXADDRESSES = 1UL;
	NRF_RADIO->CRCCNF = 0;		// no CRC: keep every packet
	NRF_RADIO->PACKETPTR = (uint32_t)rx_buf;
	NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_ADDRESS_RSSISTART_Msk |
			    RADIO_SHORTS_END_DISABLE_Msk;
}

int main(void)
{
	static char line[16 + 2 * RX_LEN + 32];
	uint32_t seq = 0;

	hfxo_on();
	radio_setup();
	k_msleep(3000);	// let the host open the USB serial port
	printk("raw_rx: ch 38 (2426 MHz), AA %08lx, %u raw bytes, CRC and de-whitening off\n",
	       RX_ACCESS_ADDRESS, RX_LEN);

	while (true) {
		NRF_RADIO->EVENTS_DISABLED = 0;
		NRF_RADIO->EVENTS_ADDRESS = 0;
		NRF_RADIO->TASKS_RXEN = 1;
		while (NRF_RADIO->EVENTS_DISABLED == 0) {
			if (NRF_RADIO->EVENTS_ADDRESS == 0) {
				k_yield();	// let USB run while waiting for a sync
			}
		}
		uint32_t t_us = k_cyc_to_us_floor32(k_cycle_get_32());
		int rssi = -(int)(NRF_RADIO->RSSISAMPLE & 0x7FU);
		int n = snprintk(line, sizeof(line), "P %u %u %d ", seq++, t_us, rssi);

		for (unsigned int i = 0; i < RX_LEN; i++) {
			n += snprintk(&line[n], sizeof(line) - n, "%02x", rx_buf[i]);
		}
		printk("%s\n", line);
	}
	return 0;
}

/*
 * Pin map for the RF switch path.
 *
 * PWM1 drives the SP4T's select lines (Mod_Sel0/1) during bursts and GPIO
 * holds them in between; a GPIO drives the SPDT that chooses between the
 * rectifier and the SP4T. The pins come from the zephyr,user node in the
 * board overlay (boards/nrf52840dk_nrf52840.overlay); see the pin table
 * there.
 */

#ifndef BOARD_PINS_H_
#define BOARD_PINS_H_

#include <zephyr/devicetree.h>
#include <soc_nrf_common.h>
#include <hal/nrf_gpio.h>

#define BOARD_PINS_NODE DT_PATH(zephyr_user)

// Mod_Sel0 is code bit 0 (LSB), Mod_Sel1 is code bit 1 (MSB)
#define PIN_MOD_SEL0 NRF_DT_GPIOS_TO_PSEL(BOARD_PINS_NODE, mod_sel0_gpios)
#define PIN_MOD_SEL1 NRF_DT_GPIOS_TO_PSEL(BOARD_PINS_NODE, mod_sel1_gpios)
#define PIN_CTRL_SPDT NRF_DT_GPIOS_TO_PSEL(BOARD_PINS_NODE, ctrl_spdt_gpios)

/*
 * CTRL_SPDT level that connects the antenna to the rectifier.
 *
 * PROVISIONAL: confirm with the EEs. Low is the safer guess either way,
 * since an unpowered or reset MCU leaves the pin low.
 */
#define SPDT_HARVEST_LEVEL 0U

#endif /* BOARD_PINS_H_ */

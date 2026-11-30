/*
 * SPIM3 as a continuous single-line pattern generator.
 *
 * Unlike QSPI (a flash controller that splits writes into 256-byte page
 * programs with ~25 us gaps), SPIM3 streams a whole EasyDMA buffer as one
 * unbroken bitstream, so a full 265 us BLE packet goes out without gaps.
 * Only MOSI carries data, so this drives one select line (double-sideband).
 */

#ifndef SPIM_PATTERN_H_
#define SPIM_PATTERN_H_

#include <stddef.h>
#include <stdint.h>

/** Largest burst in bytes (8 bits per byte, MSB first). */
#define SPIM_PATTERN_MAX_BURST 4096U

/**
 * Take SPIM3 with MOSI on @p mosi_pin and SCK on @p sck_pin (an unused pin;
 * the clock is not needed by anything). Requests the HFXO first.
 *
 * @param freq_hz 16 or 32 MHz.
 */
int spim_pattern_init(uint32_t mosi_pin, uint32_t sck_pin, uint32_t freq_hz);

/** Clock out @p len bytes (in RAM, for EasyDMA) in one transfer; blocks until done. */
int spim_pattern_burst(const uint8_t *data, size_t len);

/** Release SPIM3 and its pins (left as disconnected inputs). */
void spim_pattern_stop(void);

#endif /* SPIM_PATTERN_H_ */

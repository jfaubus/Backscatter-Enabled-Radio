# raw_rx host tools

- `rx_read.py` (Windows, pyserial): `python rx_read.py COM9 40 capture.txt` reads the dongle's
  `P <seq> <t_us> <rssi> <hex>` lines.
- `ref.c`: builds the tag's on-air packet with the tag's own `ble_adv.c`:
  `gcc -I ../../app/src ref.c ../../app/src/ble_adv.c -o ref && ./ref 72`
- `rx_an.py`: `python3 rx_an.py capture.txt 72` compares each capture with `./ref <bpm>` and reports
  detection rate, exact packets and the bit error rate by position (header, AdvA, AdvData, CRC).
  Syncs whose AdvA is wrong in 8+ bits are counted as other devices and set aside.

Firmware: `west build -b nrf52840dongle/nrf52840 -d build .` in `raw_rx/`, then package with
`nrfutil nrf5sdk-tools pkg generate --hw-version 52 --sd-req 0x00 --application-version 1
--application zephyr.hex raw_rx_dfu.zip` and flash the dongle in bootloader mode (press RESET) with
`nrfutil device program --serial-number <SN> --firmware raw_rx_dfu.zip`.
Restore the sniffer the same way with `sniffer_nrf52840dongle_nrf52840_5.0.0.zip` from
`%USERPROFILE%\.nrfutil\share\nrfutil-ble-sniffer\firmware`.

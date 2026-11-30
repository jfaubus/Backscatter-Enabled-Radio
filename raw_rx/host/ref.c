#include <stdio.h>
#include <stdlib.h>
#include "ble_adv.h"
int main(int argc, char **argv) {
    static const uint8_t addr[6] = {0x01, 0x00, 0x00, 0xAC, 0xBE, 0xC0};
    uint8_t ad[31], pkt[BLE_ADV_PACKET_MAX];
    int bpm = argc > 1 ? atoi(argv[1]) : 72;
    int adl = ble_adv_hr_data((uint8_t)bpm, ad, sizeof(ad));
    int n = ble_adv_build(addr, ad, (size_t)adl, BLE_ADV_CHANNEL_38, pkt, sizeof(pkt));
    printf("%d ", n);
    for (int i = 0; i < n; i++) printf("%02x", pkt[i]);
    printf("\n");
    return 0;
}

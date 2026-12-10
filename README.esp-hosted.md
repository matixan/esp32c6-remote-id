# C6 slave firmware (esp_hosted)

The ESP32-C6 on the ESP32-P4-Function-EV-Board v1.4 gives the P4 its WiFi. It runs the `slave` example of
`espressif/esp_hosted` (esp-hosted-mcu), SDIO transport (slot 1, 4-bit; CLK 18, CMD 19, D0-D3 14-17, reset
GPIO 54 on the host side). The host will pin the same version (`globals`: `==2.12.13`).

Created with:

    idf.py create-project-from-example "espressif/esp_hosted==2.12.13:slave" -p slave

(`==` pins the exact version in the component manager; `^`/`~` would float.) `sdkconfig.defaults` is the
example's, plus `CONFIG_IDF_TARGET="esp32c6"` and `CONFIG_ESP_SDIO_HOST_INTERFACE=y`; the C6 specifics
(partitions, WiFi/BT, 160 MHz) come from the example's `sdkconfig.defaults.esp32c6`. `dependencies.lock` is committed.

Build (ESP-IDF 5.5.4), from the repo root:

    idf.py -C firmware/slave set-target esp32c6 && idf.py -C firmware/slave build

- esp_hosted slave version: 2.12.13 (`PROJECT_VER` of `network_adapter`)
- `network_adapter.bin`: 0x127ba0 bytes (1 211 296 B), well under the 2 MB (`0x200000`) `slave_fw` partition
  (and under the slave's own 0x1e0000 OTA slot)

The P4 build (`firmware/CMakeLists.txt`) flashes `slave/build/network_adapter.bin` to `slave_fw` at 0xC20000.

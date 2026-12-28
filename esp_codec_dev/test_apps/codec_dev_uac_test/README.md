# codec_dev_uac_test

This test application validates USB Audio Class support in `esp_codec_dev`.

Mock tests run without a USB audio device. Hardware tests require an ESP32-S2, ESP32-S3, ESP32-S31, ESP32-P4, or ESP32-H4 board with USB Host wiring, adequate device power, and a UAC 1.0 compatible USB audio device.

The application owns the USB Host lifecycle. Hardware tests call `usb_host_install()`, run a USB Host library event task that calls `usb_host_lib_handle_events()`, and call `usb_host_uninstall()` during cleanup.

Enable `CONFIG_CODEC_UAC_SUPPORT` in menuconfig before building.

## Build

Supports ESP-IDF v5.4.4+, v5.5.3+, and v6.0+ (5.5.0–5.5.2 are excluded; see [idf_component.yml](../../idf_component.yml)).

```sh
export IDF_PATH=/path/to/esp-idf
. $IDF_PATH/export.sh
cd esp_codec_dev/test_apps/codec_dev_uac_test
idf.py set-target esp32s3
idf.py build flash monitor
```

Pytest entry: [pytest_codec_dev_uac.py](pytest_codec_dev_uac.py).

Component documentation: [../../README.md](../../README.md).

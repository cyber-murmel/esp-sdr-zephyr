# Dependencies

<!-- nav-start -->
Previous: [Zephyr Software Defined Radios](../README.rst) · Up: [zsdr](index.rst) · Next: [The radio](radio/index.md)
<!-- nav-end -->

The projects `west.yml` pins, which of them are forks, and what each fork changes. Read it before you update a pin. It is part of the reference of the [overview](../README.rst).

## Dependencies

`west.yml` pins these projects. A fork carries this project's changes on its `zsdr` branch.

| Project | Fork or upstream | Used for |
| --- | --- | --- |
| [Zephyr zsdr](https://github.com/cyber-murmel/zephyr/tree/zsdr) | fork | ESP32-S3 SMP, CDC-NCM aggregation, multiapp and badge support ([details](#details)) |
| [hal_espressif zsdr](https://github.com/cyber-murmel/hal_espressif/tree/zsdr) | fork | The HAL side of the SMP port, the ESP32-P4 flash erase fix |
| [libvrt zsdr](https://github.com/cyber-murmel/libvrt/tree/zsdr) | fork | VITA 49.2 |
| [esp-sdr](https://github.com/ESPARGOS/esp-sdr) | upstream, unmodified | Receiver helper headers |
| [esp-dsp](https://github.com/espressif/esp-dsp) | upstream | The ESP32-S3 FFT kernels ([details](#details)) |
| [MicroPython zsdr](https://github.com/cyber-murmel/micropython/tree/zsdr) (a Zephyr module, [details](#details)) | fork | `apps/micropython` |
| micropython-lib | upstream | `apps/micropython` |
| LVGL | upstream | `apps/micropython` |
| [lv_binding_micropython zsdr](https://github.com/cyber-murmel/lv_binding_micropython/tree/zsdr) | fork | `apps/micropython`: the LVGL binding |
| pycparser | upstream | `apps/micropython` |

### Details

- **Zephyr zsdr:** ESP32-S3 SMP (zephyrproject-rtos/zephyr#120082), CDC-NCM aggregation, llext and Xtensa changes for multiapp, the Communicator, WHY2025 and MCH2022 badges with their drivers.
- **esp-dsp:** the ESP32-S3 FFT kernels for `apps/link` OFDM, the MicroPython app's Scan (`lib/app_common/esp_dsp.cmake`) and `apps/ubertooth`'s spectrum analyzer.
- **MicroPython zsdr:** a Zephyr module. `CONFIG_MICROPY_STDIO_HOOK` gives the REPL to an SSH session on the ESP32-S31.

<!-- nav-start -->
Previous: [Zephyr Software Defined Radios](../README.rst) · Up: [zsdr](index.rst) · Next: [The radio](radio/index.md)
<!-- nav-end -->

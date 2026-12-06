# osmosdr internals

<!-- nav-start -->
Previous: [Protocol](protocol.md) · Up: [osmosdr reference](index.md) · Next: [osmosdr serial](../../../apps/osmosdr/doc/serial.rst)
<!-- nav-end -->

The details behind the osmosdr READMEs: the bench setups of their results, RAM placement, the ESP32-S31's copy and no-copy paths, its boot and flash layout, and the MCH2022 badge's reset request. Read the READMEs first: [osmosdr](../../../apps/osmosdr/README.rst), [osmosdr serial](../../../apps/osmosdr/doc/serial.rst) and [osmosdr on the ESP32-S31](../../../apps/osmosdr/doc/s31.rst).

## osmosdr on the ESP32-S3: setup of the results

Two XIAO ESP32S3 boards cabled through a 30 dB attenuator. [Host transports](../../samples/transports.md) has the vendor bulk capacity of USB full speed. The README table gives each result in short; the full text is here.

| Test | Result |
| --- | --- |
| Receive 250 kS/s, 16 bit (1.0 MB/s) and 8 bit, with fine tuning | 60 s, 15.0 M samples, no gaps. The filter takes 12.7 to 13.3 of the 15 cycles per input pair CPU 1 has at 16 MS/s (`sdr bench` breaks it down) |
| Transmit 250 kS/s from the host | 66 s, nothing dropped, no underruns |
| A tone from one board, received on the other | lands where expected, after the 7.5 ppm crystal correction between the two boards, to within their drift of about 100 Hz. The other board's carrier leak is about 40 dB down, the image about 43 dB |
| Receive to transmit and back on one board | no errors |
| GNU Radio 3.10 through gr-osmosdr's soapy backend | 20 s at 250 and 125 kS/s with no gaps (the module logs its counters when a stream stops); transmit a `sig_source` tone for 7 s, nothing dropped |
| `SoapySDRUtil --rate` | 0.24 MS/s (start included) |

With GNU Radio's `soapy.source(..., "trigger=4", ...)` and the Communicator sending bursts, 58 snapshots arrived in 8 s, none lost.

The limits in the README come from these runs: receive at 500 kS/s as 8-bit items (1.0 MB/s) was gapless in 5 s runs; 4-bit items (0.5 MB/s) put a tone 1 dB lower over the floor than 8-bit items; 32 times decimation leaves the filter 14.4 of its 15 cycles a pair.

## RAM placement

The three ring banks leave little internal RAM: sample blocks, filter buffers, the DAC stream's buffers and the thread stacks live in `ESP_SDR_HIGH_RAM`. [Code placement](../../dev/code-placement.md) and [Chip notes](../../dev/chips.md) describe it.

## osmosdr on the ESP32-S31: copy or no copy

By default `batch_send()` copies eight ring nodes (32 KiB) into one of three buffers per USB transfer. `CONFIG_APP_HS_ZEROCOPY=y` (west build `-- -DCONFIG_APP_HS_ZEROCOPY=y`) hands the ring's own slab of eight nodes to USB instead:

- The ring's descriptors are re-pointed at one of three spare slabs (`esp_sdr_diag16_slab_detach()`), and the transfer's completion gives the memory back.
- The RAM is the same either way: the three spares move from the app into the library.
- A batch is dropped, with the overflow flag, when no spare is free, as with three transfers out today.
- The library also drops a batch when the DMA was too close to the slab to prove the swap in time (`slab_close` and `slab_stale` in the `ring stopped` log).
- Checking an image: the samples of a held transfer cannot be told from a DMA overwrite by the block headers (the DMA never writes the hole), so a stream check needs a known signal (a tone, checked on the host for steps and repeats).

Measured on the CoreBoard at 20 MS/s (HS port alone on its hub): 86 % of the CPU free against 80 % with the copy. Four runs of 300 s dropped no batch or one (the moment all three spares were out); none was refused as too close or stale. No repeated non-zero node in captures with forced gaps.

## osmosdr on the ESP32-S31: boot and flash layout

The image boots through MCUboot (sysbuild, `Kconfig.sysbuild`, `sysbuild.cmake`). `west flash` writes MCUboot at 0x2000 and the signed image into slot 0 at 0x20000. The release's `merged.bin` holds both, to write at 0x0.

- The flash layout and MCUboot's trimmed configuration are `apps/multiapp`'s (`boards/` includes the layout too): Espressif's 8 MB table, two 3840 KiB slots, MCUboot in 56 KB, ED25519.
- The image is signed with MCUboot's public development key (`root-ed25519.pem` in its tree) unless `-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=<key>` names another.
- In that layout the storage partition, with the crystal correction's settings, is at 0x7b0000. On v0.4.0-rc1 it was at 0xfb0000: a crystal calibration made then is not found, so calibrate again (there is no migration).
- The image has no software reset (no `CONFIG_REBOOT`, no shell, no watchdog), so nothing has to stop the ring's DMA before a CPU reset. A CPU reset does not reset that DMA, and MCUboot's second stage, loaded into TCM groups 1 to 3, would meet it in group 2.
- A fatal error halts. The reset button (and the UART bridge's RTS) pulls the chip's enable pin, which resets everything.

## osmosdr on the ESP32-S31: the cable

A first cable, with its data pair not kept twisted and whole, passed the chirp and worked at 12 Mbit/s. At 480 Mbit/s the host saw `device descriptor read/64, error -71`: the chip's receiver decoded not one start-of-frame packet at its boot squelch setting, and lost most packets at any lower one. With a proper cable the same image enumerates first time.

A USB stick plugged straight into J4, with the controller in host mode, showed the chip's own path clean: 620 of 620 descriptor reads over 13 of the 16 squelch settings, the boot value among them.

## osmosdr serial: resetting the MCH2022 badge

The stock RP2040 image resets the ESP32 into its download mode for esptool and keeps IO0 low until a reset into the app, which the RTS/DTR sequences do not always give. Its WebUSB request 0x23 does (`wValue` 0: app), for example with pyusb: `usb.core.find(idVendor=0x16D0, idProduct=0x0F9A).ctrl_transfer(0x21, 0x23, 0, 4, None)`.

At 2 MS/s the framed link through the FPGA averages 449.6 kS/s; [MCH2022 badge](../mch2022.md) has the rates of every link and baud rate.

<!-- nav-start -->
Previous: [Protocol](protocol.md) · Up: [osmosdr reference](index.md) · Next: [osmosdr serial](../../../apps/osmosdr/doc/serial.rst)
<!-- nav-end -->

### Wi-Fi and network

#### A zeroed interface

- **Problem.** The driver names its interface through a `NET_IF_DECLARE()` that `NET_DEVICE_DT_INST_DEFINE()` fills in. With that macro replaced it was a zeroed `net_if` of the module's own, which links and scans: scans never use it.
- **Symptom.** The first join crashed in `net_if_dormant_off()`.

#### The network receive stack

- **Problem.** The network receive stack overflowed on real traffic. 1024 bytes were enough for `vrt_49_2`, and the first router advertisement over Wi-Fi used all of them. It lies directly above `net_mgmt`'s stack in PSRAM, which an overflow would corrupt.
- **Symptom.** One update failed while such an image was connected.
- **Fix.** Now 2560, in PSRAM, peak 1680.
- **Check.** No update has failed since.

#### One IPv4 slot

- **Problem.** `CONFIG_NET_IF_MAX_IPV4_COUNT=1` went to NCM's interface, unused.
- **Symptom.** DHCP on Wi-Fi never finished. With `CONFIG_WIFI_STA_AUTO_DHCPV4` the result of a join comes only then.

#### The hal's name mapping

- **Problem.** The hal's name mapping ran too early: `zephyr_compat.h` maps Zephyr's Wi-Fi options to ESP-IDF's and comes first on every compile line, before an extension's own values.
- **Fix.** `ext/wifi_compat.h` runs it again.

### SD cards

#### Three cards, no writes

- **Problem.** None of three SD cards could test writes on the XIAO.
- **Symptom.** After the two below, a 32 GB card that reads fine in the WHY2025 badge's native SD mode holds MISO low whenever it is selected on the XIAO's SPI bus, power cycled or not, so even CMD0 reads 00.
- **Diagnosis.** It is not the slot: another 32 GB card passed writes there in October, and the 4 GB one below initialized. The card was sent only reset and identify commands.
- **Fix.** None. The card's behavior is not explained.

#### Two faulty cards

- **Problem.** One, sold as 64 GB, presents 1.9 GB and sets the high capacity bit, yet is byte addressed. So LBA n reads sector n/512, and `/SD:` reports "FS is invalid".
- **Problem.** One, 4 GB, went read-only without saying so: every write is acknowledged, with no error at any level, and the old data reads back, in a host's card reader too.
- **Symptom.** On the 4 GB card, 4 MiB "written" in 0.6 s were gone after a remount, and Linux said "not properly unmounted" at every mount, since the flag never clears.
- **Check.** Both behave so on the standalone image as well. Before suspecting the driver, read whole sectors and write one.

### MicroPython port and display

#### The standalone app on the Communicator

- **Problem.** The standalone app no longer fit the Communicator, by 32 bytes: "DRAM image overlaps the ring banks", with code that had come in since (`corr_model` and friends in `lib/esp_sdr`).
- **Fix.** The board's fragment gives up 64 bytes of the kernel heap's 15872, which the loader's `extconfig.py` pass is told to ignore.
- **Check.** That heap's peak cannot be read on the image (no runtime statistics). It boots and runs the whole set of tests above, and 13312 once failed to bring USB up, so there is not much more to take from it.

#### waterfall on the Communicator

- **Problem.** Its rows take 130 of the 142-pixel panel's 124, which left a plot of no height.
- **Symptom.** `waterfall` did not start on the Communicator, as an app or standalone: `ValueError` from `framebuf.FrameBuffer` in `gnuradio/qtgui.py`. `spectrum` started, with 6 pixels of plot under each label.
- **Fix.** Now `_layout.fit()` puts plots that would get less than 30 pixels beside the rows, using the panel's width. Displays with room keep the stack.

#### Wrong colours

- **Problem.** The extension looked for the board's Kconfig fragment under a wrong name, because `BOARD_QUALIFIERS` has no leading slash, so `CONFIG_LV_COLOR_16_SWAP` was missing.
- **Symptom.** Colours were wrong, and nothing said so. The panel worked, in the wrong colours.
- **Fix.** A missing fragment now fails configure.

#### esdr.init() during a capture

- **Problem.** `esdr.init()` with a capture running never returns. It waits for the radio's lock, which the running ring holds, and Ctrl-C cannot reach it. The standalone app has the same code.
- **Symptom.** The REPL goes silent.
- **Fix.** Not fixed: stop the capture first.

#### os.rename()

- **Problem.** The port's `os.rename()` cannot work. `zephyr_fs_make_path()` returns one shared buffer, so both names are the second one. The standalone app does the same.
- **Symptom.** It fails with ENOENT.
- **Fix.** Not fixed.

#### Long prints

- **Problem.** `uart_poll_out()` on CDC-ACM discards what does not fit its TX buffer unless flow control is on, and the REPL's output goes that way. The standalone app does the same.
- **Symptom.** Long prints lose their middle.
- **Fix.** Not fixed: with flow control, a print with no host attached could block for good.

### Memory rules

The rules behind these three are in [Code placement](../../dev/code-placement.md).

#### PHY code with the cache off

- **Problem.** The ROM calls PHY code with the cache off.
- **Symptom.** With `phy`'s code in PSRAM, a reboot with the radio up ended in a double exception (reset reason 16, not the software reset's 12). The fault was an illegal instruction in `ram_chip_i2c_readReg`, on the way down in `rtc_clk_cpu_set_to_default_config`.
- **Fix.** This placed blob code in internal RAM.
- **Check.** `test_reset_was_clean` watches for it.

#### Atomics in PSRAM

- **Problem.** Atomics in PSRAM are not atomic (`hello atomic`).
- **Fix.** Local Zephyr fix.

#### Flash access from a PSRAM stack

- **Problem.** No flash access from a PSRAM stack: the app's `main()` raced the loader's `app_usb_init()` and ran MCUboot's image check on its PSRAM stack.
- **Symptom.** Double fault; the board hung after some app switches.

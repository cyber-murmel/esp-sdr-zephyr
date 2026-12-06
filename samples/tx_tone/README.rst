.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_tx_tone:

#######
tx_tone
#######

.. nav-start

Previous: `Shell command details <../../doc/apps/rfprobe/commands.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `ESP-SDR half duplex VITA 49.2 over Ethernet <../../apps/vrt_49_2/README.rst>`__

.. nav-end

App type: standalone (see `Operating modes <../../doc/samples/modes.md>`__ and the `glossary <../../doc/glossary.md>`__).

A steady tone from the transmitter of an ESP32-S3 or ESP32-S31, the smallest use of the transmit
API (``esp_sdr_tx.h``), written to be copied. Read it to transmit one tone into a load. You need a
cable, an attenuator or a shielded load on the antenna port.

Overview
********

.. warning::

   This sample transmits. Run it only into a cable, an attenuator or a shielded load on the
   antenna port, never into an antenna you have not checked against the rules of your country.

   The tone starts at the weakest power the API has. The image does not transmit at all unless
   ``CONFIG_TX_TONE_ENABLE=y`` is set when you build it.

   The band rules: the 2.4 GHz ISM band is 2400 to 2483.5 MHz. There, unlicensed devices may
   transmit within the power limits of the country (in the EU EN 300 328, in the US FCC part
   15.247). Outside it, and in the amateur band 2400 to 2450 MHz without a licence, transmitting
   is not allowed. The default LO is 2440 MHz; leave it in the ISM band.

``main()`` starts the radio and tunes it. When ``CONFIG_TX_TONE_ENABLE`` is set, it then transmits
a tone for ``CONFIG_TX_TONE_SECONDS``, ``CONFIG_TX_TONE_OFFSET_KHZ`` above the LO. Then it stops.
The chips differ in how the carrier is made, and that is the only ``#if`` of ``src/main.c``:

- **ESP32-S3**: the DAC plays a bank of I/Q words in a loop. The calls are
  ``esp_sdr_tx_loop_begin()`` and ``esp_sdr_tx_loop_buf()``. They are followed by
  ``esp_sdr_tx_loop_start()`` and ``esp_sdr_tx_loop_end()``.

  - The bank holds a whole number of periods of the tone (``esp_sdr_tone_period()``,
    ``esp_sdr_tone_phase()``), so the loop has no phase jump.
  - The power step is the weakest one, ``esp_sdr_tx_set_gain(0)``, with a low digital amplitude.

- **ESP32-S31**: the PHY's own tone generator, ``esp_sdr_tx_tone_start()`` at the largest
  attenuation. For samples of your own it has the paced stream ``esp_sdr_tx_paced_start()``
  (``esp_sdr_paced.h``; ``tests/integration/esp_sdr_tx_paced_api`` shows it).

The ESP32-C6 and C5 have no tone call, only the paced stream; the sample leaves them out.

The front end switches to transmit in ``esp_sdr_tx_loop_begin()``, before the bank is filled. So
the time on air is ``CONFIG_TX_TONE_SECONDS`` plus the time to fill the bank. The S3 loop API
cannot fill before it begins.

Safe by default: why a Kconfig option
=====================================

Starting the tone from a shell command would need a USB shell in the image, and a typo in a
command is one keystroke from transmitting. A Kconfig option is a decision made when the image is
built. A flashed image that was built without it cannot transmit. ``sample.yaml`` builds it that
way (``build_only``), so twister never transmits.

Hardware
********

- ESP32-S3: ``xiao_esp32s3/esp32s3/procpu`` and ``communicator_badge/esp32s3/procpu``.
- ESP32-S31: ``esp32s31_function_coreboard/esp32s31/hpcore`` and
  ``ues31s043h800v480c_u/esp32s31/hpcore``. The ESP32-S31 transmits from 2200 to 2900 MHz
  (S, `Tuning <../../doc/radio/tuning.md>`__).
- To see the tone, put a receiver on the other end of the cable and tune it to LO plus offset. The
  receiver can be a second board running `capture <../capture/README.rst>`__, or an SDR.

Build and flash
***************

.. code-block:: console

   # Check what it would do; transmits nothing.
   west build -b xiao_esp32s3/esp32s3/procpu esp-sdr-zephyr/samples/tx_tone
   # Transmit, into a load.
   west build -b xiao_esp32s3/esp32s3/procpu esp-sdr-zephyr/samples/tx_tone -- -DCONFIG_TX_TONE_ENABLE=y
   west flash

The options ``CONFIG_TX_TONE_FREQ_MHZ`` (LO), ``CONFIG_TX_TONE_OFFSET_KHZ`` and
``CONFIG_TX_TONE_SECONDS`` set what is sent.

Output format
*************

Console of the ESP32-S3 on the USB-Serial-JTAG port, built with ``CONFIG_TX_TONE_ENABLE=y``:

.. code-block:: console

   tx_tone: ready
   tx_tone: DAC loop of 16320 words, tone at +1000000 Hz, gain step 0
   tx_tone: on air at 2440 MHz for 10 s
   tx_tone: off

On the ESP32-S31 the second line is ``tx_tone: PHY tone generator, carrier
+1000 kHz, attenuation 127/4 dB``. Without the option the image prints ``tx_tone: ready`` and
``tx_tone: not transmitting, CONFIG_TX_TONE_ENABLE is off (see the README)``.

Results
*******

This sample has no results of its own (not measured). The transmit paths it calls are measured on
`Transmit <../../doc/samples/transmit.md>`__.

Limitations
***********

- The S3 build turns on PSRAM and SMP like the other S3 apps. The tone needs neither, because the
  DAC loop is played by DMA. This build has only been built, not run on a board with them.
- The S31 has no PSRAM or SMP here.

See also
********

- `Transmit <../../doc/samples/transmit.md>`__: loop transmit and the carrier behind this sample.
- `Paced streams <../../doc/samples/paced.md>`__: the stream ``esp_sdr_tx_paced_start()`` starts.
- `capture <../capture/README.rst>`__: a receiver to watch the tone with.
- `Build and flash <../../doc/apps/build-and-flash.md>`__: the steps all apps share.

.. nav-start

Previous: `Shell command details <../../doc/apps/rfprobe/commands.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `ESP-SDR half duplex VITA 49.2 over Ethernet <../../apps/vrt_49_2/README.rst>`__

.. nav-end

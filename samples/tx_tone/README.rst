.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_tx_tone:

#######
tx_tone
#######

.. nav-start

Previous: `Shell benches <../../doc/apps/rfprobe/benches.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `vrt_49_2 on the ESP32-S3 <../../apps/vrt_49_2/doc/s3.rst>`__

.. nav-end

App type: standalone (see `Operating modes <../../doc/samples/modes.md>`__ and the `glossary <../../doc/glossary.md>`__).

A steady tone from the transmitter of an ESP32-S3 or ESP32-S31, the smallest use of the
transmit API (``esp_sdr_tx.h``), written to be copied.

.. warning::

   This sample transmits. Run it only into a cable, an attenuator or a shielded load on the
   antenna port, never into an antenna you have not checked against the rules of your country.
   The tone starts at the weakest power the API has, and the image does not transmit at all
   unless ``CONFIG_TX_TONE_ENABLE=y`` is set when you build it. The band rules: the 2.4 GHz ISM
   band is 2400 to 2483.5 MHz, where unlicensed devices may transmit within the power limits of
   the country (in the EU EN 300 328, in the US FCC part 15.247); outside it, and in the
   amateur band 2400 to 2450 MHz without a licence, transmitting is not allowed. The default
   LO is 2440 MHz; leave it in the ISM band.

Overview
********

``main()`` starts the radio, tunes it, and, when ``CONFIG_TX_TONE_ENABLE`` is set, transmits a
tone ``CONFIG_TX_TONE_OFFSET_KHZ`` above the LO for ``CONFIG_TX_TONE_SECONDS``. Then it stops.
The chips differ in how the carrier is made, and that is the only ``#if`` of ``src/main.c``:

- **ESP32-S3**: the DAC plays a bank of I/Q words in a loop
  (``esp_sdr_tx_loop_begin()``, ``esp_sdr_tx_loop_buf()``, ``esp_sdr_tx_loop_start()``,
  ``esp_sdr_tx_loop_end()``). The bank holds a whole number of periods of the tone
  (``esp_sdr_tone_period()``, ``esp_sdr_tone_phase()``), so the loop has no phase jump. The
  power step is the weakest one, ``esp_sdr_tx_set_gain(0)``, with a low digital amplitude.
- **ESP32-S31**: the PHY's own tone generator, ``esp_sdr_tx_tone_start()`` at the largest
  attenuation. For samples of your own it has the paced stream ``esp_sdr_tx_paced_start()``
  (``esp_sdr_paced.h``; ``tests/integration/esp_sdr_tx_paced_api`` shows it).

The ESP32-C6 and C5 have no tone call, only the paced stream; the sample leaves them out.
The S3 build turns on PSRAM and SMP like the other S3 apps, although the tone needs neither (the DAC
loop is played by DMA); it has only been built, not run on a board with them. The S31 has no
PSRAM or SMP here.

The front end switches to transmit in ``esp_sdr_tx_loop_begin()``, before the bank is filled, so
the time on air is ``CONFIG_TX_TONE_SECONDS`` plus the time to fill the bank (the S3 loop API
cannot fill before it begins).

Safe by default: why a Kconfig option
*************************************

Starting the tone from a shell command would need a USB shell in the image, and a typo in a
command is one keystroke from transmitting. A Kconfig option is a decision made when the image
is built: a flashed image that was built without it cannot transmit, and ``sample.yaml`` builds
it that way (``build_only``), so twister never transmits.

Building and running
********************

.. code-block:: console

   # Check what it would do; transmits nothing.
   west build -b xiao_esp32s3/esp32s3/procpu esp-sdr-zephyr/samples/tx_tone
   # Transmit, into a load.
   west build -b xiao_esp32s3/esp32s3/procpu esp-sdr-zephyr/samples/tx_tone -- -DCONFIG_TX_TONE_ENABLE=y
   west flash

Other boards: ``communicator_badge/esp32s3/procpu``, and for the ESP32-S31
``esp32s31_function_coreboard/esp32s31/hpcore`` and ``ues31s043h800v480c_u/esp32s31/hpcore``. The
options ``CONFIG_TX_TONE_FREQ_MHZ`` (LO), ``CONFIG_TX_TONE_OFFSET_KHZ`` and
``CONFIG_TX_TONE_SECONDS`` set what is sent. The ESP32-S31 transmits from 2200 to 2900 MHz. To
see the tone, put a receiver (a second board running `capture <../capture/README.rst>`__, an SDR)
on the other end of the cable and tune it to LO plus offset.

Expected output
***************

Console of the ESP32-S3 on the USB-Serial-JTAG port, built with ``CONFIG_TX_TONE_ENABLE=y``:

.. code-block:: console

   tx_tone: ready
   tx_tone: DAC loop of 16320 words, tone at +1000000 Hz, gain step 0
   tx_tone: on air at 2440 MHz for 10 s
   tx_tone: off

On the ESP32-S31 the second line is ``tx_tone: PHY tone generator, carrier
+1000 kHz, attenuation 127/4 dB``. Without the option the image prints ``tx_tone: ready`` and
``tx_tone: not transmitting, CONFIG_TX_TONE_ENABLE is off (see the README)``.

.. nav-start

Previous: `Shell benches <../../doc/apps/rfprobe/benches.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `vrt_49_2 on the ESP32-S3 <../../apps/vrt_49_2/doc/s3.rst>`__

.. nav-end

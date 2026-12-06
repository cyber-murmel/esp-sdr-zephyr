.. SPDX-License-Identifier: GPL-3.0-or-later

.. _esp_sdr_usb_bulk_iq:

###########
usb_bulk_iq
###########

.. nav-start

Previous: `lora internals <../../doc/apps/lora-internals.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `link <../../apps/link/README.rst>`__

.. nav-end

App type: radio interface (see `Operating modes <../../doc/samples/modes.md>`__ and the `glossary <../../doc/glossary.md>`__).

The ESP32-S3 receives I/Q with the esp_sdr ring and streams it to the host over a vendor USB bulk
IN endpoint. Read it to copy the smallest receive stream to a host. You need a XIAO ESP32S3 or a
Hackaday Communicator with its OTG port cabled to the host.

Overview
********

``tools/iq_read.py`` reads the stream and prints the byte rate.

- **Receive**: ``esp_sdr_ring_run()`` from ``esp_sdr_ring.h``, the gapless 16 MS/s ring. It is
  decimated by ``CONFIG_USB_IQ_DECIM`` (default 128, 125 kS/s). It runs on a thread pinned to CPU 1
  and calls ``sink()`` with int16 I/Q, full scale 16384.
- **Hand-over**: ``sink()`` copies the samples into 4 KiB blocks and wakes a thread on CPU 0.
  The thread queues them on the endpoint (Limitations says what happens when the host is slow).
- **USB**: ``src/usb_iq.c`` is one vendor interface with one bulk IN endpoint, on Zephyr's
  sample device setup (``sample_usbd_init_device()``). The port is full speed (Limitations has the
  rate). The stream runs while the host has the device configured.
- **Console**: stays on the USB-Serial-JTAG port, which the OTG controller does not touch.

``apps/chancap`` is the full version (VITA 49.2 packets, a CDC-ACM shell, DFU); read
``apps/chancap/src/usb_cc.c`` for what this sample leaves out.

Hardware
********

- A XIAO ESP32S3 or a Hackaday Communicator, with its OTG USB port to the host. The board names
  are ``xiao_esp32s3/esp32s3/procpu`` and ``communicator_badge/esp32s3/procpu``.
- The ring is an ESP32-S3 feature, so no other chip builds this sample.
- An antenna shows more than receiver noise.

Build and flash
***************

.. code-block:: console

   west build -b xiao_esp32s3/esp32s3/procpu esp-sdr-zephyr/samples/usb_bulk_iq
   west flash
   python3 esp-sdr-zephyr/samples/usb_bulk_iq/tools/iq_read.py --seconds 5 --out iq.bin

The host tool needs pyusb (``python3-usb``, in the nix shell) and permission to open ``2fe3:0006``.
The udev rules of `Build and flash <../../doc/apps/build-and-flash.md>`__, "USB IDs and host
access", match the vendor id 2fe3, so they cover this product id too.

- The sample has its own product id, 0006, because the apps' 0005 is what ``west dfu`` looks for.
  So ``west dfu`` does not find this board.
- ``--bytes N`` reads a number of bytes instead of seconds.
- ``--out`` writes the raw samples. ``numpy.fromfile("iq.bin", "<i2").reshape(-1, 2)`` reads them
  back as I/Q columns.
- The options ``CONFIG_USB_IQ_FREQ_MHZ`` (default 2412) and ``CONFIG_USB_IQ_DECIM`` set the tuning
  and the rate.

Output format
*************

Console of the board, once the host has enumerated it and while ``iq_read.py`` reads:

.. code-block:: console

   usb_bulk_iq: ready, 2412 MHz, 125 kS/s
   usb_bulk_iq: streaming
   usb_bulk_iq: 500 kB/s, 0 blocks dropped

The last line repeats every second. ``iq_read.py`` prints a line such as
``2500000 bytes in 5.00 s: 500.0 kB/s, 125.0 kS/s of I/Q pairs``.
Stream format: little endian int16 pairs I0 Q0 I1 Q1 ..., no framing. So a dropped block (counted
on the console only) is a jump in the signal.

Results
*******

The USB rates of each board are in `Rate measurements <../../doc/dev/rate-measurements.md>`__. This
sample has no run of its own recorded (not measured).

Limitations
***********

- The port is full speed: a bulk endpoint carries about 1 MB/s at best (S), so the default rate is
  500 kB/s.
- When the host does not keep up, the sink writes a block again instead of queueing it and counts
  it as dropped.

See also
********

- `Snapshots <../../doc/samples/snapshots.md>`__: the other way to take samples, one capture.
- `Rate measurements <../../doc/dev/rate-measurements.md>`__: the USB rates of each board.
- `Build and flash <../../doc/apps/build-and-flash.md>`__: USB IDs and host access.

.. nav-start

Previous: `lora internals <../../doc/apps/lora-internals.md>`__ · Up: `Apps <../../doc/apps/index.md>`__ · Next: `link <../../apps/link/README.rst>`__

.. nav-end

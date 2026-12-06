zsdr host tools @VERSION@

The host tools of zsdr (https://github.com/cyber-murmel/zsdr, documentation
at https://zsdr.computer-in.love) for a Linux PC without Nix: x86_64 and glibc 2.38 or newer
(Ubuntu 24.04, Debian 13, Fedora 39). GPL-3.0-or-later, see LICENSE.

bin/: C programs, ready to run. libusb is linked in, nothing else is needed.

  zsdr_usb    the osmosdr app's USB link: info, throughput tests, receive to a file, transmit
  vrt_udp     receive the ESP32-S31's VITA 49.2 stream (apps/vrt_49_2) over UDP as raw cs8
  vrt_fake    a stand-in for that board on the loopback, to try vrt_udp without one
  vrt_tx      send a sample stream to the ESP32-S31's transmit stream (apps/vrt_49_2)
  tx_fake     a stand-in for that board on the loopback, to try vrt_tx without one
  udp_tx      paced UDP packets for tests/bench/rxbench
  qam_sim     host check of the link PHY (apps/link)
  ofdm_sim    host check of the OFDM link (apps/link)

zsdr_usb, vrt_udp, vrt_tx and udp_tx print their usage with -h. The options of all of them are
in the header of their source (apps/<app>/tools/*.c and tests/bench/<app>/tools/*.c in the
repository). qam_sim and ofdm_sim run their simulation without arguments.

apps/<app>/tools/ and tests/bench/<app>/tools/: the Python tools, as in the repository, where
some import their siblings and some another app's tools. Run them with python3, for example
python3 apps/osmosdr/tools/zsdr_scope.py. Their Python packages (pip, or your distribution's):

  numpy and pyserial   most of them: serial links, captures and checks
  pyusb                chancap_bridge.py, zsdr_serial.py, zsdr_pcap.py (and libusb 1.0)
  pyzmq                chancap_bridge.py
  matplotlib           gapless.py
  Pillow               zsdr_lab.py
  PyYAML               mkegg.py
  GNU Radio 3.10 with gr-osmosdr and PyQt5
                       zsdr_scope.py, zsdr_gr_pcap.py, zsdr_lab.py (apt install gnuradio
                       gr-osmosdr; they need the SoapySDR module, see the release notes)

A few development tools (prof.py, le_ref.py, gen_tone_table.py, zsdr_gr_pcap.py) read files of the
repository around them and work only in a checkout.

Left out, in the source tree (apps/<app>/tools/ of the repository): the Python scripts under
apps/micropython/tools/bench/, the launcher osmosdr/tools/zsdr_scope.sh, pcap/tools/zsdr_burst.lua
(a Wireshark dissector), the C sources and the vrt_49_2 Makefile of the host tools; the tests of
vrt_49_2 (test_tx, the loopback scripts) are in tests/host/vrt_49_2/.

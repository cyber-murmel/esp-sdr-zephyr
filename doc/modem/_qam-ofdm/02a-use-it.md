## Use it

Run `link server` on the receiving board and `link client` on the other. The client's `-m` picks the modulation, `-f` the code and `-w` single frames or pairs. `link set phy 1` on both boards makes the MAC use OFDM. A blind stream without ACKs is `link client 0xff -s <us>`, or `link_perf.py run --dst 0xff --stream <us>` from the host. The full command lines are in the [link](../../../apps/link/README.rst) README.

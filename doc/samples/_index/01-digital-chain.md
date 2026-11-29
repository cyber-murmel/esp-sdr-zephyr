## The digital chain

The flowchart follows `apps/vrt_49_2` (S3 variant): receive from the ADC to a host sample, transmit from a host
sample to the DAC. Its labels name that app's path (`vrt_rx.c`, `transport_udp.c`, USB CDC-NCM);
the packet types and sample formats are in [vrt_49_2 on the ESP32-S3](../../../apps/vrt_49_2/doc/s3.rst). The analog
blocks before the ADC and after the DAC are in [Transceiver](../../radio/transceiver.md).

```mermaid
flowchart LR
    subgraph RX["RX: radio to host sample"]
        direction TB
        R1["`**Analog receive path**
The radio, Part 1`"]
        R2["`**ADC**
10-bit I/Q`"]
        R3["`**Capture engine**
HW fills a DRAM bank`"]
        R4["`**esp_sdr_rx**
raw / CIC decimate / fold`"]
        R5["`**iq_pack**
8/12/16-bit packing`"]
        R6["`**vrt_rx.c**
VITA 49.2 packet`"]
        R7["`**transport_udp.c**
UDP/IPv6 send`"]
        R8["`**USB CDC-NCM**
cdc_ncm_eth0 + UDC dwc2`"]
        R9["`**Host NIC**
esdr0`"]
        R10["`**esp_sdr_lab.py / vrt_rx.py**
decode to IQ samples`"]
        R1 --> R2 --> R3 --> R4 --> R5 --> R6 --> R7 --> R8 --> R9 --> R10
    end

    subgraph TX["TX: host sample to radio"]
        direction TB
        T1["`**esp_sdr_lab.py txstream / vrt_tx.py**
encode VITA packets`"]
        T2["`**Host NIC**
esdr0`"]
        T3["`**USB CDC-NCM**
UDC dwc2 + cdc_ncm_eth0`"]
        T4["`**vrt_tx.c**
UDP recv, decode, timestamp`"]
        T5["`**PSRAM ring buffer**
sample queue`"]
        T6["`**Bank fill**
leader filler, PIE/C interp
into the idle bank`"]
        T7["`**2 DAC banks**
loop mode, bank flip`"]
        T8["`**DAC**
10-bit I/Q`"]
        T9["`**Analog transmit path**
The radio, Part 1`"]
        T1 --> T2 --> T3 --> T4 --> T5 --> T6 --> T7 --> T8 --> T9
    end
```

### Receive chain

The dump engine writes raw I/Q words straight into the selected DRAM bank, and the CPU touches
no sample until the snapshot is complete ([Snapshots](../snapshots.md)). `esp_sdr_rx` then reads the
words raw, CIC-decimated or folded, and `iq_pack` packs them into 8, 12 or 16-bit items.

`vrt_rx.c` puts the items into VITA 49.2 packets, and `transport_udp.c` sends them over UDP/IPv6
through USB CDC-NCM (`cdc_ncm_eth0` on the dwc2 device controller). On the host they arrive at the
network interface `esdr0`, where `esp_sdr_lab.py` or `vrt_rx.py` decode them to I/Q samples.
[Host transports](../transports.md) describes the link.

### Transmit chain

On the host, `esp_sdr_lab.py txstream` or `vrt_tx.py` encode VITA 49.2 packets and send them through
`esdr0` and USB CDC-NCM. `vrt_tx.c` receives them over UDP, decodes them, places them by their
timestamps and queues the samples in a ring in PSRAM.

The bank fill (the leader's filler, interpolating with PIE or in C) writes the idle one of two DAC
banks, and the DAC plays the banks in loop mode, flipping between them. The mechanism is in
[Gapless streaming](../transmit.md#gapless-streaming).

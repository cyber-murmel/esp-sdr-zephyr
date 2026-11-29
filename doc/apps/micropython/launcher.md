# Launcher and apps

<!-- nav-start -->
Previous: [micropython reference](index.md) · Up: [micropython reference](index.md) · Next: [GRC blocks and packet flowgraphs](grc-blocks.md)
<!-- nav-end -->

Part of the reference of [micropython](../../../apps/micropython/README.rst); the other pages are [GRC blocks and packet flowgraphs](grc-blocks.md), [The esdr module and bench scripts](esdr-module.md), [Bundled apps: Data link and Pcap](apps-datalink-pcap.md), [Bundled apps: Scan](apps-scan.md), [Boards: ESP32-C5 coordinator and badges](boards-c5-badges.md), [Boards: VIEWE ESP32-S31](boards-s31.md).

## Launcher and apps

The board starts into a menu of apps; the knob selects one and starts it.

### App format

An app is laid out as in the [badge.team hatchery](https://badge.team/docs/hatchery/): a
folder whose `__init__.py` runs the app when imported, and whose `metadata.json` describes
it:

```json
{
  "name": "Waterfall",
  "description": "A gapless waterfall of 250 kHz.",
  "category": "receive",
  "author": "esp-sdr",
  "revision": 1
}
```

| Key | Meaning |
| --- | --- |
| `category` | the menu's section (`receive` and `transmit` come first) |
| `"hidden": true` | keeps the app out of the menu |
| `"needs"` | an `esdr` function: the app stays out of the menu where the board's module lacks it (Bursts needs `trig_start`) |

### Apps from GRC

`tools/mkegg.py flowgraph.grc --category receive` makes the folder of a GRC flowgraph:

- the flowgraph;
- its export (`grcc`, unmodified);
- an `__init__.py` that runs the export's `main()`;
- the metadata from the flowgraph's options (title, description, author).

Run it again after changing the flowgraph; the revision goes up when the export changes.

### The menu

The menu lists the folders in `apps/` on the FLASH and SD drives (copy an app's folder there
over USB) and the apps bundled with the image, `eggs/`:

- **Spectrum** and **Waterfall**: 125 kS/s to 5 MS/s in 13 steps (the nearest the radio has
  where it lacks one), gapless where the radio streams them, else from snapshots; or 20, 40 and
  80 MS/s: the snapshots in the gapless stream where the radio has it, else snapshots.
- **Constellation**.
- **Receiver**: tabs, radio buttons, a check box.
- **Tone**: transmits.
- **Data link**: two-way messages ([Data link](apps-datalink-pcap.md#data-link)).
- **Pcap**: Bluetooth LE and 802.15.4 packets in a table ([Pcap](apps-datalink-pcap.md#pcap)).
- **Scan**: a panorama of everything the radio tunes ([Scan](apps-scan.md#scan)).
- **Bursts**, on the WHY2025 and MCH2022 badges: 80 MHz in channels, not a GRC export. The
  gapless stream in 40 channels with a burst detector each (`esdr.chan_power()` and
  `esdr.chan_bursts()`) where the radio streams it; else, or by its chooser, 64 channels of
  triggered snapshots (`esdr.trig_get()` and `esdr.channelize()`).

The bundled apps are frozen; `tools/eggs_index.py` turns their `metadata.json` files into the
index the menu reads.

### App lifecycle

- Each app runs in a fresh interpreter: the launcher keeps the choice across a soft reset
  (`esdr.next_app()`), `main.py` runs the app, and when the app ends another soft reset
  brings the menu back with the app selected.
- That soft reset also resets the radio: every stream stops and its settings (frequency, gain,
  filter, channel bandwidth) go back to those `esdr.init()` found, so no app inherits
  another's (`esp_sdr_reset_settings()`).
- On the WHY2025 badge the C6 gets `ESDR_REQ_RESET`, and `esdr.radio_state()` shows what it
  holds.
- An app that fails shows its error until the knob is pressed; the traceback is on the console.

### Ending an app

- Holding the knob for 1.5 s ends an app and returns to the menu, as Ctrl-C does (a GRC export's
  SIGINT handler stops the flowgraph).
- Ctrl-C on the console ends an app or the menu into the REPL.
- Holding the knob while nothing runs (the REPL waits), or again within 5 s when an app ignored
  the first hold, restarts the board.

## Without a display

On a board without a display (no LVGL in the image, the C5), or with a file
`/FLASH:/headless` on the S3, a Qt GUI export runs on the console
(`modules/gnuradio/_console.py`).

`QApplication.exec_()` lists the controls of every tab page with numbers, prints QT GUI Label
values as they change, and runs the display loop's work (timers, packet radios, messages) from a
timer while lines typed at the console work the controls:

```
N           press push button N, toggle check box N, choose radio button N
N VALUE     set range N, choose N's option (label or index), set entry N, check box N
            to 1 or 0; for a QT GUI Msg Push Button, send VALUE instead of its own value
?           the controls again
!STATEMENT  run a Python statement
```

Ctrl-C ends the flowgraph as the knob does (the export's SIGINT handler). Sinks are not shown.

<!-- nav-start -->
Previous: [micropython reference](index.md) · Up: [micropython reference](index.md) · Next: [GRC blocks and packet flowgraphs](grc-blocks.md)
<!-- nav-end -->

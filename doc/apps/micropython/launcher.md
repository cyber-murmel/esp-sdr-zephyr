# Launcher and apps

<!-- nav-start -->
Previous: [micropython reference](index.md) · Up: [micropython reference](index.md) · Next: [GRC blocks and packet flowgraphs](grc-blocks.md)
<!-- nav-end -->

Add your own app to the board's launcher menu, start it and end it again, or run a Qt GUI export with no display. You need a board with the [micropython](../../../apps/micropython/README.rst) image and its REPL on the console.

## Goal

The board starts into a menu of apps. The knob selects one and starts it. You make an app, copy it to the board and run it from the menu.

## Before you start

- A board running the image, and a flowgraph exported from GNU Radio Companion if the app is to come from one.
- The board's drives as USB mass storage ([Storage and USB](../../../apps/micropython/README.rst)).

## Steps

### Lay out the app

An app is laid out as in the [badge.team hatchery](https://badge.team/docs/hatchery/). It is a folder whose `__init__.py` runs the app when imported and whose `metadata.json` describes it:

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
| `"needs"` | an `esdr` function; without it in the board's module the app stays out of the menu |

Bursts needs `trig_start`.

### Make an app from GRC

`tools/mkegg.py flowgraph.grc --category receive` makes the folder of a GRC flowgraph:

- the flowgraph;
- its export (`grcc`, unmodified);
- an `__init__.py` that runs the export's `main()`;
- the metadata from the flowgraph's options (title, description, author).

Run it again after changing the flowgraph. The revision goes up when the export changes.

### Copy it to the board

Copy the app's folder over USB into `apps/` on the FLASH or SD drive. The menu lists the folders there and the apps bundled with the image (`eggs/`). The bundled apps are frozen. `tools/eggs_index.py` turns their `metadata.json` files into the index the menu reads.

### Start and end it

Select the app with the knob. To end it:

- Hold the knob for 1.5 s: the app ends and the menu returns, as with Ctrl-C (a GRC export's SIGINT handler stops the flowgraph).
- Press Ctrl-C on the console: it ends an app or the menu into the REPL.
- Hold the knob while nothing runs (the REPL waits), or again within 5 s when an app ignored the first hold: the board restarts.

## The menu

The bundled apps are:

- **Spectrum** and **Waterfall**: 125 kS/s to 5 MS/s in 13 steps (the nearest the radio has, where it lacks one). They are gapless where the radio streams the rate, else from snapshots.
- The same two at 20, 40 and 80 MS/s: the snapshots in the gapless stream where the radio has it, else snapshots.
- **Constellation**.
- **Receiver**: tabs, radio buttons, a check box.
- **Tone**: transmits.
- **Data link**: two-way messages ([Data link](apps-datalink-pcap.md#data-link)).
- **Pcap**: Bluetooth LE and 802.15.4 packets in a table ([Pcap](apps-datalink-pcap.md#pcap)).
- **Scan**: a panorama of everything the radio tunes ([Scan](apps-scan.md#scan)).
- **Bursts**, on the WHY2025 and MCH2022 badges: 80 MHz in channels, not a GRC export.

:::{dropdown} Bursts channels
The gapless stream in 40 channels with a burst detector each (`esdr.chan_power()` and `esdr.chan_bursts()`) where the radio streams it. Else, or by its chooser, 64 channels of triggered snapshots (`esdr.trig_get()` and `esdr.channelize()`).
:::

:::{dropdown} App lifecycle
Each app runs in a fresh interpreter. The launcher keeps the choice across a soft reset (`esdr.next_app()`), `main.py` runs the app, and when the app ends another soft reset brings the menu back with the app selected.

That soft reset also resets the radio. Every stream stops and its settings (frequency, gain, filter, channel bandwidth) go back to those `esdr.init()` found, so no app inherits another's (`esp_sdr_reset_settings()`).

On the WHY2025 badge the C6 gets `ESDR_REQ_RESET`, and `esdr.radio_state()` shows what it holds.
:::

## Without a display

A board without a display has no LVGL in the image, as the C5. On the S3 a file `/FLASH:/headless` does the same. There a Qt GUI export runs on the console (`modules/gnuradio/_console.py`).

`QApplication.exec_()` lists the controls of every tab page with numbers and prints QT GUI Label values as they change. It runs the display loop's work (timers, packet radios, messages) from a timer. Lines typed at the console work the controls:

```
N           press push button N, toggle check box N, choose radio button N
N VALUE     set range N, choose N's option (label or index), set entry N, check box N
            to 1 or 0; for a QT GUI Msg Push Button, send VALUE instead of its own value
?           the controls again
!STATEMENT  run a Python statement
```

Ctrl-C ends the flowgraph as the knob does (the export's SIGINT handler). Sinks are not shown.

## Check

The app appears in the menu under its category, starts with the knob and returns to the menu when you end it.

## Troubleshooting

- **The app is not in the menu.** Its `metadata.json` has `"hidden": true`. Or the function its `"needs"` key names is missing from this board's `esdr` module.
- **An app that fails shows its error.** The error stays until the knob is pressed. The traceback is on the console.

## Further reading

- **Go deeper:** [Bundled apps: Data link and Pcap](apps-datalink-pcap.md): two bundled apps in detail.
- **Go deeper:** [Bundled apps: Scan](apps-scan.md): the panorama app.
- **Look up:** [The esdr module and bench scripts](esdr-module.md): the calls the apps use.

<!-- nav-start -->
Previous: [micropython reference](index.md) · Up: [micropython reference](index.md) · Next: [GRC blocks and packet flowgraphs](grc-blocks.md)
<!-- nav-end -->

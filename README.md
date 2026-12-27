# web-ir-sniffer

A universal infrared signal sniffer and decoder. A 38 kHz IR receiver module
captures remote-control signals, the firmware decodes them with the
IRremoteESP8266 library, prints every accepted code to the serial monitor and
serves a small web interface where codes can be reviewed, annotated, deleted,
copied and exported as a file.

![web-ir-sniffer web UI](screenshot.png)

## Motivation

The project was made as a quick way to harvest IR codes from any remote, put a
comment on each of them, and export the whole list into another project. Cheap
TSOP-package IR receivers make it easy to map arbitrary remotes onto
microcontroller projects without tedious manual work.

A typical example: a button-rich remote from a broken RGB LED strip can be
repurposed to control a WLED RGB lamp — but copy-pasting every code out of the
serial monitor and labeling it by hand is very inconvenient. With web-ir-sniffer
you simply press the buttons one after another, type comments in the web UI,
and export the result as a markdown table: then feed that table to a neural
network (for example, to generate a WLED configuration) or keep it in your own
notes such as Obsidian.

## Features

- Decodes common IR protocols (NEC, Sony, RC-5, SAMSUNG, ...). Noise frames
  with no valid payload and the junk all-ones NEC frame (`0xFFFFFFFFFFFFFFFF`)
  are filtered out — the latter even in accept-all mode; identical repeats
  within 500 ms are debounced.
- Runtime toggle **accept all codes (incl. unknown)** in the web UI — helps to
  diagnose remotes that emit partial or non-standard frames; off by default.
- Runtime toggle **update duplicates on repeat**: a repeated code merges all
  matching rows into one fresh entry at the top of the list (time = newest
  reception, comment = taken from the newest merged row that has one);
  enabling the toggle also collapses duplicates already accumulated in the
  list. While this mode is on, every row shows a separate column with the
  number of times its code was received; the counter lives in RAM only — it
  is neither exported nor stored. Off by default.
- Received-code times are real wall-clock time (HH:MM:SS) taken from the
  browser's clock: every poll sends `now`/`tz`, and the uptime timestamps of
  all entries — even those captured before the page was opened — are
  converted retroactively.
- Wi-Fi setup captive portal: on first boot (or when the saved network is
  lost) the device opens an access point `IR-Sniffer-Setup` — connect to it
  and open http://192.168.4.1 to scan networks and enter the password.
- Web UI at the assigned IP address: list of the last 48 received codes
  (time, protocol, bits, value in hex), auto-refresh once per second. The top
  bar ("WEB IR Sniffer" + device address, action buttons and toggles) stays
  fixed while a long list scrolls; the copyright footer is pinned to the
  bottom of the page even when the list is empty.
- Per-code comment field, saved on the device.
- Per-code delete button; header buttons: copy all to clipboard, download the
  whole list as a markdown table (`ir-codes.md`), clear the list, drop every
  code without comments, reset Wi-Fi settings.
- Drag & drop rows in the web UI to arrange codes into a custom sequence (e.g.,
  a remote-button sequence); the order is stored on the device and used by copy
  and export until a new code arrives.
- Sort controls under the toggles: arrange the list by date, comment or
  reception count (the latter only while duplicates merging is on), in
  ascending or descending order; when sorting by comment, entries with
  comments always stay above the empty ones regardless of direction; while
  sorting is active manual drag & drop is disabled and copy/export follow the
  current sort.
- Serial output of every accepted code in addition to the web UI.
- Optional **IR LED emitter**: connect an infrared emitting diode to D2
  (GPIO4). The `emit via IR LED` toggle is stored on the device (EEPROM, off
  by default) and adds a send button next to every received code that
  re-transmits it over IR.

## Hardware

| Part | Connection |
| --- | --- |
| Wemos D1 mini (ESP8266) | any ESP-8266 board works |
| IR receiver module (VS1838B / TSOP1838 / KY-022 ...) | OUT → D5 (GPIO14), VCC → 3V3, GND → GND |
| IR emitter diode (optional) | through a current-limiting resistor or driver → D2 (GPIO4), cathode → GND |

Tip: keep the wiring short and add a 10–100 µF capacitor across the
receiver's VCC/GND pins for a stable supply.

## Build & flash

Requires [PlatformIO](https://platformio.org/); the environment is `d1_mini`.

```sh
pio run -e d1_mini            # build the firmware
pio run -e d1_mini -t upload  # build and upload to the board
```

## Usage

1. Flash the firmware and power the board.
2. Join the Wi-Fi network `IR-Sniffer-Setup` and open http://192.168.4.1.
3. Pick your network, enter the password (empty for open networks), tap the
   Connect button. The device address (e.g. http://192.168.1.42) is shown in
   the portal response and in the serial monitor.
4. Open that address from a phone/PC on the same network, point your remote
   at the receiver — codes appear in the list. Label buttons via the comment
   field; delete stray entries with the ✕ button; use "Copy all" or
   "Download file" to take the data out.

## Web API

| Method | Path | Description |
| --- | --- | --- |
| GET | `/` | UI page (setup portal or code list depending on mode) |
| GET | `/networks` | scanned Wi-Fi networks (JSON) |
| POST | `/connect` | connect to a network (`ssid`, `pass`) |
| GET | `/codes` | received codes with comments (JSON); optional args `now` (browser epoch ms) and `tz` (UTC offset minutes) sync the device clock; optional `sort` (`date` / `comment` / `repeats`) with `dir` (`1` asc, `-1` desc) reorders the response |
| POST | `/comment` | save a comment for one code (`t`, `c`) |
| POST | `/delete` | delete one code entry (`t`) |
| POST | `/emit` | re-transmit a stored code via the IR LED (`t`); requires the emitter toggle to be on |
| POST | `/reorder` | store manual list order (`order`: comma-separated timestamps, top row first) |
| GET/POST | `/settings` | read or change toggles (POST args `accept=1` / `0`, `dedup=1` / `0`, `emit=1` / `0`; the emitter flag is persisted in EEPROM) |
| POST | `/clear` | clear the whole list and all comments |
| POST | `/clear-uncommented` | delete all entries without comments (commented ones are kept); response carries `kept`/`removed` counts |
| GET | `/export` | download the list as a markdown table (`ir-codes.md`); honors the same `sort` / `dir` args as `/codes` |
| GET | `/wifi/reset` | erase Wi-Fi settings and reboot into portal mode |

## Configuration

Constants at the top of `src/main.cpp`:

- `kRecvPin` — IR receiver pin (default 14 / D5 on Wemos D1 mini)
- `kEmitPin` — optional IR emitter LED pin (default 4 / D2 on Wemos D1 mini)
- `kTolerancePercent` — decoder timing tolerance, % (default 20)
- `kHistorySize` — code list capacity (default 48)
- `kApName` — setup portal SSID

## Author

Evgeniy Shumilov <eashumilov@ya.ru>
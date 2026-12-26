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
  with no valid payload are filtered out; identical repeats within 500 ms are
  debounced.
- Wi-Fi setup captive portal: on first boot (or when the saved network is
  lost) the device opens an access point `IR-Sniffer-Setup` — connect to it
  and open http://192.168.4.1 to scan networks and enter the password.
- Web UI at the assigned IP address: list of the last 48 received codes
  (time, protocol, bits, value in hex), auto-refresh once per second.
- Per-code comment field, saved on the device.
- Per-code delete button; header buttons: copy all to clipboard, download the
  whole list as a markdown table (`ir-codes.md`), clear the list, reset Wi-Fi settings.
- Serial output of every accepted code in addition to the web UI.

## Hardware

| Part | Connection |
| --- | --- |
| Wemos D1 mini (ESP8266) | any ESP-8266 board works |
| IR receiver module (VS1838B / TSOP1838 / KY-022 ...) | OUT → D5 (GPIO14), VCC → 3V3, GND → GND |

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
| GET | `/codes` | received codes with comments (JSON) |
| POST | `/comment` | save a comment for one code (`t`, `c`) |
| POST | `/delete` | delete one code entry (`t`) |
| POST | `/clear` | clear the whole list and all comments |
| GET | `/export` | download the list as a markdown table (`ir-codes.md`) |
| GET | `/wifi/reset` | erase Wi-Fi settings and reboot into portal mode |

## Configuration

Constants at the top of `src/main.cpp`:

- `kRecvPin` — IR receiver pin (default 14 / D5 on Wemos D1 mini)
- `kTolerancePercent` — decoder timing tolerance, % (default 20)
- `kFilterUnknown` — drop frames that match no known protocol (default true;
  set to false when sniffing a truly unknown protocol)
- `kHistorySize` — code list capacity (default 48)
- `kApName` — setup portal SSID

## Author

Evgeniy Shumilov <eashumilov@ya.ru>
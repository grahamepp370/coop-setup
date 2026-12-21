# Lab Rax hub (ESP32-C3)

Firmware for an always-on ESP32-C3 that:

- reads its own DS18B20 probe every 5 minutes,
- listens for Lab Rax battery **nodes** over ESP-NOW,
- posts everything to Lab Rax (`POST https://api.epplabs.ca/v1/gateway`) in batches with a
  **gateway key** (`gk_...`).

Its own probe shows in Lab Rax under the hub's MAC, and each node under that node's MAC.

| Folder | What |
|---|---|
| `LabRaxHub/` | The hub sketch. All settings are `#define`s in `LabRaxHub/config.h`. |
| `test-node/` | A tiny test node for a second ESP32-C3, to try ESP-NOW before real nodes exist. |
| `bin/labrax-hub-c3-v1.0.0.bin` | Compiled hub, full image: flash at address **0x0**. |
| `bin/labrax-test-node-c3.bin` | Compiled test node, full image: flash at **0x0**. |

Built with Arduino-ESP32 **3.3.x** (needs 3.3 or newer), OneWire 2.3.8, DallasTemperature 4.1.0,
WiFiManager 2.0.17 and ArduinoJson 7.4.

## Wiring

Same as the Wi-Fi sensor:

| DS18B20 wire | SuperMini pin |
|---|---|
| Red (VDD) | 3V3 |
| Black (GND) | GND |
| Yellow (data) | GPIO 4, plus a **4.7 kΩ** resistor from GPIO 4 to 3V3 |

- Don't use GPIO 2, 8 or 9 for the probe: they are strapping pins (8 is the LED, 9 is BOOT).
- Keep the probe a hand's width or more from the board: the C3 runs warm with Wi-Fi always on.
- Power: any USB-C phone charger, always plugged in.
- Place it where its Wi-Fi reaches the router and the nodes reach the hub.

## Flashing

**Easiest, the .bin:** in Chrome or Edge open <https://espressif.github.io/esptool-js/>, connect the
board, add `bin/labrax-hub-c3-v1.0.0.bin` at address `0x0`, and Program. Or from a terminal:

```
esptool --chip esp32c3 write-flash 0x0 bin/labrax-hub-c3-v1.0.0.bin
```

If the board isn't found: hold BOOT, tap RESET (or plug it in while holding BOOT), let go, try again.
Then unplug and plug it back in to start normally.

**PlatformIO:** open this folder and run `pio run -t upload`, then `pio device monitor`.
For the test node, open `test-node/` and do the same.

**Arduino IDE:** install **esp32 by Espressif 3.3.x** (Boards Manager) and the four libraries above
(Library Manager). Open `LabRaxHub/LabRaxHub.ino` and set:
Board **ESP32C3 Dev Module**, USB CDC On Boot **Enabled**, Partition Scheme **Huge APP**,
Flash Mode **DIO**. Upload.

## First setup (the portal)

1. Power the hub. With nothing saved, the LED **blinks fast** and it opens a Wi-Fi network
   called **`LabRax-Hub-XXXX`** (the last 4 characters of its MAC).
2. Join it with a phone. The setup page opens by itself (or go to `192.168.4.1`).
3. Tap **Configure WiFi**, pick your network, type its password, and paste the **Lab Rax gateway
   key** (`gk_` and 24 letters or digits). The page won't accept a key in the wrong format.
4. Save. The hub joins Wi-Fi, restarts and starts working.

To change only the Wi-Fi later, leave the key box empty: the saved key is kept.

If the saved Wi-Fi can't be reached at power-up, the hub tries for 30 s, opens the portal for
3 minutes, then restarts and tries again.

The key is stored in the board's flash (NVS). It is never in the code, and never printed in the log.

### Clearing Wi-Fi and the key

Plug the hub in, then **within 5 seconds press and hold BOOT for 3 seconds**. Wi-Fi and the key are
cleared and the portal opens again. (Holding BOOT *while* plugging in starts download mode instead;
just unplug and replug.) While the key is being refused (3-blink pattern) you can do the 3-second
hold at any time.

## LED (blue, GPIO 8)

| LED | Meaning |
|---|---|
| Fast blink | Portal open, waiting for setup |
| Off, with a short flash | Running; each flash is a node message received |
| 3 short blinks every 5 s | Lab Rax refused the gateway key. Readings are kept, posting stopped. Hold BOOT 3 s and enter the key again. |

## What it does

- **Own probe:** every 5 minutes, `temp` (°C) and `rssi` (Wi-Fi dBm) under the hub's own MAC,
  plus `fw` (`1.0.0`) in the first reading after boot. Bad probe reads (-127 or 85) are retried once
  and then skipped.
- **Nodes:** a node broadcasts `hello`; the hub answers `hi`. Readings like
  `seq=1234&temp=4.25&battery=3.92` (or `seq=1230&age=900&temp=4.10` for a held-back reading) are
  queued under the node's MAC. A repeated `seq` is dropped (nodes retry). `link_rssi` (the ESP-NOW
  signal at the hub) is added to each node reading so a weak node shows up in Lab Rax.
- **Posting:** every 60 s, or right away once 100 readings wait. Up to 100 readings per post;
  the queue holds 500 (oldest dropped when full, lost on reboot).
- **Errors:** `400` drops the batch. `401` stops posting (LED pattern above). `403` with an HTML
  page means Cloudflare's bot protection: allow `api.epplabs.ca` under Security → Bots. Timeouts,
  no Wi-Fi and `5xx` keep the queue and retry after 30 s, 1 min, 2 min, 5 min, then every 5 min.
  Nodes are still heard the whole time.
- **Safety:** a watchdog reboots if the program freezes for 60 s, and the hub reboots if it has had
  no Wi-Fi, or no answer from the server, for 30 minutes.

## Lab Rax admin (once)

1. **Sensors → Gateways → + Add a gateway**, name it (e.g. "Garage hub") and copy the `gk_` key
   (it is shown once). Leave **Accept new nodes** on.
2. Do the portal setup above with that key.
3. Within a minute or two the hub's own probe appears under **Sensors → New sensors** (by the
   hub's MAC, printed at the top of the serial log). Give it a name, the "Wi-Fi temp sensor" type
   (`temp`, `rssi`, `fw`) and a channel.
4. Each node powered on later appears there the same way. Give it a name, a type and a channel.
5. When all nodes are added, switch **Accept new nodes** off so a neighbour's board can't sneak in.

The hub itself is listed under **Gateways** with its uptime, nodes heard in the last hour,
firmware and Wi-Fi signal.

## Serial log (115200)

```
Lab Rax hub 1.0.0 (ESP32-C3, Arduino-ESP32 3.3.x)
[probe] 1 DS18B20 found on GPIO 4
[queue] room for 500 readings
[hub] MAC A0:B1:C2:D3:E4:F5
[wifi] connecting to "MyNetwork"...
[wifi] connected, IP 192.168.1.50, channel 6, rssi -58
[espnow] listening on Wi-Fi channel 6
[probe] hub A0:B1:C2:D3:E4:F5 -> {"temp":21.37,"rssi":-58,"fw":"1.0.0"}  (queue 1)
[node] 34:85:18:00:11:22 hello (rssi -71) -> hi sent
[node] 34:85:18:00:11:22 seq=1 age=0s rssi=-70 -> {"temp":27.10,"uptime":3,"link_rssi":-70}  (queue 2)
[post] 2 readings (231 bytes)...
[post] HTTP 200 (1840 ms)
[post]   ok=true saved=2
```

## Testing

1. **Hub alone:** flash it, do the portal, and watch the log. It should post its own `temp` and
   show under New sensors in admin.
2. **Server side:** `docker compose exec app node src/cli.js gatewaytest` shows a correct batch.
3. **By hand** (type the key in, don't save it anywhere):
   ```
   curl -X POST https://api.epplabs.ca/v1/gateway -H "X-Gateway-Key: gk_XXXX" \
     -H "Content-Type: application/json" -d '{"readings":[{"mac":"02:00:00:00:00:01","temp":21.5}]}'
   ```
4. **ESP-NOW:** flash `bin/labrax-test-node-c3.bin` on a second C3 (nothing wired) and keep it on
   USB. It says `hello` on channels 1 to 13 until the hub answers, then sends
   `seq=N&temp=<chip temperature>&uptime=<s>` every 30 s. The temperature is the chip's own
   sensor, so it reads a few degrees warm. It shows in admin as a new sensor by its MAC; delete it
   there when you are done testing.

## Settings (`LabRaxHub/config.h`)

| Setting | Default | |
|---|---|---|
| `PIN_ONEWIRE` | 4 | Probe data pin |
| `OWN_READING_INTERVAL_S` | 300 | Own probe interval |
| `BATCH_INTERVAL_S` / `BATCH_EARLY_COUNT` | 60 / 100 | Post every 60 s, or at 100 waiting |
| `QUEUE_SIZE` / `POST_MAX_READINGS` | 500 / 100 | Readings kept / per post |
| `WIFI_TX_POWER_FIX` | 1 | 8.5 dBm Wi-Fi for SuperMini boards that won't join at full power. 0 = full power (a little more node range). |
| `ADD_LINK_RSSI` | 1 | Add `link_rssi` to node readings |
| `FW_VERSION` | "1.0.0" | Sent as `fw` and `gateway.fw` |

Change `FW_VERSION` with every new build so Lab Rax shows which one is running.

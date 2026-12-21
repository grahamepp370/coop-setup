# Lab Rax Wi-Fi temp sensor (ESP32-C3) — firmware 1.0.0

Firmware for an ESP32-C3 SuperMini with a DS18B20 waterproof probe. It reads the
temperature every 5 minutes and posts it to Lab Rax (`https://api.epplabs.ca`) with the
board's own write key. One build fits every sensor: each board just gets its own key in
the setup portal. No key is ever in the code.

Values sent: `temp` (°C, 2 decimals), `rssi` (Wi-Fi signal, dBm) and `fw` (`1.0.0`, once
after each boot).

## Wiring

| DS18B20 wire | Goes to |
|---|---|
| Red (VDD) | 3V3 |
| Black (GND) | GND |
| Yellow (data) | GPIO4, plus a 4.7 kΩ resistor from GPIO4 to 3V3 |

Power the board from a USB-C phone charger. Keep the probe on its cable away from the board:
the C3 runs warm with Wi-Fi on. Don't move the probe to GPIO2, 8 or 9 (strapping pins; 8 is
the LED and 9 is the BOOT button). GPIO5 is fine if you change `SENSOR_PIN`.

## Settings

All at the top of [`src/main.cpp`](src/main.cpp):

| Setting | Default | |
|---|---|---|
| `FW_VERSION` | `"1.0.0"` | Shown in the log and sent as `fw` |
| `SENSOR_PIN` | `4` | DS18B20 data pin |
| `READ_INTERVAL_S` | `300` | Seconds between readings |
| `QUEUE_SIZE` | `300` | Readings kept while offline (25 h) |
| `SUPERMINI_TX_FIX` | `1` | Wi-Fi at 8.5 dBm so a SuperMini can join. Set `0` (here or in `platformio.ini`) for a board with a good antenna |

## Flashing

**Ready-made file:** [`release/labrax-temp-c3-v1.0.0.bin`](release/labrax-temp-c3-v1.0.0.bin)
is a complete image (bootloader, partitions and app). Write it at address **0x0**, for example
with <https://espressif.github.io/esptool-js/> in Chrome, or:

```
esptool.py --chip esp32c3 write_flash 0x0 labrax-temp-c3-v1.0.0.bin
```

If the board isn't found, hold BOOT while plugging it in to start download mode.

**PlatformIO:** open this folder and run `pio run -t upload`, then `pio device monitor`
for the log (115200). It uses the pioarduino platform, which is Arduino-ESP32 3.3.

**Arduino IDE:** copy `src/main.cpp` into a sketch folder as `LabRaxTempC3/LabRaxTempC3.ino`,
install OneWire, DallasTemperature, WiFiManager (tzapu) and ArduinoJson, then pick board
"ESP32C3 Dev Module", **USB CDC On Boot: Enabled** and **Partition Scheme: Minimal SPIFFS**
(the app is too big for the default).

## Setting up a sensor

1. In Lab Rax admin, **Sensors → + Add**: pick the "Wi-Fi temp sensor" type, set **Posts
   every** to 5 minutes and copy the `wk_` key (it is shown once).
2. Power the board. With nothing saved it opens a Wi-Fi access point called
   **`LabRax-Temp-XXXX`** (the last 4 digits of its MAC). Join it with a phone; the setup
   page opens by itself (or go to `http://192.168.4.1`).
3. Pick your Wi-Fi, type its password, paste the **write key** and optionally a name (only
   used in the serial log), then **Save**. A key that isn't `wk_` + 24 letters and digits is
   refused and the page comes back.
4. The board restarts, joins Wi-Fi, and the first reading shows in admin within a minute or
   two.

**Starting over** (new Wi-Fi, new key, or after the key was revoked): once the board is
running, hold **BOOT for 3 seconds**. Wi-Fi and the key are cleared and the portal opens
again. (Holding BOOT *while plugging in* starts download mode instead, so press it after.)

## LED (blue, on the board)

| LED | Meaning |
|---|---|
| Fast blinking | Setup portal is open |
| 1 blink every 2 s | Joining Wi-Fi |
| Off, a quick flash every 5 min | All good, each flash is a post that was saved |
| 2 blinks every 5 s | Wi-Fi is fine but posts fail (server down, or Cloudflare blocking: allow `api.epplabs.ca` under Security → Bots). Readings are kept and retried |
| 3 blinks every 5 s | Lab Rax rejected the write key (401). Readings are kept; hold BOOT 3 s and enter the right key |

## How it behaves

- Reads every 5 minutes at 12 bits. A read of -127 (probe unplugged) or 85 (power-up value)
  is retried once; if still bad, that reading goes out without `temp` and the log says so.
- Readings wait in a RAM queue (300 = 25 h, oldest dropped when full). One waiting reading
  goes to `/update` as a form post; several go to `/v1/bulk` in one JSON post, oldest first,
  each with `delta_t` (seconds since it was measured), so the board needs no clock.
- Server answers: `200` removes the readings; `400` logs the error and drops them; `401`
  stops posting (see LED); `403` from Cloudflare, `5xx`, timeouts or no Wi-Fi keep them and
  retry after 30 s, 1 min, 2 min, 5 min, then every 5 min.
- HTTPS checks the server's certificate against the root certificates built into
  Arduino-ESP32 (no `setInsecure()`). 15 s timeout, one connection per post.
- Wi-Fi reconnects by itself and uses modem sleep to keep the board cool. If Wi-Fi or posting
  is stuck for 30 minutes the board reboots (the queue is lost, which is fine here). A
  60 s task watchdog reboots it if the firmware ever hangs.
- Serial log at 115200: boot, Wi-Fi, each reading, each post's answer. The key is never
  printed.

## Test a key without the board

```
curl -X POST https://api.epplabs.ca/update -H "X-Write-Key: wk_XXXX" -d temp=21.5
```

Expect `{"ok":true,"saved":1}`.

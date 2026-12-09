# Hive Monitor

Temperature and weight of a beehive, on your phone. Built the same way as the coop monitor:
ThingSpeak in the middle and an installable web app on GitHub Pages.

```
 at the hive                                 in the house                      anywhere
┌───────────────────────────┐   ESP-NOW   ┌───────────────────────┐  WiFi   ┌────────────┐   ┌──────────────┐
│ XIAO ESP32-C6 + 18650     │ ──────────▶ │ XIAO ESP32 (hub)      │ ──────▶ │ ThingSpeak │ ◀─│ Hive Monitor │
│ 2 × DS18B20 in the hive   │ ◀────────── │ on a USB charger      │         │  channel   │   │ app (Pages)  │
│ 4 × 100 kg cells → HX711  │  "got it"   └───────────────────────┘         └────────────┘   └──────────────┘
│ deep sleep between reads  │
└───────────────────────────┘
```

- **Node** (`firmware/hive_node`): wakes every hour, reads both probes and the battery; every
  4 hours also weighs the hive. Sends by ESP-NOW, waits for the hub's "got it", sleeps.
  If the hub doesn't answer, it keeps up to 48 readings and sends them later with their real times.
- **Hub** (`firmware/hive_hub`): on house WiFi, answers the node and posts to ThingSpeak.
  It also tells the node how often to measure, so you change the schedule on the hub (indoors)
  and never have to open up the node.
- **App** (`index.html`): https://grahamepp370.github.io/coop-setup/beehive/

**Channel matching is automatic.** ESP-NOW only works when both boards are on the same WiFi
channel, and the hub has to use whatever channel your router picks. The hub tells the node its
channel in every answer; if the router changes channel, the node searches 1 to 13 on its next
wake and finds the hub again. Nothing to set.

More detail: [wiring](docs/wiring.md) · [calibrating the scale](docs/calibration.md) · [battery life](docs/battery.md)

## Parts

| Part | Notes |
|---|---|
| Seeed XIAO ESP32-C6 | the node |
| Any XIAO ESP32 (C3, C6 or S3) + USB charger | the hub |
| 18650 Li-ion cell (protected if possible) + single holder | solder the holder to the BAT+/BAT− pads |
| 2 × DS18B20 waterproof stainless probes | 3 m leads are handy |
| 4 × 100 kg 4-wire load cells + HX711 board | plus a small junction box |
| Resistors: 2 × 1 MΩ, 4.7 kΩ, 10 kΩ; one 100 nF capacitor | |
| Weatherproof box, cable glands | |

## Setting it up

### 1. ThingSpeak channel

1. thingspeak.com > Channels > **New Channel**. Name it after the hive.
2. Tick **fields 1 to 6** and name them: `Probe 1`, `Probe 2`, `Weight`, `Battery V`, `Battery %`, `Signal`.
   (The app doesn't rely on these names; they're for the ThingSpeak site.)
3. Save. From **API Keys** note the **Channel ID**, the **Write API Key** (goes in the hub only) and a **Read API Key** (goes in the app).

### 2. Arduino IDE

- Boards Manager: **esp32 by Espressif Systems**, version 3.x.
- Library Manager: **OneWire** and **DallasTemperature** (for the node).
- Board: **XIAO_ESP32C6** for the node; your XIAO model for the hub. Leave "USB CDC On Boot" **Enabled**.

### 3. Hub

1. In `firmware/hive_hub`, copy `secrets.example.h` to `secrets.h` and put in your WiFi name,
   password and the ThingSpeak Write API Key. (`secrets.h` is not uploaded to GitHub.)
2. Upload `hive_hub.ino`. In the Serial Monitor (115200) you should see `WiFi OK, channel N`.
3. Plug it into a USB charger where WiFi is good, ideally on the bee-yard side of the house.

### 4. Node

1. Wire it up: [docs/wiring.md](docs/wiring.md).
2. Upload `firmware/hive_node/hive_node.ino`.
3. Calibrate the scale and check the probes: [docs/calibration.md](docs/calibration.md).
   The `send` command there checks the link to the hub.
4. Within a minute the hub's Serial Monitor shows `ThingSpeak hive 1 #1: HTTP 200, entry 1`.

### 5. App

Open https://grahamepp370.github.io/coop-setup/beehive/ on your phone, open **Settings and data
source** at the bottom, and enter the Channel ID and Read API Key. Name the probes and pick kg
or lb while you're there. On Android, **Install app** puts it on the home screen; on iPhone use
Share > Add to Home Screen.

Three tabs:
- **Temperature**: both probes, 24 h max/min, history with the 32 to 36 °C brood range shaded.
- **Weight**: hive weight, change since yesterday / 7 days / 30 days, and a warning banner for
  a sudden drop of 1.5 kg or more (an inspection, a harvest, or a swarm).
- **Battery**: voltage, charge, signal strength at the hub, and a trend estimate of days left.

Every tab has 24 h / 7 d / 30 d / 1 y / custom dates, a touch crosshair, and **Download CSV**.

## Changing how often it measures

Edit `TEMP_MINUTES` and `WEIGHT_MINUTES` in `firmware/hive_hub/config.h` and reflash the
**hub**. The node picks up the new schedule after its next reading. Weight is taken every Nth
temperature reading, so make the weight time a multiple of the temperature time.
See [battery.md](docs/battery.md) for what it costs (not much).

## More hives

Each hive gets its own node and its own ThingSpeak channel; one hub serves them all.
Set `HIVE_NUMBER` in that node's `config.h`, add a line to `HIVES` in the hub's `config.h` and
its Write key to `secrets.h`. In the app, change the channel under Settings (one hive at a time
for now).

## Troubleshooting

| What you see | Likely cause |
|---|---|
| Node `send` says the hub did not answer on any channel | Hub not powered or not on WiFi yet; `NET_ID` different in the two `config.h` files; `HIVE_NUMBER` not listed in the hub's `HIVES`. |
| Hub says `ThingSpeak refused the Write API Key` | Wrong key in `secrets.h`. |
| App: "ThingSpeak refused the channel ID or Read API Key" | Use the **Read** key; check the channel number. |
| Temperature shows `--` for one probe | Probe unplugged or the 4.7 kΩ pull-up missing. Run `probes`. |
| No weights, banner says not calibrated | Do the calibration. |
| Weight jumps after a snowfall | It's weighing the snow too. Normal. |
| Signal worse than −90 dBm, gaps in the charts | Move the hub closer, or fit an external antenna on the node (see wiring). |

## Files

```
beehive/
  index.html, sw.js, manifest.webmanifest, icons   the app
  firmware/hive_node/   hive_node.ino, config.h, hive_protocol.h
  firmware/hive_hub/    hive_hub.ino, config.h, secrets.example.h, hive_protocol.h
  docs/                 wiring.md, calibration.md, battery.md
```

`hive_protocol.h` is the same file in both firmware folders. Change both together.

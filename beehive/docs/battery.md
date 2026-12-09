# Battery life estimate

Short answer: **the readings cost very little. The 18650 is limited mostly by its own
self-discharge and by the cold, not by how often the node measures.** Hourly temperature
and 4-hourly weight should run well over a year on one charge, and even every 15 minutes /
hourly should get about a year.

These are estimates from data sheet figures, not measurements. Measure the real sleep
current once (see the end) to firm them up.

## What one wake costs

| | Time awake | Average current | Charge |
|---|---|---|---|
| Temperature + battery + send | about 0.8 s (start-up, 375 ms probe conversion, ESP-NOW send and answer) | about 40 mA | **0.009 mAh** |
| Weight, extra | about 1.8 s (HX711 settles 0.45 s, then 18 readings at 10 per second) | about 35 mA with 1000 Ω cells (60 mA with 350 Ω) | **0.018 mAh** (0.03) |
| Sleeping, all the time | | about 20 µA: XIAO ESP32-C6 15 µA, divider 2 µA, probes 1.5 µA, HX711 off <1 µA | **0.48 mAh per day** |

## Per day, and how long a cell lasts

A good 3000 mAh 18650, used down to 3.4 V (about 85%, then the node stops weighing to save
itself), and derated 30% for a prairie winter: about **1800 mAh**. Li-ion also loses roughly
2% a month on its own, about **2 mAh a day**, which is more than the node uses.

| Temperature / weight every | Node uses per day | With self-discharge | Days on 1800 mAh |
|---|---|---|---|
| **60 / 240 min (default)** | 0.8 mAh | 2.8 mAh | **about 640 days** |
| 30 / 120 min | 1.1 mAh | 3.1 mAh | about 580 days |
| 15 / 60 min | 1.8 mAh | 3.8 mAh | about 480 days |
| 10 / 30 min | 2.6 mAh | 4.6 mAh | about 390 days |

So it's your call on how detailed you want the charts. 30 / 120 costs almost nothing extra
and makes the weight chart nicer (you'd see a swarm to within 2 hours).

## Things that would change this

- **Sleep current higher than the data sheet.** Most often an LED on a module, or the HX711
  not powering down (that would be about 15 mA, flat in a week). The 10 kΩ pull-up on SCK and
  the firmware's pin hold are there to stop exactly this.
- **The hub being off.** The node then searches all 13 WiFi channels, about 2 s of radio.
  It only does the full search every 4th wake while the hub is missing, so a hub unplugged for
  a week costs about a day of battery.
- **Deep cold.** Below about −20 °C the cell's voltage sags under load and the node may
  restart instead of sending. Insulate the box or keep it against the hive.

## Low battery behaviour (built into the firmware)

| Battery | What the node does |
|---|---|
| above 3.40 V | normal |
| below 3.40 V | stops weighing, temperature every 3 hours, app shows a red "Battery low" banner |
| below 3.15 V | one reading a day until it's charged |

The app's Battery tab draws the voltage over time and gives a trend estimate of the days left
until 3.4 V once it has a week of data.

## Measuring the sleep current (optional, 10 minutes)

Put a multimeter on its mA (or µA) range in series with the battery's + wire, after the node
has gone to sleep (about 15 seconds after RESET with no USB plugged in, or a few seconds after typing `exit`).
Expect 15 to 30 µA. Anything over 100 µA means something is staying powered.

# Wiring

## Hive node (XIAO ESP32-C6 on the battery)

```
                      XIAO ESP32-C6 (top view, USB-C up)
                     ┌───────────[USB]───────────┐
  battery divider ── │ D0                     5V │   (leave empty)
  DS18B20 data   ─── │ D1                    GND │ ── GND bus
  HX711 SCK      ─── │ D2                    3V3 │ ── 3V3 bus
  HX711 DT       ─── │ D3                    D10 │
                     │ D4                     D9 │
                     │ D5                     D8 │
                     │ D6                     D7 │
                     └───────────────────────────┘
                       back: BAT+ / BAT- pads ── 18650 holder
```

| From | To | Notes |
|---|---|---|
| 18650 holder + | **BAT+** pad on the back of the XIAO | Use a *protected* 18650 if you can. The XIAO charges it from USB-C. |
| 18650 holder − | **BAT−** pad | |
| BAT+ | 1 MΩ → **D0** → 1 MΩ → GND | Battery voltage divider (halves 4.2 V to 2.1 V). Add a **100 nF** capacitor from D0 to GND so the ADC reads it properly. Draws only 2 µA. |
| Both DS18B20 red | **3V3** | |
| Both DS18B20 black | **GND** | |
| Both DS18B20 yellow (data) | **D1** | One **4.7 kΩ** resistor from D1 to 3V3 (just one for both probes). |
| HX711 VCC (and VDD if the board has both) | **3V3** | |
| HX711 GND | **GND** | |
| HX711 DT (DOUT) | **D3** | |
| HX711 SCK (CLK) | **D2** | Plus a **10 kΩ** resistor from D2 to 3V3. This keeps the HX711 and the load cells switched off while the XIAO sleeps. The firmware also holds the pin high, the resistor is the belt to those braces. |

Leave the HX711's RATE pin as it comes (10 readings a second: quieter than 80).

**Antenna.** The XIAO's own ceramic antenna is fine up to roughly 30 to 50 m to the house through one wall. If the node box is far away, metal, or the signal on the app's Battery tab is worse than about −90 dBm, fit a 2.4 GHz U.FL antenna and set `USE_EXTERNAL_ANTENNA 1` in `hive_node/config.h`.

## The four load cells into one HX711

These notes assume **4-wire** load cells (the bar or "S" type, each a full bridge). Wire them in **parallel**: every cell's same-coloured wire to the same HX711 terminal, ideally in a small screw-terminal junction box.

| Load cell wire (usual colours) | Joined together, to HX711 |
|---|---|
| Red (excitation +) ×4 | **E+** |
| Black (excitation −) ×4 | **E−** |
| Green (signal +) ×4 | **A+** |
| White (signal −) ×4 | **A−** |

- Colours vary by maker. Check your cells' data sheet; if the weight goes *down* when you press on the platform, just swap A+ and A−. The calibration also works with the sign reversed, so this is cosmetic.
- If your cells have **3 wires** (half-bridge, like bathroom scale cells), the wiring is different: four half-bridges are combined into one bridge. Say so and I'll draw that version.
- Four 100 kg cells give a 400 kg platform. A strong hive with supers is 60 to 120 kg, so there is lots of headroom for snow, a lid, and a beekeeper leaning on it.
- In parallel, four 1000 Ω cells look like 250 Ω (13 mA while weighing). Four 350 Ω cells are about 90 Ω (37 mA while weighing). Either is fine because they are only powered for about 2 seconds every 4 hours.

**Mechanics matter more than electronics for a good scale:**
- Each bar cell has one end fixed to the frame and the other end carrying the top board, with the arrow on the cell pointing in the direction of the load (down).
- The top board must be stiff and must touch the ground frame **only** through the four cells. Leaves, ice or a stick bridging the gap gives wrong readings.
- Level the base. Keep water off the cells: cable glands, drip loops, a skirt around the platform.
- In winter, **snow on the hive roof is weighed too**. Expect jumps after snowfalls and drops when it melts.

## Where the temperature probes go

- **Probe 1: brood nest.** Down between the middle frames of the bottom brood box, roughly in the centre, where the cluster sits. In summer with brood it reads 34 to 35 °C.
- **Probe 2:** up in the second box, or near an outside wall, to see how far heat spreads, or at the top bar in winter to follow the cluster rising.
- Use the stainless waterproof probes. Bees will propolise them in; a probe through the gap between top bars is easy to pull out at inspections.
- Probe order is fixed by each probe's built-in serial number, not by which wire is which. Use the `probes` command (see `calibration.md`) and warm one in your hand to see which is Probe 1, and label it. You can name them in the app under Settings.

## The electronics box

- Any small weatherproof box with a cable gland for the probes and the load cell cable. Mount it on the platform frame, not on the weighed part, so the box isn't weighed.
- **Cold:** Li-ion cells lose a lot of capacity below −10 °C and the voltage sags. In a Saskatchewan winter, put the box on the sunny side, against the hive, or inside the hive wrap. Don't charge the cell below 0 °C (bring it inside to charge).

## Hub (in the house)

Any XIAO ESP32 (C3, C6, S3) on a USB phone charger, somewhere the house WiFi is good and as close to the hive as convenient, for example a window sill facing the bee yard. No other wiring.

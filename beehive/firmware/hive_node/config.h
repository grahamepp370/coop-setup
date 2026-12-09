// config.h: settings for the hive node (XIAO ESP32-C6 on the 18650 battery).
// Nothing secret lives here, so it is safe to keep in GitHub.
#pragma once

// ---- Which hive this is (1..8). Each hive needs its own ThingSpeak channel on the hub. ----
#define HIVE_NUMBER        1

// ---- Must match NET_ID in the hub's config.h. Pick any number; it stops your
//      hub listening to someone else's ESP-NOW gadgets and vice versa. ----
#define NET_ID             0x5EED2026UL

// ---- How often (minutes). The hub can override these without touching the node:
//      see TEMP_MINUTES / WEIGHT_MINUTES in the hub's config.h. ----
#define TEMP_MINUTES       60     // temperature (and battery) reading
#define WEIGHT_MINUTES     240    // weight reading; rounded to a multiple of TEMP_MINUTES

// ---- Pins (XIAO ESP32-C6). See docs/wiring.md. ----
#define PIN_BATT           D0     // battery divider midpoint (2 x 1 MΩ, 100 nF to GND)
#define PIN_ONEWIRE        D1     // both DS18B20 data wires, 4.7 kΩ pull-up to 3V3
#define PIN_HX_SCK         D2     // HX711 SCK, 10 kΩ pull-up to 3V3 keeps the HX711 off while asleep
#define PIN_HX_DOUT        D3     // HX711 DT / DOUT

// ---- Antenna: 0 = the little ceramic one on the board, 1 = an external antenna on the U.FL plug.
//      Use an external one if the node sits in a metal or thick wooden box far from the house. ----
#define USE_EXTERNAL_ANTENNA 0

// ---- Battery ----
#define BATT_DIVIDER       2.0f   // 2 equal resistors halve the voltage
#define BATT_LOW_MV        3400   // below this: weight readings stop, temperature every 3 hours
#define BATT_EMPTY_MV      3150   // below this: one reading a day until it is charged

// ---- Scale ----
#define WEIGHT_SAMPLES     16     // HX711 readings averaged per weight (10 per second)
#define HX_SETTLE_MS       450    // HX711 needs ~400 ms after waking before readings are good

// ---- DS18B20 ----
#define DS_RESOLUTION      11     // 11 bits = 0.125 °C, 375 ms; 12 bits = 0.0625 °C, 750 ms

// ---- Readings kept while the hub can't be reached (sent later, with their real times) ----
#define BACKLOG_MAX        48

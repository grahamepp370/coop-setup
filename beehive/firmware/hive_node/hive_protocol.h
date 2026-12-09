// hive_protocol.h: the ESP-NOW messages between the hive node and the house hub.
// The SAME file is in hive_node/ and hive_hub/. If you change one, copy it to the other
// and reflash both boards.
#pragma once
#include <stdint.h>

#define HIVE_MAGIC     0x48495645UL   // "HIVE": ignore any other ESP-NOW traffic nearby
#define HIVE_PROTO     1

#define MSG_READING    1   // node -> hub: one set of readings
#define MSG_ACK        2   // hub -> node: got it (plus settings for the node)

// Reading flags: which values in the message are real.
#define RF_T1          0x01   // temperature probe 1
#define RF_T2          0x02   // temperature probe 2
#define RF_WEIGHT      0x04   // hive weight
#define RF_BATT        0x08   // battery voltage
#define RF_LOWBATT     0x10   // node is saving power because the battery is low
#define RF_NOCAL       0x20   // scale has not been calibrated yet (weight is raw)

typedef struct __attribute__((packed)) {
  uint32_t magic;     // HIVE_MAGIC
  uint8_t  proto;     // HIVE_PROTO
  uint8_t  type;      // MSG_READING
  uint8_t  hive;      // hive number, 1..8 (one ThingSpeak channel per hive)
  uint8_t  flags;     // RF_*
  uint32_t netId;     // shared secret number from config.h, both boards must match
  uint16_t seq;       // counts up every reading; the hub drops repeats
  uint32_t ageSec;    // how long ago it was measured (readings saved while the hub was away)
  int16_t  t1;        // °C x 100
  int16_t  t2;        // °C x 100
  int32_t  weightG;   // grams
  uint16_t battMv;    // millivolts
  uint8_t  fwMajor, fwMinor;
} HiveReading;

typedef struct __attribute__((packed)) {
  uint32_t magic;
  uint8_t  proto;
  uint8_t  type;      // MSG_ACK
  uint8_t  hive;
  uint8_t  channel;   // the WiFi channel the hub is on
  uint32_t netId;
  uint16_t seq;       // seq of the reading this answers
  uint16_t tempMin;   // minutes between temperature readings (0 = keep the node's own)
  uint16_t weightMin; // minutes between weight readings (0 = keep the node's own)
} HiveAck;

// config.h: settings for the hub (any XIAO ESP32 on a USB charger in the house).
// Your WiFi password and ThingSpeak Write API Key go in secrets.h, which is NOT kept in
// GitHub. Copy secrets.example.h to secrets.h and fill it in.
#pragma once
#include "secrets.h"

// Must match NET_ID in the node's config.h.
#define NET_ID             0x5EED2026UL

// How often the hive node takes readings, in minutes. The hub hands these to the node every
// time it answers, so you can change them here and reflash only the hub (the one indoors).
// The node picks up the new times after its next reading. 0 = use the node's own config.h.
#define TEMP_MINUTES       60
#define WEIGHT_MINUTES     240

// One line per hive: hive number (HIVE_NUMBER in that node's config.h), name shown in the
// app, and that hive's ThingSpeak Write API Key (from secrets.h). Up to 8 hives.
struct HiveCfg { uint8_t number; const char *name; const char *writeKey; };
static const HiveCfg HIVES[] = {
  { 1, "Hive 1", TS_WRITE_KEY_HIVE1 },
  // { 2, "Hive 2", TS_WRITE_KEY_HIVE2 },
};

// ThingSpeak's free plan takes one update every 15 seconds per channel.
#define TS_GAP_MS          16000
// Readings waiting for WiFi or ThingSpeak are kept here (lost if the hub is unplugged).
#define QUEUE_MAX          96

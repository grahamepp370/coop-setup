// Hive Hub: any XIAO ESP32 (C3, C6, S3...) plugged into a USB charger in the house.
//
// It joins the house WiFi, listens for the hive node's ESP-NOW messages, answers each one
// (so the node knows it arrived, which channel to use, and how often to measure), and posts
// the readings to ThingSpeak, at most one update every 16 seconds as the free plan allows.
// Readings the node saved up while the hub was away are posted with the time they were
// measured, so the charts have no gaps.
//
// ESP-NOW and WiFi share one radio, so the hub listens on whatever channel the router uses.
// The node finds that channel by itself. Nothing to set.
//
// ThingSpeak fields (one channel per hive):
//   1 Temperature probe 1 (°C)   2 Temperature probe 2 (°C)   3 Weight (kg)
//   4 Battery (V)                5 Battery (%)                6 Signal at the hub (dBm)
//   status: n=<hive name>;fw=<node firmware>;ti=<temp minutes>;wi=<weight minutes>[;lb=1][;nc=1]
//
// Board: your XIAO from the esp32 board package (Espressif) 3.x. No extra libraries.

#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <time.h>
#include "config.h"
#include "hive_protocol.h"

#define NHIVES (sizeof(HIVES) / sizeof(HIVES[0]))

struct Pending { HiveReading r; uint32_t gotMs; int8_t rssi; };
Pending q[QUEUE_MAX];
volatile int qHead = 0, qLen = 0;
portMUX_TYPE qLock = portMUX_INITIALIZER_UNLOCKED;

uint16_t recent[8][8];   // last few sequence numbers per hive, to drop repeats
uint8_t  recentAt[8];
uint32_t lastPost = 0;

const HiveCfg *hiveCfg(uint8_t n) { for (size_t i = 0; i < NHIVES; i++) if (HIVES[i].number == n) return &HIVES[i]; return nullptr; }

uint8_t wifiChannel() { uint8_t ch; wifi_second_chan_t s; esp_wifi_get_channel(&ch, &s); return ch; }

// ---------- ESP-NOW: runs inside the WiFi task, so keep it short ----------
void onRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {   // esp32 core 3.x
  const uint8_t *mac = info->src_addr; int8_t rssi = info->rx_ctrl ? info->rx_ctrl->rssi : 0;
  if (len != sizeof(HiveReading)) return;
  HiveReading r; memcpy(&r, data, sizeof r);
  if (r.magic != HIVE_MAGIC || r.proto != HIVE_PROTO || r.type != MSG_READING || r.netId != NET_ID) return;
  if (!hiveCfg(r.hive) || r.hive < 1 || r.hive > 8) return;   // not one of ours: don't answer, the node keeps it

  // Answer straight away: the node only listens for a moment.
  if (!esp_now_is_peer_exist(mac)) {
    esp_now_peer_info_t p = {}; memcpy(p.peer_addr, mac, 6); p.channel = 0; p.ifidx = WIFI_IF_STA; p.encrypt = false;
    esp_now_add_peer(&p);
  }
  HiveAck a = {};
  a.magic = HIVE_MAGIC; a.proto = HIVE_PROTO; a.type = MSG_ACK; a.hive = r.hive; a.channel = wifiChannel();
  a.netId = NET_ID; a.seq = r.seq; a.tempMin = TEMP_MINUTES; a.weightMin = WEIGHT_MINUTES;
  esp_now_send(mac, (uint8_t *)&a, sizeof a);

  // A repeat (our answer got lost and the node sent it again): answered, but don't post twice.
  uint8_t h = r.hive - 1;
  for (int i = 0; i < 8; i++) if (recent[h][i] == r.seq && r.seq) return;
  recent[h][recentAt[h]++ & 7] = r.seq;

  portENTER_CRITICAL(&qLock);
  if (qLen == QUEUE_MAX) { qHead = (qHead + 1) % QUEUE_MAX; qLen--; }   // full: drop the oldest
  Pending &p = q[(qHead + qLen) % QUEUE_MAX];
  p.r = r; p.gotMs = millis(); p.rssi = rssi;
  qLen++;
  portEXIT_CRITICAL(&qLock);
}

// ---------- helpers ----------
bool timeOk() { return time(nullptr) > 1700000000; }

// Rough charge left in a Li-ion cell from its resting voltage.
int batteryPct(uint16_t mv) {
  static const uint16_t v[] = {3300, 3500, 3600, 3700, 3750, 3800, 3850, 3900, 4000, 4100, 4200};
  static const uint8_t  p[] = {   0,    5,   10,   20,   30,   40,   50,   60,   75,   90,  100};
  if (mv <= v[0]) return 0;
  for (int i = 1; i < 11; i++) if (mv <= v[i]) return p[i-1] + (p[i] - p[i-1]) * (mv - v[i-1]) / (v[i] - v[i-1]);
  return 100;
}

String urlEncode(const String &s) {
  String o; char b[4];
  for (char c : s) { if (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.') o += c; else { snprintf(b, sizeof b, "%%%02X", (uint8_t)c); o += b; } }
  return o;
}

// Post the oldest waiting reading. true = done (posted, or dropped as hopeless).
bool postOne(const Pending &p) {
  const HiveReading &r = p.r;
  const HiveCfg *c = hiveCfg(r.hive);
  if (!c) return true;

  // When was it measured? Needs the internet clock unless it's fresh.
  uint32_t ageSec = r.ageSec + (millis() - p.gotMs) / 1000;
  String when;
  if (timeOk()) {
    time_t t = time(nullptr) - ageSec; struct tm g; gmtime_r(&t, &g);
    char b[24]; strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &g); when = b;
  } else if (ageSec > 120) return false;            // wait for the clock

  String u = "https://api.thingspeak.com/update?api_key=" + String(c->writeKey);
  if (r.flags & RF_T1) u += "&field1=" + String(r.t1 / 100.0, 2);
  if (r.flags & RF_T2) u += "&field2=" + String(r.t2 / 100.0, 2);
  if (r.flags & RF_WEIGHT) u += "&field3=" + String(r.weightG / 1000.0, 2);
  if (r.flags & RF_BATT) { u += "&field4=" + String(r.battMv / 1000.0, 2); u += "&field5=" + String(batteryPct(r.battMv)); }
  if (p.rssi) u += "&field6=" + String(p.rssi);
  String st = "n=" + String(c->name) + ";fw=" + r.fwMajor + "." + r.fwMinor + ";ti=" + TEMP_MINUTES + ";wi=" + WEIGHT_MINUTES;
  if (r.flags & RF_LOWBATT) st += ";lb=1";
  if (r.flags & RF_NOCAL) st += ";nc=1";
  u += "&status=" + urlEncode(st);
  if (when.length()) u += "&created_at=" + when;

  WiFiClientSecure tls; tls.setInsecure();          // ThingSpeak's certificate changes; the key is write-only anyway
  HTTPClient http; http.setTimeout(8000);
  if (!http.begin(tls, u)) return false;
  int code = http.GET();
  String body = code > 0 ? http.getString() : "";
  http.end();
  body.trim();
  Serial.printf("ThingSpeak hive %u #%u: HTTP %d, entry %s\n", r.hive, r.seq, code, body.c_str());
  if (code == 200 && body != "0") return true;      // "0" = refused (too soon, or bad data)
  if (code == 400 || code == 401) { Serial.println("ThingSpeak refused the Write API Key. Check secrets.h."); return false; }
  return false;
}

// ---------- WiFi ----------
uint32_t wifiTry = 0;
void wifiKeepUp() {
  if (WiFi.status() == WL_CONNECTED) return;
  if (millis() - wifiTry < 30000 && wifiTry) return;
  wifiTry = millis();
  Serial.println("Connecting to WiFi...");
  WiFi.disconnect();
  WiFi.begin(WIFI_SSID, WIFI_PASS);
}

void setup() {
  Serial.begin(115200);
  delay(1000);
#ifdef ARDUINO_XIAO_ESP32C6
  pinMode(3, OUTPUT); digitalWrite(3, LOW);          // XIAO C6: power the antenna switch
  pinMode(14, OUTPUT); digitalWrite(14, LOW);        // built-in antenna (HIGH = U.FL)
#endif
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);                              // radio always listening, or ESP-NOW messages get missed
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  wifiTry = millis();
  if (esp_now_init() != ESP_OK) { Serial.println("ESP-NOW failed to start. Restarting."); delay(2000); ESP.restart(); }
  esp_now_register_recv_cb(onRecv);
  configTime(0, 0, "pool.ntp.org", "time.google.com");
  Serial.printf("\nHive hub. MAC %s. Waiting for WiFi '%s'...\n", WiFi.macAddress().c_str(), WIFI_SSID);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(200);
  if (WiFi.status() == WL_CONNECTED) Serial.printf("WiFi OK, channel %u, signal %d dBm\n", wifiChannel(), WiFi.RSSI());
  else Serial.println("No WiFi yet. Readings will wait here until it connects.");
}

void loop() {
  wifiKeepUp();
  static uint8_t lastCh = 0;
  if (WiFi.status() == WL_CONNECTED && wifiChannel() != lastCh) { lastCh = wifiChannel(); Serial.printf("On WiFi channel %u\n", lastCh); }

  if (qLen && WiFi.status() == WL_CONNECTED && millis() - lastPost >= TS_GAP_MS) {
    Pending p;
    portENTER_CRITICAL(&qLock); p = q[qHead]; portEXIT_CRITICAL(&qLock);
    lastPost = millis();
    if (postOne(p)) {
      portENTER_CRITICAL(&qLock);
      if (qLen && q[qHead].r.seq == p.r.seq && q[qHead].r.hive == p.r.hive) { qHead = (qHead + 1) % QUEUE_MAX; qLen--; }
      portEXIT_CRITICAL(&qLock);
      Serial.printf("%d waiting\n", qLen);
    }
  }
  delay(20);
}

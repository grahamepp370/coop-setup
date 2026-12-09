// Hive Node: Seeed XIAO ESP32-C6 on an 18650, out at the hive.
//
// Every TEMP_MINUTES it wakes, reads the two DS18B20 probes and the battery, and every
// WEIGHT_MINUTES it also weighs the hive (4 load cells into one HX711). It sends the
// readings by ESP-NOW to the hub in the house, waits for the hub to say "got it", and goes
// back to deep sleep. Readings the hub doesn't answer are kept and sent later.
//
// Channel matching: ESP-NOW only works when both boards are on the same WiFi channel, and the
// hub must use whatever channel the house router picks. So the node remembers the channel that
// worked last time, and if the hub stops answering it tries channels 1 to 13 until it does.
// Nothing to set by hand; if the router changes channel the node follows on its next wake.
//
// Setup menu (calibration, probe check, link test): connect USB, open the Serial Monitor at
// 115200, press RESET on the board and type m within 10 seconds. See docs/calibration.md.
//
// Board: "XIAO_ESP32C6" from the esp32 board package (Espressif) 3.x.
// Libraries: OneWire, DallasTemperature (Library Manager). The HX711 is read directly.

#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <esp_sleep.h>
#include <driver/gpio.h>
#include <soc/soc_caps.h>
#include <Preferences.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <sys/time.h>
#include "config.h"
#include "hive_protocol.h"

#define FW_MAJOR 1
#define FW_MINOR 0

// ---------- kept in RTC memory through deep sleep (lost if the battery comes out) ----------
#define STATE_MAGIC 0xBEE51DE1UL
struct Saved { HiveReading r; uint32_t stamp; };   // stamp = RTC clock seconds when measured
RTC_DATA_ATTR uint32_t stMagic;
RTC_DATA_ATTR uint8_t  stChannel;        // channel the hub answered on last time (0 = unknown)
RTC_DATA_ATTR uint8_t  stHub[6];         // the hub's MAC once it has answered
RTC_DATA_ATTR bool     stHubKnown;
RTC_DATA_ATTR uint16_t stSeq;
RTC_DATA_ATTR uint32_t stWakes;
RTC_DATA_ATTR uint16_t stTempMin, stWeightMin;
RTC_DATA_ATTR uint16_t stFails;          // wakes in a row the hub didn't answer
RTC_DATA_ATTR uint8_t  stCount;          // readings waiting to be sent
RTC_DATA_ATTR Saved    stLog[BACKLOG_MAX];

// ---------- scale calibration, kept in flash ----------
Preferences prefs;
int32_t calOffset = 0;      // raw HX711 value with the empty platform
float   calPerKg  = 0;      // raw counts per kg (0 = not calibrated)

OneWire ow(PIN_ONEWIRE);
DallasTemperature ds(&ow);
DeviceAddress probe[2];
int probes = 0;

static const uint8_t BCAST[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
volatile bool ackGot = false;
volatile uint16_t ackSeq = 0;
HiveAck ackMsg;
uint8_t ackMac[6];

uint32_t nowSec() { struct timeval tv; gettimeofday(&tv, nullptr); return tv.tv_sec; }

// =====================================================================================
// HX711
// =====================================================================================
void hxSleep() {                       // SCK high for >60 µs = power down (excitation off too)
  pinMode(PIN_HX_SCK, OUTPUT);
  digitalWrite(PIN_HX_SCK, HIGH);
}
void hxWake() {
  gpio_hold_dis((gpio_num_t)PIN_HX_SCK);
  pinMode(PIN_HX_DOUT, INPUT);
  pinMode(PIN_HX_SCK, OUTPUT);
  digitalWrite(PIN_HX_SCK, LOW);
}
// One 24-bit reading, channel A gain 128. false if the HX711 never became ready.
bool hxRead(int32_t &out, uint32_t timeoutMs) {
  uint32_t t0 = millis();
  while (digitalRead(PIN_HX_DOUT) == HIGH) { if (millis() - t0 > timeoutMs) return false; delay(1); }
  uint32_t v = 0;
  noInterrupts();                      // SCK must not stay high > 60 µs or the HX711 powers down
  for (int i = 0; i < 24; i++) {
    digitalWrite(PIN_HX_SCK, HIGH); delayMicroseconds(1);
    v = (v << 1) | (digitalRead(PIN_HX_DOUT) ? 1 : 0);
    digitalWrite(PIN_HX_SCK, LOW);  delayMicroseconds(1);
  }
  digitalWrite(PIN_HX_SCK, HIGH); delayMicroseconds(1);   // 25th pulse: channel A, gain 128 next time
  digitalWrite(PIN_HX_SCK, LOW);
  interrupts();
  if (v & 0x800000) v |= 0xFF000000;   // sign-extend
  out = (int32_t)v;
  return true;
}
// Average of n readings, ignoring the highest and lowest quarter (wind gusts, a bee landing...).
bool hxAverage(int n, int32_t &out) {
  if (n > 64) n = 64;
  int32_t v[64]; int got = 0;
  for (int i = 0; i < n; i++) { int32_t x; if (hxRead(x, 300)) v[got++] = x; }
  if (got < 3) return false;
  for (int i = 1; i < got; i++) { int32_t k = v[i]; int j = i - 1; while (j >= 0 && v[j] > k) { v[j+1] = v[j]; j--; } v[j+1] = k; }
  int a = got / 4, b = got - got / 4;
  int64_t s = 0; for (int i = a; i < b; i++) s += v[i];
  out = (int32_t)(s / (b - a));
  return true;
}
// Wake the HX711, let it settle, average, power it down again.
bool weighRaw(int n, int32_t &raw) {
  hxWake();
  delay(HX_SETTLE_MS);
  int32_t dump; hxRead(dump, 600); hxRead(dump, 300);   // first readings after power-up are not settled
  bool ok = hxAverage(n, raw);
  hxSleep();
  return ok;
}
float rawToKg(int32_t raw) { return calPerKg ? (raw - calOffset) / calPerKg : NAN; }

// =====================================================================================
// DS18B20 probes: always in the same order (sorted by their built-in address)
// =====================================================================================
void findProbes() {
  ds.begin();
  probes = 0;
  DeviceAddress a;
  ow.reset_search();
  while (probes < 2 && ow.search(a)) {
    if (OneWire::crc8(a, 7) != a[7] || a[0] != 0x28) continue;
    memcpy(probe[probes++], a, 8);
  }
  if (probes == 2 && memcmp(probe[0], probe[1], 8) > 0) { DeviceAddress t; memcpy(t, probe[0], 8); memcpy(probe[0], probe[1], 8); memcpy(probe[1], t, 8); }
  for (int i = 0; i < probes; i++) ds.setResolution(probe[i], DS_RESOLUTION);
  ds.setWaitForConversion(false);
}
uint32_t convMs() { return 750 >> (12 - DS_RESOLUTION); }
float probeC(int i) {
  if (i >= probes) return NAN;
  float c = ds.getTempC(probe[i]);
  return (c == DEVICE_DISCONNECTED_C || c < -55 || c > 125) ? NAN : c;
}
String addrStr(const DeviceAddress a) { char b[24]; snprintf(b, sizeof b, "%02X%02X%02X%02X%02X%02X%02X%02X", a[0],a[1],a[2],a[3],a[4],a[5],a[6],a[7]); return b; }

// =====================================================================================
// Battery
// =====================================================================================
uint16_t batteryMv() {
  pinMode(PIN_BATT, INPUT);
  analogSetPinAttenuation(PIN_BATT, ADC_11db);
  uint32_t s = 0;
  for (int i = 0; i < 16; i++) s += analogReadMilliVolts(PIN_BATT);
  uint32_t mv = (uint32_t)(s / 16 * BATT_DIVIDER);
  return mv < 1000 ? 0 : mv;           // 0 = divider not fitted
}

// =====================================================================================
// ESP-NOW
// =====================================================================================
void onRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {   // esp32 core 3.x
  const uint8_t *mac = info->src_addr;
  if (len != sizeof(HiveAck)) return;
  HiveAck a; memcpy(&a, data, sizeof a);
  if (a.magic != HIVE_MAGIC || a.proto != HIVE_PROTO || a.type != MSG_ACK || a.netId != NET_ID || a.hive != HIVE_NUMBER) return;
  ackMsg = a; memcpy(ackMac, mac, 6); ackSeq = a.seq; ackGot = true;
}

void addPeer(const uint8_t *mac) {
  if (esp_now_is_peer_exist(mac)) return;
  esp_now_peer_info_t p = {};
  memcpy(p.peer_addr, mac, 6);
  p.channel = 0;                       // 0 = whatever channel the radio is on now
  p.ifidx = WIFI_IF_STA;
  p.encrypt = false;
  esp_now_add_peer(&p);
}

bool radioOn = false;
void radioStart() {
  if (radioOn) return;
  // XIAO ESP32-C6 antenna switch: GPIO3 low powers it, GPIO14 picks the antenna.
  pinMode(3, OUTPUT);  digitalWrite(3, LOW);
  pinMode(14, OUTPUT); digitalWrite(14, USE_EXTERNAL_ANTENNA ? HIGH : LOW);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();                   // never join a network; ESP-NOW only
  esp_now_init();
  esp_now_register_recv_cb(onRecv);
  addPeer(BCAST);
  if (stHubKnown) addPeer(stHub);
  radioOn = true;
}
void radioStop() {
  if (!radioOn) return;
  esp_now_deinit();
  WiFi.mode(WIFI_OFF);
  radioOn = false;
}
void setChannel(uint8_t ch) { esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE); }

// Send one reading on the current channel; true when the hub answers.
// To the hub's own address when we know it (the radio retries those by itself), else to everyone.
bool sendOnce(HiveReading &r, int tries, bool bcast) {
  const uint8_t *to = (stHubKnown && !bcast) ? stHub : BCAST;
  for (int t = 0; t < tries; t++) {
    ackGot = false;
    esp_now_send(to, (uint8_t *)&r, sizeof r);
    uint32_t t0 = millis();
    while (millis() - t0 < 60) {
      if (ackGot && ackSeq == r.seq) return true;
      delay(2);
    }
  }
  return false;
}
void learnFromAck() {
  if (!stHubKnown || memcmp(stHub, ackMac, 6)) { memcpy(stHub, ackMac, 6); stHubKnown = true; addPeer(stHub); }
  if (ackMsg.channel >= 1 && ackMsg.channel <= 14) stChannel = ackMsg.channel;
  if (ackMsg.tempMin)   stTempMin   = constrain(ackMsg.tempMin, 5, 1440);
  if (ackMsg.weightMin) stWeightMin = constrain(ackMsg.weightMin, 5, 10080);
}
// Find the hub: last good channel first, then 1..13. The scan shouts to everyone, so a
// replacement hub (different address) is found too. Returns true if it answered.
bool reachHub(HiveReading &r, bool fullScan) {
  if (stChannel) {
    setChannel(stChannel);
    if (sendOnce(r, 3, false) || (fullScan && sendOnce(r, 1, true))) { learnFromAck(); return true; }
  }
  if (!fullScan) return false;
  for (uint8_t ch = 1; ch <= 13; ch++) {
    if (ch == stChannel) continue;
    setChannel(ch);
    if (sendOnce(r, 2, true)) { learnFromAck(); Serial.printf("Hub found on channel %u\n", ch); return true; }
  }
  return false;
}

// Send everything waiting, oldest first. Stops at the first one the hub doesn't take.
int sendBacklog(bool fullScan) {
  int sent = 0;
  radioStart();
  while (stCount) {
    HiveReading r = stLog[0].r;
    uint32_t now = nowSec();
    r.ageSec = now > stLog[0].stamp ? now - stLog[0].stamp : 0;
    if (!(sent ? sendOnce(r, 3, false) : reachHub(r, fullScan))) break;
    if (sent) learnFromAck();
    memmove(&stLog[0], &stLog[1], sizeof(Saved) * (stCount - 1));
    stCount--; sent++;
  }
  return sent;
}

void keep(const HiveReading &r) {
  if (stCount == BACKLOG_MAX) { memmove(&stLog[0], &stLog[1], sizeof(Saved) * (BACKLOG_MAX - 1)); stCount--; }
  stLog[stCount].r = r; stLog[stCount].stamp = nowSec(); stCount++;
}

// =====================================================================================
// One measurement
// =====================================================================================
HiveReading measure(bool withWeight) {
  HiveReading r = {};
  r.magic = HIVE_MAGIC; r.proto = HIVE_PROTO; r.type = MSG_READING; r.hive = HIVE_NUMBER;
  r.netId = NET_ID; r.seq = ++stSeq; r.fwMajor = FW_MAJOR; r.fwMinor = FW_MINOR;

  if (probes) ds.requestTemperatures();          // converts while we do the rest
  uint32_t t0 = millis();

  r.battMv = batteryMv();
  if (r.battMv) r.flags |= RF_BATT;
  if (r.battMv && r.battMv < BATT_LOW_MV) r.flags |= RF_LOWBATT;

  if (withWeight) {
    if (!calPerKg) r.flags |= RF_NOCAL;
    int32_t raw;
    if (weighRaw(WEIGHT_SAMPLES, raw) && calPerKg) {
      float kg = rawToKg(raw);
      r.weightG = (int32_t)lroundf(kg * 1000);
      r.flags |= RF_WEIGHT;
    }
  }

  while (probes && millis() - t0 < convMs() + 20) delay(5);
  float c1 = probeC(0), c2 = probeC(1);
  if (!isnan(c1)) { r.t1 = (int16_t)lroundf(c1 * 100); r.flags |= RF_T1; }
  if (!isnan(c2)) { r.t2 = (int16_t)lroundf(c2 * 100); r.flags |= RF_T2; }
  return r;
}

void printReading(const HiveReading &r) {
  Serial.printf("#%u  T1 %s  T2 %s  weight %s  battery %s\n", r.seq,
    r.flags & RF_T1 ? String(r.t1 / 100.0, 2).c_str() : "--",
    r.flags & RF_T2 ? String(r.t2 / 100.0, 2).c_str() : "--",
    r.flags & RF_WEIGHT ? (String(r.weightG / 1000.0, 2) + " kg").c_str() : (r.flags & RF_NOCAL ? "not calibrated" : "--"),
    r.flags & RF_BATT ? (String(r.battMv / 1000.0, 2) + " V").c_str() : "--");
}

// =====================================================================================
// Setup menu over USB
// =====================================================================================
void loadCal() {
  prefs.begin("hive", true);
  calOffset = prefs.getInt("off", 0);
  calPerKg  = prefs.getFloat("perkg", 0);
  prefs.end();
}
void saveCal() {
  prefs.begin("hive", false);
  prefs.putInt("off", calOffset);
  prefs.putFloat("perkg", calPerKg);
  prefs.end();
}
String readLine(uint32_t timeoutMs) {
  String s; uint32_t t0 = millis();
  while (millis() - t0 < timeoutMs) {
    while (Serial.available()) {
      char c = Serial.read();
      if (c == '\n' || c == '\r') { if (s.length()) { s.trim(); return s; } }
      else s += c;
    }
    delay(10);
  }
  s.trim(); return s;
}
void help() {
  Serial.println(F("\n--- Hive node setup ---"));
  Serial.println(F("  read        one full reading (temperatures, weight, battery)"));
  Serial.println(F("  watch       live weight every second (any key stops) - for the corner test"));
  Serial.println(F("  tare        zero the scale. Platform empty (top board only), nothing on it"));
  Serial.println(F("  cal 20.5    calibrate with a known weight in kg sitting in the middle of the platform"));
  Serial.println(F("  setkg 48.2  nudge the scale so it reads this now (hive on, weight known)"));
  Serial.println(F("  probes      list the temperature probes (warm one in your hand to see which is which)"));
  Serial.println(F("  send        measure and send to the hub now, and say which channel worked"));
  Serial.println(F("  status      calibration, hub, channel, intervals, readings waiting"));
  Serial.println(F("  exit        leave the menu and start normal sleeping"));
}
void status() {
  Serial.printf("Firmware %d.%d, hive %d, net id 0x%08lX\n", FW_MAJOR, FW_MINOR, HIVE_NUMBER, (unsigned long)NET_ID);
  Serial.printf("This node's MAC: %s\n", WiFi.macAddress().c_str());
  Serial.printf("Scale: %s (offset %ld, %.2f counts per kg)\n", calPerKg ? "calibrated" : "NOT calibrated", (long)calOffset, calPerKg);
  if (stHubKnown) Serial.printf("Hub %02X:%02X:%02X:%02X:%02X:%02X on channel %u\n", stHub[0],stHub[1],stHub[2],stHub[3],stHub[4],stHub[5], stChannel);
  else Serial.println("Hub not found yet");
  Serial.printf("Temperature every %u min, weight every %u min. %u readings waiting to send.\n", stTempMin, stWeightMin, stCount);
}
void menu() {
  help();
  uint32_t idle = millis();
  while (millis() - idle < 10UL * 60 * 1000) {          // leaves by itself after 10 quiet minutes
    Serial.print(F("> "));
    String cmd = readLine(60000);
    if (!cmd.length()) continue;
    idle = millis();
    Serial.println(cmd);
    String arg = cmd.indexOf(' ') > 0 ? cmd.substring(cmd.indexOf(' ') + 1) : "";
    String c = cmd.indexOf(' ') > 0 ? cmd.substring(0, cmd.indexOf(' ')) : cmd;
    c.toLowerCase();
    if (c == "read" || c == "r") {
      HiveReading r = measure(true); stSeq--; printReading(r);
      int32_t raw; if (weighRaw(WEIGHT_SAMPLES, raw)) Serial.printf("HX711 raw %ld\n", (long)raw); else Serial.println("HX711 not answering: check DT/SCK/VCC/GND");
    } else if (c == "watch") {
      hxWake(); delay(HX_SETTLE_MS);
      while (Serial.available()) Serial.read();          // drop the rest of the typed line
      while (!Serial.available()) {
        int32_t raw; if (hxAverage(10, raw)) Serial.printf("raw %ld   %s\n", (long)raw, calPerKg ? (String(rawToKg(raw), 2) + " kg").c_str() : "(not calibrated)");
        else Serial.println("HX711 not answering");
      }
      while (Serial.available()) Serial.read();
      hxSleep();
    } else if (c == "tare") {
      Serial.println("Taring... keep everything off the platform.");
      int32_t raw; if (weighRaw(48, raw)) { calOffset = raw; saveCal(); Serial.printf("Zero set (raw %ld). Saved.\n", (long)raw); }
      else Serial.println("HX711 not answering.");
    } else if (c == "cal") {
      float kg = arg.toFloat();
      if (kg <= 0) { Serial.println("Give the weight in kg, e.g. cal 20.5"); continue; }
      int32_t raw; if (!weighRaw(48, raw)) { Serial.println("HX711 not answering."); continue; }
      float per = (raw - calOffset) / kg;
      if (fabsf(per) < 50) { Serial.println("Hardly any change from zero. Did you tare first, and is the weight on? Check the wiring."); continue; }
      calPerKg = per; saveCal();
      Serial.printf("Calibrated: %.2f counts per kg. Saved. Now reads %.2f kg.\n", per, rawToKg(raw));
    } else if (c == "setkg") {
      float kg = arg.toFloat();
      if (!calPerKg || kg <= 0) { Serial.println("Calibrate first, then setkg <kg>."); continue; }
      int32_t raw; if (!weighRaw(48, raw)) { Serial.println("HX711 not answering."); continue; }
      calOffset = raw - (int32_t)lroundf(kg * calPerKg); saveCal();
      Serial.printf("Zero moved. Now reads %.2f kg. Saved.\n", rawToKg(raw));
    } else if (c == "probes") {
      findProbes();
      Serial.printf("%d probe(s) found%s\n", probes, probes < 2 ? " (expected 2: check the 4.7k pull-up and wiring)" : "");
      ds.setWaitForConversion(true); ds.requestTemperatures(); ds.setWaitForConversion(false);
      for (int i = 0; i < probes; i++) Serial.printf("  Probe %d  %s  %.2f °C\n", i + 1, addrStr(probe[i]).c_str(), probeC(i));
    } else if (c == "send") {
      HiveReading r = measure(true); printReading(r); keep(r);
      int n = sendBacklog(true);
      Serial.println(n ? ("Sent " + String(n) + " reading(s). Hub is on channel " + String(stChannel) + ".") : String("The hub did not answer on any channel. Is it powered and on WiFi? Same NET_ID?"));
      radioStop();
    } else if (c == "status") status();
    else if (c == "exit" || c == "sleep") break;
    else help();
  }
  Serial.println("Leaving setup. Normal readings from now on.");
}

// =====================================================================================
void setup() {
  setCpuFrequencyMhz(80);              // plenty for this, and the radio still works
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE
  Serial.setTxTimeoutMs(0);            // don't hang when no computer is listening
#endif
  gpio_hold_dis((gpio_num_t)PIN_HX_SCK);
  hxSleep();                           // HX711 off unless we are weighing

  esp_sleep_wakeup_cause_t why = esp_sleep_get_wakeup_cause();
  bool timerWake = (why == ESP_SLEEP_WAKEUP_TIMER);
  if (!timerWake || stMagic != STATE_MAGIC) {   // power on or RESET: start fresh
    if (stMagic != STATE_MAGIC) { stChannel = 0; stHubKnown = false; stSeq = 0; }
    stCount = 0;                       // the clock restarted, so old readings' times are lost
    stMagic = STATE_MAGIC; stWakes = 0; stFails = 0;
    stTempMin = TEMP_MINUTES; stWeightMin = WEIGHT_MINUTES;
  }
  loadCal();
  findProbes();

  if (!timerWake) {
    delay(1500);                       // give the USB port time to appear
    Serial.println(F("\nHive node. Type m and Enter within 10 seconds for the setup menu."));
    String s = readLine(10000);
    if (s.length() && (s[0] == 'm' || s[0] == 'M')) menu();
  }

  // ---- what this wake does ----
  uint32_t every = max(1, (stWeightMin + stTempMin / 2) / stTempMin);   // weight every Nth wake
  bool weigh = (stWakes % every) == 0;

  uint16_t mv = batteryMv();
  bool low = mv && mv < BATT_LOW_MV, empty = mv && mv < BATT_EMPTY_MV;
  HiveReading r = measure(weigh && !low);   // low battery: skip the scale, it's the hungry part
  printReading(r);
  keep(r);

  // Full channel scan when the hub went missing, but only every 4th failed wake so a hub
  // that is switched off doesn't flatten the battery.
  bool fullScan = !stChannel || stFails % 4 == 0;
  int sent = sendBacklog(fullScan);
  radioStop();
  if (stCount) stFails++; else stFails = 0;
  Serial.printf("Sent %d, %u waiting, channel %u\n", sent, stCount, stChannel);

  // ---- sleep ----
  stWakes++;
  uint32_t sleepMin = empty ? 1440 : low ? max<uint32_t>(stTempMin, 180) : stTempMin;   // the hub may have just changed it
  uint64_t us = (uint64_t)sleepMin * 60ULL * 1000000ULL;
  uint64_t awake = (uint64_t)millis() * 1000ULL;
  if (timerWake && us > awake + 5000000ULL) us -= awake;   // keep the hourly rhythm
  Serial.flush();

  hxSleep();
  gpio_hold_en((gpio_num_t)PIN_HX_SCK);                   // keep the HX711 off while we sleep
#if SOC_GPIO_SUPPORT_HOLD_IO_IN_DSLP && !SOC_GPIO_SUPPORT_HOLD_SINGLE_IO_IN_DSLP
  gpio_deep_sleep_hold_en();
#endif
  esp_sleep_enable_timer_wakeup(us);
  esp_deep_sleep_start();
}

void loop() {}

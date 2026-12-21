// Lab Rax Wi-Fi temperature sensor, ESP32-C3 SuperMini + DS18B20
//
// Wall powered, always awake. Reads a DS18B20 every 5 minutes, keeps the
// readings in a RAM queue and posts them to api.epplabs.ca with the board's
// own Lab Rax write key (wk_...). The key and Wi-Fi are entered in a setup
// portal (access point "LabRax-Temp-XXXX") and saved in NVS, never in code.
//
// Framework: Arduino-ESP32 3.x
// Libraries: OneWire, DallasTemperature, WiFiManager (tzapu), ArduinoJson 7

// ---------------------------------------------------------------- settings
#define FW_VERSION        "1.0.0"

#define SENSOR_PIN        4       // DS18B20 data, 4.7k pull-up to 3V3
#define LED_PIN           8       // SuperMini blue LED (on when the pin is LOW)
#define LED_ACTIVE_LOW    1
#define BUTTON_PIN        9       // BOOT button (LOW when pressed)

#define READ_INTERVAL_S   300     // one reading every 5 minutes
#define QUEUE_SIZE        300     // readings kept while offline (300 x 5 min = 25 h)
#define BULK_MAX          1000    // most readings in one /v1/bulk post

#define RESET_HOLD_MS     3000    // hold BOOT this long to clear Wi-Fi + key
#define HTTP_TIMEOUT_MS   15000
#define STUCK_REBOOT_S    1800    // reboot if Wi-Fi or posting is stuck 30 min
#define WDT_TIMEOUT_S     60      // task watchdog

// Many ESP32-C3 SuperMini boards can't join Wi-Fi at full power. 1 = transmit
// at 8.5 dBm (default for the SuperMini), 0 = full power for other boards.
// Can also be set from platformio.ini with -DSUPERMINI_TX_FIX=0
#ifndef SUPERMINI_TX_FIX
#define SUPERMINI_TX_FIX  1
#endif

#define API_BASE          "https://api.epplabs.ca"
// -------------------------------------------------------------------------

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFiManager.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <ArduinoJson.h>
#include <esp_mac.h>
#include <esp_task_wdt.h>

static const uint32_t BACKOFF_S[] = {30, 60, 120, 300};  // then every 300 s
static const size_t   BACKOFF_STEPS = sizeof(BACKOFF_S) / sizeof(BACKOFF_S[0]);

// ---------------------------------------------------------------- globals
OneWire oneWire(SENSOR_PIN);
DallasTemperature sensors(&oneWire);
Preferences prefs;

String writeKey;          // never printed
String sensorName;
char   macTail[5];        // last 4 hex digits of the MAC, e.g. "A1B2"

bool     fwSent      = false;   // fw goes out once per boot
bool     keyRejected = false;   // server said 401: stop posting
uint32_t nextReadAt  = 0;       // millis()
uint32_t nextPostAt  = 0;
size_t   failCount   = 0;       // for the retry wait
uint32_t lastProgressAt = 0;    // last time the server took our post
bool     wifiWasUp   = false;
uint32_t wifiDownSince = 0;
uint32_t lastWifiKick  = 0;

// ---------------------------------------------------------------- queue
struct Reading {
  uint32_t at;       // millis() when measured
  float    temp;
  int16_t  rssi;
  bool     hasTemp;
  bool     hasRssi;
};

Reading queue[QUEUE_SIZE];
size_t qHead = 0;    // index of the oldest reading
size_t qCount = 0;

Reading &qAt(size_t i) { return queue[(qHead + i) % QUEUE_SIZE]; }

void qPush(const Reading &r) {
  if (qCount == QUEUE_SIZE) {               // full: drop the oldest
    qHead = (qHead + 1) % QUEUE_SIZE;
    qCount--;
    Serial.println("[queue] full, dropped the oldest reading");
  }
  queue[(qHead + qCount) % QUEUE_SIZE] = r;
  qCount++;
}

void qDrop(size_t n) {
  if (n > qCount) n = qCount;
  qHead = (qHead + n) % QUEUE_SIZE;
  qCount -= n;
}

// ---------------------------------------------------------------- LED
// Patterns (SuperMini blue LED):
//   fast blink              setup portal is open
//   1 blink every 2 s       joining Wi-Fi
//   2 blinks every 5 s      Wi-Fi is fine but posts fail (server, Cloudflare)
//   3 blinks every 5 s      write key rejected (401): long-press BOOT
//   off, a flash per post   all good
enum LedMode { LED_OFF, LED_PORTAL, LED_WIFI, LED_SERVER, LED_KEY };
volatile LedMode ledMode = LED_OFF;
volatile bool    ledFlash = false;

void ledWrite(bool on) { digitalWrite(LED_PIN, (on ^ LED_ACTIVE_LOW) ? HIGH : LOW); }

void blinks(int n, uint32_t totalMs) {
  for (int i = 0; i < n; i++) {
    ledWrite(true);  vTaskDelay(pdMS_TO_TICKS(120));
    ledWrite(false); vTaskDelay(pdMS_TO_TICKS(180));
  }
  vTaskDelay(pdMS_TO_TICKS(totalMs - n * 300));
}

void ledTask(void *) {
  for (;;) {
    switch (ledMode) {
      case LED_PORTAL:
        ledWrite(true);  vTaskDelay(pdMS_TO_TICKS(100));
        ledWrite(false); vTaskDelay(pdMS_TO_TICKS(100));
        break;
      case LED_WIFI:   blinks(1, 2000); break;
      case LED_SERVER: blinks(2, 5000); break;
      case LED_KEY:    blinks(3, 5000); break;
      default:
        if (ledFlash) {
          ledFlash = false;
          ledWrite(true); vTaskDelay(pdMS_TO_TICKS(40));
        }
        ledWrite(false);
        vTaskDelay(pdMS_TO_TICKS(50));
    }
  }
}

// ---------------------------------------------------------------- key
bool keyLooksValid(const String &k) {
  if (k.length() != 27 || !k.startsWith("wk_")) return false;
  for (size_t i = 3; i < k.length(); i++) {
    if (!isalnum((unsigned char)k[i])) return false;
  }
  return true;
}

// ---------------------------------------------------------------- portal
// Opens the "LabRax-Temp-XXXX" access point and waits for Wi-Fi, the write
// key and an optional name. Restarts the board once they are saved, so it
// never returns.
[[noreturn]] void runPortal(const char *why) {
  esp_task_wdt_delete(NULL);    // the portal can stay open for hours
  Serial.printf("[portal] %s, opening setup portal\n", why);
  ledMode = LED_PORTAL;

  char apName[20];
  snprintf(apName, sizeof(apName), "LabRax-Temp-%s", macTail);

  const char *keyHtml = " pattern='wk_[A-Za-z0-9]{24}' required autocomplete='off'"
                        " title='wk_ followed by 24 letters and digits'";
  bool badKey = false;

  for (;;) {
    WiFiManager wm;
    wm.setDebugOutput(false);   // keep the key out of the serial log
    wm.setTitle("Lab Rax temp sensor");
    std::vector<const char *> menu = {"wifi", "restart"};
    wm.setMenu(menu);
    wm.setBreakAfterConfig(true);  // come back here even if joining fails: the
                                   // network is saved either way, and the
                                   // restart below joins it with the TX fix
    wm.setSaveConnectTimeout(20);

    WiFiManagerParameter pNote(badKey
        ? "<p style='color:#c00'>That write key wasn't valid. It is wk_ followed by 24 letters and digits.</p>"
        : "<p>Lab Rax admin &rarr; Sensors &rarr; + Add shows the write key once.</p>");
    WiFiManagerParameter pKey("wkey", "Lab Rax write key", "", 27, keyHtml);
    WiFiManagerParameter pName("sname", "Sensor name (optional, for the serial log)",
                               sensorName.c_str(), 32);
    wm.addParameter(&pNote);
    wm.addParameter(&pKey);
    wm.addParameter(&pName);

    Serial.printf("[portal] join Wi-Fi \"%s\" and open http://192.168.4.1\n", apName);
    wm.startConfigPortal(apName);

    String key = String(pKey.getValue());
    key.trim();
    if (!keyLooksValid(key)) {
      Serial.println("[portal] write key missing or not wk_ + 24 letters/digits, asking again");
      badKey = true;
      continue;
    }
    if (!wm.getWiFiIsSaved()) {
      Serial.println("[portal] no Wi-Fi network was saved, asking again");
      badKey = false;
      continue;
    }

    String name = String(pName.getValue());
    name.trim();
    prefs.putString("wkey", key);
    prefs.putString("name", name);
    Serial.println("[portal] saved Wi-Fi, write key and name. Restarting.");
    ledMode = LED_OFF;
    delay(500);
    ESP.restart();
  }
}

void factoryReset() {
  Serial.println("[button] BOOT held 3 s: clearing Wi-Fi and write key");
  prefs.remove("wkey");
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true, true);   // also erases the saved network
  writeKey = "";
  runPortal("reset with the BOOT button");
}

// Called from loop(). BOOT reads LOW only when pressed: holding it while
// plugging in starts download mode instead, so a press is only ever acted on
// once the firmware is running (including the first 5 s after boot).
void checkButton() {
  static uint32_t downSince = 0;
  if (digitalRead(BUTTON_PIN) == LOW) {
    if (downSince == 0) downSince = millis() | 1;
    else if (millis() - downSince >= RESET_HOLD_MS) factoryReset();
  } else {
    downSince = 0;
  }
}

// ---------------------------------------------------------------- Wi-Fi
void wifiStart() {
  char host[24];
  snprintf(host, sizeof(host), "labrax-temp-%s", macTail);
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(host);
  WiFi.setAutoReconnect(true);
  WiFi.begin();                       // network saved by the portal
#if SUPERMINI_TX_FIX
  WiFi.setTxPower(WIFI_POWER_8_5dBm); // must come right after begin()
#endif
  WiFi.setSleep(true);                // modem sleep keeps the board cooler
}

void wifiWatch() {
  bool up = WiFi.status() == WL_CONNECTED;
  if (up && !wifiWasUp) {
    Serial.printf("[wifi] connected to \"%s\", IP %s, signal %d dBm\n",
                  WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), WiFi.RSSI());
    nextPostAt = millis();            // send what waited while offline
  } else if (!up && wifiWasUp) {
    Serial.println("[wifi] connection lost, reconnecting");
    wifiDownSince = millis();
  }
  wifiWasUp = up;

  // Auto-reconnect usually handles it. If not, start over once a minute.
  if (!up && millis() - wifiDownSince > 60000 && millis() - lastWifiKick > 60000) {
    lastWifiKick = millis();
    Serial.println("[wifi] still not connected, restarting Wi-Fi");
    WiFi.disconnect();
    WiFi.begin();
#if SUPERMINI_TX_FIX
    WiFi.setTxPower(WIFI_POWER_8_5dBm);
#endif
  }
}

// ---------------------------------------------------------------- reading
bool tempIsBad(float c) {
  // -127 = probe disconnected, 85 = power-up value before any conversion
  return c == DEVICE_DISCONNECTED_C || c == 85.0f || c < -55.0f || c > 125.0f;
}

void takeReading() {
  Reading r = {};
  r.at = millis();

  if (sensors.getDeviceCount() == 0) {        // probe plugged in late
    sensors.begin();
    sensors.setResolution(12);
  }
  for (int attempt = 1; attempt <= 2; attempt++) {
    sensors.requestTemperatures();            // 12-bit, about 750 ms
    float c = sensors.getTempCByIndex(0);
    if (!tempIsBad(c)) {
      r.temp = roundf(c * 100.0f) / 100.0f;
      r.hasTemp = true;
      break;
    }
    Serial.printf("[sensor] bad read %.2f (try %d of 2)\n", c, attempt);
  }

  if (WiFi.status() == WL_CONNECTED) {
    r.rssi = WiFi.RSSI();
    r.hasRssi = true;
  }

  if (r.hasTemp) Serial.printf("[read] temp %.2f C", r.temp);
  else           Serial.print("[read] no temperature (probe error), left out");
  if (r.hasRssi) Serial.printf(", rssi %d dBm", r.rssi);
  Serial.println();

  if (r.hasTemp || r.hasRssi) {
    qPush(r);
    Serial.printf("[queue] %u waiting\n", (unsigned)qCount);
  }
}

// ---------------------------------------------------------------- posting
enum PostResult { POST_OK, POST_BAD_DATA, POST_KEY, POST_RETRY };

PostResult postQueue() {
  size_t n = qCount < BULK_MAX ? qCount : BULK_MAX;
  bool withFw = !fwSent;
  bool single = (n == 1);
  String url = String(API_BASE) + (single ? "/update" : "/v1/bulk");
  String body;

  if (single) {
    const Reading &r = qAt(0);
    if (r.hasTemp) body += "temp=" + String(r.temp, 2);
    if (r.hasRssi) body += String(body.length() ? "&" : "") + "rssi=" + String(r.rssi);
    if (withFw)    body += String(body.length() ? "&" : "") + "fw=" FW_VERSION;
  } else {
    JsonDocument doc;
    JsonArray updates = doc["updates"].to<JsonArray>();
    uint32_t now = millis();
    for (size_t i = 0; i < n; i++) {          // oldest first
      const Reading &r = qAt(i);
      JsonObject u = updates.add<JsonObject>();
      u["delta_t"] = (now - r.at) / 1000;
      if (r.hasTemp) u["temp"] = serialized(String(r.temp, 2));
      if (r.hasRssi) u["rssi"] = r.rssi;
      if (withFw && i == n - 1) u["fw"] = FW_VERSION;  // newest reading only
    }
    serializeJson(doc, body);
  }

  WiFiClientSecure client;
  client.useBuiltinCACertBundle();            // checks the server's certificate
  client.setHandshakeTimeout(HTTP_TIMEOUT_MS / 1000);
  HTTPClient http;
  http.setConnectTimeout(HTTP_TIMEOUT_MS);
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.setReuse(false);                       // one connection per post

  if (!http.begin(client, url)) {
    Serial.println("[post] could not start the request");
    return POST_RETRY;
  }
  http.addHeader("Content-Type", single ? "application/x-www-form-urlencoded"
                                        : "application/json");
  http.addHeader("X-Write-Key", writeKey);

  Serial.printf("[post] %u reading%s to %s\n", (unsigned)n, single ? "" : "s", url.c_str());
  esp_task_wdt_reset();
  int code = http.POST(body);
  String resp = code > 0 ? http.getString() : String();
  http.end();
  client.stop();

  if (code <= 0) {
    Serial.printf("[post] failed: %s\n", HTTPClient::errorToString(code).c_str());
    return POST_RETRY;
  }

  JsonDocument answer;
  bool isJson = deserializeJson(answer, resp) == DeserializationError::Ok;

  if (code == 200 && isJson && answer["ok"] == true) {
    int saved = answer["saved"] | -1;
    Serial.printf("[post] 200 ok, saved %d\n", saved);
    qDrop(n);
    if (withFw) fwSent = true;
    return POST_OK;
  }
  if (code == 400 || code == 200) {
    const char *err = isJson ? (answer["error"] | "no error message") : "answer was not JSON";
    Serial.printf("[post] %d bad data: %s. Dropped %u reading%s, not retrying\n",
                  code, err, (unsigned)n, n == 1 ? "" : "s");
    qDrop(n);
    if (withFw) fwSent = true;
    return POST_BAD_DATA;
  }
  if (code == 401) {
    Serial.println("[post] 401: write key wrong or revoked. Posting stopped, readings kept."
                   " Hold BOOT 3 s to enter a new key.");
    return POST_KEY;
  }
  if (code == 403 && resp.indexOf('<') >= 0) {
    Serial.println("[post] 403 HTML page: Cloudflare bot protection blocked the post"
                   " (allow api.epplabs.ca under Security > Bots). Readings kept.");
    return POST_RETRY;
  }
  Serial.printf("[post] %d: %s. Readings kept, will retry\n", code, resp.substring(0, 120).c_str());
  return POST_RETRY;
}

void maybePost() {
  if (keyRejected || qCount == 0 || WiFi.status() != WL_CONNECTED) return;
  if ((int32_t)(millis() - nextPostAt) < 0) return;

  switch (postQueue()) {
    case POST_OK:
    case POST_BAD_DATA:
      failCount = 0;
      lastProgressAt = millis();
      nextPostAt = millis();          // anything left goes next loop
      ledMode = LED_OFF;
      ledFlash = true;
      break;
    case POST_KEY:
      keyRejected = true;
      ledMode = LED_KEY;
      break;
    case POST_RETRY: {
      uint32_t wait = BACKOFF_S[failCount < BACKOFF_STEPS ? failCount : BACKOFF_STEPS - 1];
      if (failCount < BACKOFF_STEPS) failCount++;
      nextPostAt = millis() + wait * 1000;
      ledMode = LED_SERVER;
      Serial.printf("[post] next try in %u s\n", (unsigned)wait);
      break;
    }
  }
}

// ---------------------------------------------------------------- setup
void setup() {
  Serial.begin(115200);
  delay(300);

  pinMode(LED_PIN, OUTPUT);
  ledWrite(false);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  xTaskCreate(ledTask, "led", 2048, nullptr, 1, nullptr);

  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(macTail, sizeof(macTail), "%02X%02X", mac[4], mac[5]);

  prefs.begin("labrax", false);
  writeKey   = prefs.getString("wkey", "");
  sensorName = prefs.getString("name", "");

  Serial.println();
  Serial.printf("[boot] Lab Rax temp sensor, firmware %s\n", FW_VERSION);
  Serial.printf("[boot] board %s, name \"%s\", write key %s\n", macTail,
                sensorName.length() ? sensorName.c_str() : "(none)",
                keyLooksValid(writeKey) ? "saved" : "not set");
  Serial.printf("[boot] reading every %d s, Wi-Fi TX fix %s\n", READ_INTERVAL_S,
                SUPERMINI_TX_FIX ? "on (8.5 dBm)" : "off");

  sensors.begin();
  sensors.setResolution(12);
  sensors.setWaitForConversion(true);
  Serial.printf("[sensor] %u DS18B20 found on GPIO%d\n", sensors.getDeviceCount(), SENSOR_PIN);

  {
    WiFi.mode(WIFI_STA);
    WiFiManager wm;
    wm.setDebugOutput(false);
    if (!keyLooksValid(writeKey)) runPortal("no write key saved");
    if (!wm.getWiFiIsSaved())     runPortal("no Wi-Fi saved");
  }

  wifiStart();
  ledMode = LED_WIFI;
  wifiDownSince = millis();

  esp_task_wdt_config_t wdt = {
    .timeout_ms = WDT_TIMEOUT_S * 1000,
    .idle_core_mask = 0,
    .trigger_panic = true,
  };
  if (esp_task_wdt_reconfigure(&wdt) != ESP_OK) esp_task_wdt_init(&wdt);
  esp_task_wdt_add(NULL);

  lastProgressAt = millis();
  nextReadAt = millis() + 2000;   // first reading right after boot
}

// ---------------------------------------------------------------- loop
void loop() {
  esp_task_wdt_reset();
  checkButton();
  wifiWatch();

  if ((int32_t)(millis() - nextReadAt) >= 0) {
    nextReadAt += READ_INTERVAL_S * 1000UL;
    takeReading();
  }

  maybePost();

  if (!keyRejected) {
    if (WiFi.status() != WL_CONNECTED) ledMode = LED_WIFI;
    else if (ledMode == LED_WIFI) ledMode = failCount ? LED_SERVER : LED_OFF;
  }

  // Stuck for 30 min (no Wi-Fi, or the server never takes a post): reboot.
  // The queue is lost, which is fine for a temperature sensor. Not done for
  // a rejected key, since a reboot can't fix that.
  if (!keyRejected && millis() - lastProgressAt > STUCK_REBOOT_S * 1000UL) {
    bool stuck = WiFi.status() != WL_CONNECTED || qCount > 0;
    if (stuck) {
      Serial.println("[watchdog] Wi-Fi or posting stuck for 30 min, rebooting");
      delay(200);
      ESP.restart();
    }
    lastProgressAt = millis();      // idle but healthy
  }

  delay(50);
}

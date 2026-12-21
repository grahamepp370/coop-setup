// ============================================================================
//  Lab Rax hub - ESP32-C3 SuperMini
//
//  * Reads its own DS18B20 probe every 5 minutes.
//  * Listens for Lab Rax battery nodes over ESP-NOW ("hello" -> "hi",
//    then readings as  seq=12&temp=4.25&battery=3.92 ).
//  * Posts everything to Lab Rax  POST /v1/gateway  in batches, with the
//    gateway key (gk_...) entered in the setup portal and kept in NVS.
//
//  Needs Arduino-ESP32 3.3 or newer. Settings are in config.h.
//  The gateway key is never hard-coded, printed or logged.
// ============================================================================

#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_timer.h>
#include <esp_task_wdt.h>
#include <esp_arduino_version.h>
#include <Preferences.h>
#include <WiFiManager.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <math.h>

#include "config.h"
#include "hub_types.h"

#if ESP_ARDUINO_VERSION < ESP_ARDUINO_VERSION_VAL(3, 3, 0)
#error "Lab Rax hub needs Arduino-ESP32 3.3 or newer (Boards Manager: esp32 by Espressif)."
#endif

// ---------------------------------------------------------------------------
//  State
// ---------------------------------------------------------------------------
static Preferences prefs;
static WiFiManager wm;
static OneWire oneWire(PIN_ONEWIRE);
static DallasTemperature probe(&oneWire);

static String   gwKey;                       // from NVS; never printed
static uint8_t  hubMac[6];
static char     hubMacStr[18];

static QueueHandle_t rxQueue = nullptr;
static volatile uint32_t rxOverflow = 0;     // messages lost because rxQueue was full

static Reading *q = nullptr;                 // ring buffer of readings
static size_t   qCap = 0, qHead = 0, qCount = 0;
static uint32_t qDropped = 0;

static Node     nodes[NODE_TABLE_SIZE];

static bool     espNowUp = false;
static uint8_t  espNowChannel = 0;
static bool     wifiWasConnected = false;
static bool     fwSent = false;
static bool     keyRefused = false;
static uint8_t  failStreak = 0;

static uint32_t lastOwnReadingMs = 0;
static bool     ownReadingDone = false;
static uint32_t lastPostAttemptMs = 0;
static uint32_t lastWifiOkMs = 0;
static uint32_t lastServerAnswerMs = 0;
static uint32_t lastReconnectTryMs = 0;
static uint32_t ledPulseUntilMs = 0;
static uint32_t btnDownMs = 0;

static const uint16_t RETRY_DELAYS_S[] = {30, 60, 120, 300};   // then every 300 s

// ---------------------------------------------------------------------------
//  Small helpers
// ---------------------------------------------------------------------------
static void macToStr(const uint8_t *m, char *out) {
  snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
}

static bool keyFormatOk(const String &k) {
  if (k.length() != 27 || !k.startsWith("gk_")) return false;
  for (size_t i = 3; i < k.length(); i++) {
    if (!isalnum((unsigned char)k[i])) return false;
  }
  return true;
}

static void ledWrite(bool on) {
  if (PIN_STATUS_LED < 0) return;
  digitalWrite(PIN_STATUS_LED, on ? STATUS_LED_ON : !STATUS_LED_ON);
}

// Short blink = node message, 3 short blinks every 5 s = key refused.
static void ledUpdate() {
  uint32_t now = millis();
  bool on = false;
  if (keyRefused) {
    uint32_t p = now % 5000;
    on = (p < 600) && ((p % 200) < 80);
  } else if ((int32_t)(ledPulseUntilMs - now) > 0) {
    on = true;
  }
  ledWrite(on);
}

static void feedWatchdog() { esp_task_wdt_reset(); }

static void setupWatchdog() {
  esp_task_wdt_config_t cfg = {};
  cfg.timeout_ms = TASK_WDT_TIMEOUT_S * 1000;
  cfg.idle_core_mask = (1 << CONFIG_FREERTOS_NUMBER_OF_CORES) - 1;
  cfg.trigger_panic = true;
  if (esp_task_wdt_reconfigure(&cfg) != ESP_OK) esp_task_wdt_init(&cfg);
  esp_task_wdt_add(NULL);
}

// ---------------------------------------------------------------------------
//  Reset button (BOOT, GPIO 9)
// ---------------------------------------------------------------------------
static void clearSettingsAndRestart() {
  Serial.println("[reset] BOOT held: clearing Wi-Fi and gateway key, opening the portal");
  prefs.remove("gk");
  wm.resetSettings();
  for (int i = 0; i < 10; i++) { ledWrite(i & 1); delay(50); }
  ESP.restart();
}

// A press must start in the first 5 s after boot, or at any time while the
// key is refused. Held 3 s -> clear and restart.
static void checkResetButton() {
  bool pressed = digitalRead(PIN_BOOT_BUTTON) == LOW;
  uint32_t now = millis();
  if (!pressed) { btnDownMs = 0; return; }
  if (btnDownMs == 0) {
    if (now < RESET_WINDOW_MS || keyRefused) {
      btnDownMs = now ? now : 1;
      Serial.println("[reset] BOOT pressed, keep holding 3 s to clear settings");
    }
    return;
  }
  if (now - btnDownMs >= RESET_HOLD_MS) clearSettingsAndRestart();
}

// ---------------------------------------------------------------------------
//  Reading queue (RAM ring buffer, oldest dropped when full)
// ---------------------------------------------------------------------------
static bool queueInit() {
  for (size_t cap = QUEUE_SIZE; cap >= 50; cap /= 2) {
    q = (Reading *)malloc(cap * sizeof(Reading));
    if (q) { qCap = cap; return true; }
  }
  return false;
}

static void queuePush(const uint8_t *mac, uint32_t measuredMs, const char *values) {
  if (!q) return;
  if (qCount == qCap) {
    qHead = (qHead + 1) % qCap;
    qCount--;
    qDropped++;
    Serial.printf("[queue] full (%u): dropped the oldest reading (%lu dropped so far)\n",
                  (unsigned)qCap, (unsigned long)qDropped);
  }
  Reading &r = q[(qHead + qCount) % qCap];
  memcpy(r.mac, mac, 6);
  r.measuredMs = measuredMs;
  strlcpy(r.values, values, sizeof(r.values));
  qCount++;
}

static void queuePopFront(size_t n) {
  if (n > qCount) n = qCount;
  qHead = (qHead + n) % qCap;
  qCount -= n;
}

// ---------------------------------------------------------------------------
//  JSON value building
// ---------------------------------------------------------------------------
static bool nameOk(const char *n) {
  size_t len = strlen(n);
  if (len < 1 || len > 32 || n[0] < 'a' || n[0] > 'z') return false;
  for (size_t i = 1; i < len; i++) {
    char c = n[i];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
  }
  return true;
}

// Strict JSON number grammar: -?(0|[1-9]\d*)(\.\d+)?([eE][+-]?\d+)?
static bool isJsonNumber(const char *s) {
  const char *p = s;
  if (*p == '-') p++;
  if (*p == '0') p++;
  else if (*p >= '1' && *p <= '9') { while (isdigit((unsigned char)*p)) p++; }
  else return false;
  if (*p == '.') {
    p++;
    if (!isdigit((unsigned char)*p)) return false;
    while (isdigit((unsigned char)*p)) p++;
  }
  if (*p == 'e' || *p == 'E') {
    p++;
    if (*p == '+' || *p == '-') p++;
    if (!isdigit((unsigned char)*p)) return false;
    while (isdigit((unsigned char)*p)) p++;
  }
  return *p == '\0';
}

// Writes the value as JSON into out: a number when it looks like one
// (4.25, -3, +4, 05, .5), otherwise a string of at most 64 characters.
static void valueToJson(const char *v, char *out, size_t cap) {
  if (isJsonNumber(v)) { strlcpy(out, v, cap); return; }

  bool numChars = *v != '\0';
  for (const char *p = v; *p; p++) {
    if (!strchr("0123456789+-.eE", *p)) { numChars = false; break; }
  }
  if (numChars) {
    char *end = nullptr;
    double d = strtod(v, &end);
    if (end && *end == '\0' && isfinite(d)) { snprintf(out, cap, "%.7g", d); return; }
  }

  // String: cut to 64 bytes (not inside a UTF-8 character), then escape.
  size_t n = strlen(v);
  if (n > 64) {
    n = 64;
    while (n > 0 && ((uint8_t)v[n] & 0xC0) == 0x80) n--;
  }
  size_t o = 0;
  if (o + 1 < cap) out[o++] = '"';
  for (size_t i = 0; i < n && o + 7 < cap; i++) {
    uint8_t c = (uint8_t)v[i];
    if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = (char)c; }
    else if (c < 0x20) { o += snprintf(out + o, cap - o, "\\u%04x", c); }
    else out[o++] = (char)c;
  }
  if (o + 1 < cap) out[o++] = '"';
  out[o] = '\0';
}

// Appends  "name":value  to a JSON fragment. False if it doesn't fit.
static bool fragAppend(char *frag, size_t cap, const char *name, const char *jsonValue) {
  size_t len = strlen(frag);
  size_t need = (len ? 1 : 0) + strlen(name) + 3 + strlen(jsonValue);
  if (len + need >= cap) return false;
  snprintf(frag + len, cap - len, "%s\"%s\":%s", len ? "," : "", name, jsonValue);
  return true;
}

static void urlDecode(char *s) {
  char *o = s;
  for (char *p = s; *p; p++) {
    if (*p == '+') *o++ = ' ';
    else if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
      char hex[3] = {p[1], p[2], 0};
      *o++ = (char)strtol(hex, nullptr, 16);
      p += 2;
    } else *o++ = *p;
  }
  *o = '\0';
}

// ---------------------------------------------------------------------------
//  Node table and ESP-NOW peers
// ---------------------------------------------------------------------------
static Node *findNode(const uint8_t *mac, bool create) {
  Node *freeSlot = nullptr, *oldest = nullptr;
  uint32_t now = millis();
  for (auto &n : nodes) {
    if (n.used && memcmp(n.mac, mac, 6) == 0) return &n;
    if (!n.used && !freeSlot) freeSlot = &n;
    if (n.used && (!oldest || now - n.lastSeenMs > now - oldest->lastSeenMs)) oldest = &n;
  }
  if (!create) return nullptr;
  Node *slot = freeSlot ? freeSlot : oldest;
  if (slot->used && slot->isPeer) esp_now_del_peer(slot->mac);
  memset(slot, 0, sizeof(Node));
  slot->used = true;
  memcpy(slot->mac, mac, 6);
  slot->lastSeenMs = now;
  return slot;
}

static uint16_t nodesHeardLastHour() {
  uint16_t c = 0;
  uint32_t now = millis();
  for (auto &n : nodes) if (n.used && now - n.lastSeenMs < 3600000UL) c++;
  return c;
}

static bool ensurePeer(Node *node) {
  if (esp_now_is_peer_exist(node->mac)) { node->isPeer = true; return true; }
  esp_now_peer_info_t p = {};
  memcpy(p.peer_addr, node->mac, 6);
  p.channel = 0;                 // 0 = whatever channel the Wi-Fi is on now
  p.ifidx = WIFI_IF_STA;
  p.encrypt = false;
  esp_err_t err = esp_now_add_peer(&p);
  if (err == ESP_ERR_ESPNOW_FULL) {
    // Drop the peer of the node heard longest ago and try again.
    Node *oldest = nullptr;
    uint32_t now = millis();
    for (auto &n : nodes) {
      if (n.used && n.isPeer && &n != node &&
          (!oldest || now - n.lastSeenMs > now - oldest->lastSeenMs)) oldest = &n;
    }
    if (oldest) { esp_now_del_peer(oldest->mac); oldest->isPeer = false; }
    err = esp_now_add_peer(&p);
  }
  node->isPeer = (err == ESP_OK);
  return node->isPeer;
}

// Runs in the Wi-Fi task: copy and return, nothing else.
static void onEspNowRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if (!rxQueue || !info || !data || len <= 0) return;
  RxMsg m;
  memcpy(m.mac, info->src_addr, 6);
  m.len = (uint8_t)min(len, ESPNOW_TEXT_MAX);
  memcpy(m.data, data, m.len);
  m.data[m.len] = '\0';
  m.rssi = info->rx_ctrl ? (int8_t)info->rx_ctrl->rssi : 0;
  m.ms = millis();
  if (xQueueSend(rxQueue, &m, 0) != pdTRUE) rxOverflow = rxOverflow + 1;
}

static void startEspNow() {
  if (espNowUp) return;
  if (esp_now_init() != ESP_OK) {
    Serial.println("[espnow] init failed, will retry");
    return;
  }
  esp_now_register_recv_cb(onEspNowRecv);
  espNowUp = true;
  espNowChannel = WiFi.channel();
  Serial.printf("[espnow] listening on Wi-Fi channel %u\n", espNowChannel);
}

// ---------------------------------------------------------------------------
//  Handling node messages (main loop)
// ---------------------------------------------------------------------------
static void handleHello(RxMsg &m, const char *macStr) {
  Node *node = findNode(m.mac, true);
  node->lastSeenMs = m.ms;
  node->rssi = m.rssi;
  if (!ensurePeer(node)) {
    Serial.printf("[node] %s hello, but could not add it as a peer\n", macStr);
    return;
  }
  esp_err_t err = esp_now_send(m.mac, (const uint8_t *)"hi", 2);
  Serial.printf("[node] %s hello (rssi %d) -> hi %s\n", macStr, m.rssi,
                err == ESP_OK ? "sent" : "FAILED");
}

static void handleReading(RxMsg &m, const char *macStr) {
  char buf[ESPNOW_TEXT_MAX + 1];
  strlcpy(buf, m.data, sizeof(buf));

  char frag[VALUES_MAX_LEN + 1] = "";
  bool hasSeq = false;
  uint32_t seq = 0, ageS = 0;

  char *save = nullptr;
  for (char *tok = strtok_r(buf, "&", &save); tok; tok = strtok_r(nullptr, "&", &save)) {
    char *eq = strchr(tok, '=');
    if (!eq) { Serial.printf("[node] %s skipped \"%s\" (no '=')\n", macStr, tok); continue; }
    *eq = '\0';
    char *name = tok, *val = eq + 1;
    urlDecode(name);
    urlDecode(val);

    if (strcmp(name, "seq") == 0) { seq = strtoul(val, nullptr, 10); hasSeq = true; continue; }
    if (strcmp(name, "age") == 0) { ageS = strtoul(val, nullptr, 10); continue; }

    if (!nameOk(name)) {
      Serial.printf("[node] %s skipped bad name \"%s\"\n", macStr, name);
      continue;
    }
    if (!strcmp(name, "mac") || !strcmp(name, "delta_t") || !strcmp(name, "created_at") ||
        (ADD_LINK_RSSI && !strcmp(name, "link_rssi"))) {
      Serial.printf("[node] %s skipped reserved name \"%s\"\n", macStr, name);
      continue;
    }
    char jv[140];
    valueToJson(val, jv, sizeof(jv));
    if (!fragAppend(frag, sizeof(frag), name, jv)) {
      Serial.printf("[node] %s skipped \"%s\" (reading too long)\n", macStr, name);
    }
  }

  Node *node = findNode(m.mac, true);
  node->lastSeenMs = m.ms;
  node->rssi = m.rssi;

  if (hasSeq && node->hasSeq && seq == node->lastSeq) {
    Serial.printf("[node] %s seq=%lu repeat, dropped\n", macStr, (unsigned long)seq);
    return;
  }
  if (hasSeq) { node->lastSeq = seq; node->hasSeq = true; }

  if (frag[0] == '\0') {
    Serial.printf("[node] %s message with no values: \"%s\"\n", macStr, m.data);
    return;
  }
#if ADD_LINK_RSSI
  char rs[8];
  snprintf(rs, sizeof(rs), "%d", m.rssi);
  fragAppend(frag, sizeof(frag), "link_rssi", rs);
#endif

  if (ageS > 3456000UL) ageS = 3456000UL;       // cap at 40 days (millis() range)
  queuePush(m.mac, m.ms - ageS * 1000UL, frag);
  Serial.printf("[node] %s seq=%s%lu age=%lus rssi=%d -> {%s}  (queue %u)\n", macStr,
                hasSeq ? "" : "none/", (unsigned long)seq, (unsigned long)ageS, m.rssi, frag,
                (unsigned)qCount);
}

static void handleRx(RxMsg &m) {
  ledPulseUntilMs = millis() + 40;

  // Trim trailing NULs, spaces and line ends.
  while (m.len > 0 && (m.data[m.len - 1] == '\0' || isspace((unsigned char)m.data[m.len - 1]))) {
    m.data[--m.len] = '\0';
  }
  char macStr[18];
  macToStr(m.mac, macStr);

  if (strcmp(m.data, "hello") == 0) handleHello(m, macStr);
  else if (m.len > 0) handleReading(m, macStr);
}

// ---------------------------------------------------------------------------
//  Hub's own probe
// ---------------------------------------------------------------------------
static bool tempOk(float t) {
  return t != DEVICE_DISCONNECTED_C && t > -55.5f && t < 125.5f && fabsf(t - 85.0f) > 0.001f;
}

static void takeOwnReading() {
  float t = DEVICE_DISCONNECTED_C;
  for (int attempt = 0; attempt < 2 && !tempOk(t); attempt++) {
    probe.requestTemperatures();             // ~750 ms at 12 bit
    t = probe.getTempCByIndex(0);
    feedWatchdog();
  }

  char frag[VALUES_MAX_LEN + 1] = "";
  char v[24];
  if (tempOk(t)) {
    snprintf(v, sizeof(v), "%.2f", t);
    fragAppend(frag, sizeof(frag), "temp", v);
  } else {
    Serial.printf("[probe] bad reading (%.2f): check the DS18B20 wiring and 4.7k pull-up\n", t);
  }
  if (WiFi.isConnected()) {
    snprintf(v, sizeof(v), "%d", (int)WiFi.RSSI());
    fragAppend(frag, sizeof(frag), "rssi", v);
  }
  if (!fwSent) {
    fragAppend(frag, sizeof(frag), "fw", "\"" FW_VERSION "\"");
    fwSent = true;
  }
  if (frag[0]) {
    queuePush(hubMac, millis(), frag);
    Serial.printf("[probe] hub %s -> {%s}  (queue %u)\n", hubMacStr, frag, (unsigned)qCount);
  }
}

// ---------------------------------------------------------------------------
//  Posting to Lab Rax
// ---------------------------------------------------------------------------
static void logField(JsonDocument &doc, const char *name) {
  JsonVariant v = doc[name];
  if (v.isNull()) return;
  String s;
  serializeJson(v, s);
  if (s.length() > 200) s = s.substring(0, 200) + "...";
  Serial.printf("[post]   %s: %s\n", name, s.c_str());
}

static PostResult postBatch(size_t n) {
  uint32_t now = millis();
  String body;
  body.reserve(n * (VALUES_MAX_LEN + 48) + 160);
  body = "{\"readings\":[";
  char macStr[18];
  for (size_t i = 0; i < n; i++) {
    const Reading &r = q[(qHead + i) % qCap];
    macToStr(r.mac, macStr);
    if (i) body += ',';
    body += "{\"mac\":\"";
    body += macStr;
    body += "\",\"delta_t\":";
    body += (unsigned long)((now - r.measuredMs) / 1000UL);
    if (r.values[0]) { body += ','; body += r.values; }
    body += '}';
  }
  body += "],\"gateway\":{\"uptime\":";
  body += (unsigned long)(esp_timer_get_time() / 1000000LL);
  body += ",\"nodes\":";
  body += nodesHeardLastHour();
  body += ",\"fw\":\"" FW_VERSION "\",\"rssi\":";
  body += (int)WiFi.RSSI();
  body += "}}";

  WiFiClientSecure client;
  client.useBuiltinCACertBundle();
  HTTPClient http;
  http.setReuse(false);
  http.setConnectTimeout(HTTP_TIMEOUT_MS);
  http.setTimeout(HTTP_TIMEOUT_MS);
  if (!http.begin(client, LABRAX_GATEWAY_URL)) {
    Serial.println("[post] could not start the request");
    return POST_RETRY;
  }
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Gateway-Key", gwKey);

  Serial.printf("[post] %u readings (%u bytes)...\n", (unsigned)n, (unsigned)body.length());
  uint32_t t0 = millis();
  int code = http.POST(body);
  String resp = code > 0 ? http.getString() : String();
  http.end();
  feedWatchdog();
  uint32_t took = millis() - t0;

  if (code <= 0) {
    Serial.printf("[post] failed: %s (%lu ms)\n", HTTPClient::errorToString(code).c_str(),
                  (unsigned long)took);
    return POST_RETRY;
  }
  Serial.printf("[post] HTTP %d (%lu ms)\n", code, (unsigned long)took);

  if (code >= 200 && code < 300) {
    JsonDocument doc;
    if (deserializeJson(doc, resp) == DeserializationError::Ok) {
      Serial.printf("[post]   ok=%s saved=%d\n", doc["ok"].as<bool>() ? "true" : "false",
                    doc["saved"] | -1);
      logField(doc, "skipped");
      logField(doc, "new_sensors");
      logField(doc, "ignored");
      logField(doc, "not_accepted");
    }
    return POST_OK;
  }

  String shortResp = resp.length() > 300 ? resp.substring(0, 300) + "..." : resp;
  if (code == 400) {
    Serial.printf("[post] bad batch, dropped: %s\n", shortResp.c_str());
    return POST_DROPPED;
  }
  if (code == 401) {
    Serial.println("[post] gateway key refused (wrong or revoked). Posting stopped; readings kept.");
    Serial.println("[post] Hold BOOT 3 s to clear it and enter a new key in the portal.");
    return POST_KEY_REFUSED;
  }
  if (code == 403) {
    String lower = resp;
    lower.toLowerCase();
    if (lower.indexOf("<html") >= 0 || lower.indexOf("<!doctype") >= 0) {
      Serial.println("[post] 403 HTML page: Cloudflare bot protection. In Cloudflare, allow "
                     "api.epplabs.ca under Security -> Bots. Readings kept.");
    } else {
      Serial.printf("[post] 403: %s\n", shortResp.c_str());
    }
    return POST_BLOCKED;
  }
  Serial.printf("[post] server error, will retry: %s\n", shortResp.c_str());
  return POST_RETRY;
}

static void maybePost() {
  uint32_t now = millis();
  if (qCount == 0 || keyRefused) { lastServerAnswerMs = now; return; }
  if (!WiFi.isConnected()) return;

  uint32_t waitMs;
  if (failStreak > 0) {
    uint8_t i = failStreak - 1;
    if (i >= sizeof(RETRY_DELAYS_S) / sizeof(RETRY_DELAYS_S[0]))
      i = sizeof(RETRY_DELAYS_S) / sizeof(RETRY_DELAYS_S[0]) - 1;
    waitMs = RETRY_DELAYS_S[i] * 1000UL;
  } else {
    waitMs = qCount >= BATCH_EARLY_COUNT ? 0 : BATCH_INTERVAL_S * 1000UL;
  }
  if (now - lastPostAttemptMs < waitMs) return;
  lastPostAttemptMs = now;

  size_t n = qCount < POST_MAX_READINGS ? qCount : POST_MAX_READINGS;
  PostResult r = postBatch(n);
  now = millis();
  switch (r) {
    case POST_OK:
    case POST_DROPPED:
      queuePopFront(n);
      failStreak = 0;
      lastServerAnswerMs = now;
      break;
    case POST_KEY_REFUSED:
      keyRefused = true;
      lastServerAnswerMs = now;
      break;
    case POST_BLOCKED:
      if (failStreak < 255) failStreak++;
      lastServerAnswerMs = now;           // the server answers; a reboot won't fix it
      break;
    case POST_RETRY:
      if (failStreak < 255) failStreak++;
      break;
  }
  if (r == POST_BLOCKED || r == POST_RETRY) {
    uint8_t i = failStreak - 1;
    if (i > 3) i = 3;
    Serial.printf("[post] %u readings kept, next try in %u s\n", (unsigned)qCount,
                  RETRY_DELAYS_S[i]);
  }
}

// ---------------------------------------------------------------------------
//  Wi-Fi
// ---------------------------------------------------------------------------
static void applyTxPowerFix() {
#if WIFI_TX_POWER_FIX
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
#endif
}

static void onSaveParams();
static WiFiManagerParameter keyParam(
    "gk", "Lab Rax gateway key (gk_ and 24 letters or digits; leave empty to keep the saved key)",
    "", 27, "pattern=\"gk_[A-Za-z0-9]{24}\" autocomplete=\"off\" autocapitalize=\"off\" spellcheck=\"false\"");

static void onSaveParams() {
  String v = keyParam.getValue();
  v.trim();
  if (v.length() == 0) {
    Serial.println(keyFormatOk(gwKey) ? "[portal] key left empty: keeping the saved key"
                                      : "[portal] no gateway key entered");
    return;
  }
  if (!keyFormatOk(v)) {
    Serial.println("[portal] gateway key format is wrong (gk_ + 24 letters/digits): not saved");
    return;
  }
  prefs.putString("gk", v);
  gwKey = v;
  Serial.println("[portal] gateway key saved");
}

// Opens the setup portal. Never returns: restarts when done or timed out.
static void runPortal(uint16_t timeoutS) {
  char apName[24];
  snprintf(apName, sizeof(apName), "LabRax-Hub-%02X%02X", hubMac[4], hubMac[5]);
  Serial.printf("[portal] open: join Wi-Fi \"%s\" and go to 192.168.4.1\n", apName);

  wm.setTitle("Lab Rax hub");
  wm.addParameter(&keyParam);
  wm.setSaveParamsCallback(onSaveParams);
  wm.setBreakAfterConfig(true);
  wm.setConnectTimeout(20);                    // keep each join attempt well under the watchdog
  wm.setSaveConnectTimeout(20);
  wm.setConfigPortalBlocking(false);
  wm.setConfigPortalTimeout(timeoutS);
  wm.startConfigPortal(apName);
  applyTxPowerFix();

  while (true) {
    feedWatchdog();
    checkResetButton();
    ledWrite((millis() / 100) % 2);            // fast blink = portal open
    bool connected = wm.process();
    if (connected) {
      Serial.println(keyFormatOk(gwKey) ? "[portal] Wi-Fi and key saved, restarting"
                                        : "[portal] Wi-Fi saved but still no key, restarting");
      delay(500);
      ESP.restart();
    }
    if (!wm.getConfigPortalActive()) {
      Serial.println("[portal] closed, restarting");
      delay(500);
      ESP.restart();
    }
    delay(10);
  }
}

// Connects with the saved Wi-Fi, or opens the portal (which restarts the hub).
static void connectWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.macAddress(hubMac);
  macToStr(hubMac, hubMacStr);
  Serial.printf("[hub] MAC %s\n", hubMacStr);

  bool keyOk = keyFormatOk(gwKey);
  bool wifiSaved = wm.getWiFiIsSaved();
  if (!keyOk || !wifiSaved) {
    Serial.printf("[hub] %s%s%s: opening the portal\n", wifiSaved ? "" : "no Wi-Fi saved",
                  (!wifiSaved && !keyOk) ? ", " : "", keyOk ? "" : "no gateway key");
    runPortal(0);
  }

  WiFi.setAutoReconnect(true);
  WiFi.begin();
  applyTxPowerFix();
  Serial.printf("[wifi] connecting to \"%s\"", WiFi.SSID().c_str());
  uint32_t t0 = millis();
  while (!WiFi.isConnected() && millis() - t0 < WIFI_CONNECT_WAIT_S * 1000UL) {
    feedWatchdog();
    checkResetButton();
    delay(250);
    if ((millis() - t0) % 2000 < 250) Serial.print('.');
  }
  Serial.println();
  if (!WiFi.isConnected()) {
    Serial.println("[wifi] could not join the saved network");
    runPortal(PORTAL_RETRY_TIMEOUT_S);
  }
}

static void wifiWatch() {
  uint32_t now = millis();
  bool c = WiFi.isConnected();
  if (c) {
    lastWifiOkMs = now;
    if (!wifiWasConnected) {
      uint8_t ch = WiFi.channel();
      Serial.printf("[wifi] connected, IP %s, channel %u, rssi %d\n",
                    WiFi.localIP().toString().c_str(), ch, (int)WiFi.RSSI());
      if (espNowUp && ch != espNowChannel) {
        // Peers were added with channel 0, so they follow the new channel.
        // Nodes notice the silence and send "hello" on every channel again.
        Serial.printf("[espnow] channel changed %u -> %u, nodes will find the hub again\n",
                      espNowChannel, ch);
        espNowChannel = ch;
      }
      startEspNow();
    }
  } else {
    if (wifiWasConnected) Serial.println("[wifi] lost, still listening to nodes, readings kept");
    if (now - lastReconnectTryMs > 30000UL) {
      lastReconnectTryMs = now;
      WiFi.reconnect();
      applyTxPowerFix();
    }
  }
  wifiWasConnected = c;
}

static void stuckCheck() {
  uint32_t now = millis();
  if (now - lastWifiOkMs > STUCK_REBOOT_MIN * 60000UL) {
    Serial.printf("[hub] no Wi-Fi for %d min, rebooting\n", STUCK_REBOOT_MIN);
    delay(200);
    ESP.restart();
  }
  if (now - lastServerAnswerMs > STUCK_REBOOT_MIN * 60000UL) {
    Serial.printf("[hub] posting stuck for %d min, rebooting\n", STUCK_REBOOT_MIN);
    delay(200);
    ESP.restart();
  }
}

// ---------------------------------------------------------------------------
//  Setup and loop
// ---------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(1500);                                 // time for USB serial to appear
  Serial.printf("\n\nLab Rax hub %s (ESP32-C3, Arduino-ESP32 %d.%d.%d)\n", FW_VERSION,
                ESP_ARDUINO_VERSION_MAJOR, ESP_ARDUINO_VERSION_MINOR, ESP_ARDUINO_VERSION_PATCH);

  setupWatchdog();
  if (PIN_STATUS_LED >= 0) { pinMode(PIN_STATUS_LED, OUTPUT); ledWrite(false); }
  pinMode(PIN_BOOT_BUTTON, INPUT_PULLUP);

  probe.begin();
  probe.setResolution(DS18B20_RESOLUTION);
  Serial.printf("[probe] %u DS18B20 found on GPIO %d\n", probe.getDeviceCount(), PIN_ONEWIRE);

  if (!queueInit()) {
    Serial.println("[queue] out of memory, rebooting");
    delay(1000);
    ESP.restart();
  }
  Serial.printf("[queue] room for %u readings\n", (unsigned)qCap);

  rxQueue = xQueueCreate(RX_QUEUE_DEPTH, sizeof(RxMsg));

  prefs.begin("labrax", false);
  gwKey = prefs.getString("gk", "");

  connectWifi();                               // opens the portal (and restarts) if needed

  WiFi.setSleep(false);                        // modem sleep would miss node messages
  wifiWasConnected = false;
  wifiWatch();                                 // logs channel, starts ESP-NOW

  uint32_t now = millis();
  lastWifiOkMs = lastServerAnswerMs = lastPostAttemptMs = now;
  Serial.printf("[hub] running, free heap %u bytes\n", (unsigned)ESP.getFreeHeap());
}

void loop() {
  feedWatchdog();
  checkResetButton();
  wifiWatch();
  if (WiFi.isConnected() && !espNowUp) startEspNow();

  // Node messages that arrived (also those that waited during a post).
  RxMsg m;
  for (int i = 0; i < 16 && xQueueReceive(rxQueue, &m, i == 0 ? pdMS_TO_TICKS(10) : 0) == pdTRUE; i++) {
    handleRx(m);
  }
  if (rxOverflow) {
    Serial.printf("[espnow] %lu messages lost (receive queue full)\n", (unsigned long)rxOverflow);
    rxOverflow = 0;
  }

  uint32_t now = millis();
  if (!ownReadingDone || now - lastOwnReadingMs >= OWN_READING_INTERVAL_S * 1000UL) {
    lastOwnReadingMs = now;
    ownReadingDone = true;
    takeOwnReading();
  }

  maybePost();
  ledUpdate();
  stuckCheck();
}

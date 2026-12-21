// ============================================================================
//  Lab Rax TEST node - ESP32-C3 (any board, nothing wired)
//
//  For testing the hub before real battery nodes exist:
//    1. Broadcasts "hello" on Wi-Fi channels 1 to 13 until the hub answers "hi".
//    2. Every 30 s sends  seq=N&temp=<chip temperature>&uptime=<s>  to the hub.
//       A failed send is retried with the same seq (the hub drops repeats).
//    3. After 5 failed sends in a row it looks for the hub again.
//
//  Stays awake and powered by USB: this is a test tool, not a battery node.
//  The temperature is the C3's internal chip sensor (a few degrees above room).
// ============================================================================

#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>

#define SEND_INTERVAL_MS  30000
#define HELLO_WAIT_MS     300       // wait for "hi" on each channel
#define MAX_TRIES         3         // send attempts per reading
#define PIN_STATUS_LED    8         // SuperMini blue LED, lit when LOW (-1 = none)

static const uint8_t BROADCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static uint8_t  hubMac[6];
static uint8_t  hubChannel = 0;
static volatile bool gotHi = false;
static volatile bool sendDone = false;
static volatile bool sendOk = false;
static uint32_t seq = 0;
static uint8_t  failsInRow = 0;
static uint32_t lastSendMs = 0;

static void led(bool on) {
  if (PIN_STATUS_LED >= 0) digitalWrite(PIN_STATUS_LED, on ? LOW : HIGH);
}

static void onRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if (len >= 2 && memcmp(data, "hi", 2) == 0 && !gotHi) {
    memcpy(hubMac, info->src_addr, 6);
    gotHi = true;
  }
}

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
static void onSent(const wifi_tx_info_t *info, esp_now_send_status_t status) {
#else
static void onSent(const uint8_t *mac, esp_now_send_status_t status) {
#endif
  sendOk = (status == ESP_NOW_SEND_SUCCESS);
  sendDone = true;
}

static void addPeer(const uint8_t *mac, uint8_t channel) {
  if (esp_now_is_peer_exist(mac)) esp_now_del_peer(mac);
  esp_now_peer_info_t p = {};
  memcpy(p.peer_addr, mac, 6);
  p.channel = channel;
  p.ifidx = WIFI_IF_STA;
  p.encrypt = false;
  esp_now_add_peer(&p);
}

// Says hello on every channel until the hub answers.
static void findHub() {
  hubChannel = 0;
  while (!hubChannel) {
    for (uint8_t ch = 1; ch <= 13 && !hubChannel; ch++) {
      esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
      addPeer(BROADCAST, ch);
      gotHi = false;
      esp_now_send(BROADCAST, (const uint8_t *)"hello", 5);
      uint32_t t0 = millis();
      while (!gotHi && millis() - t0 < HELLO_WAIT_MS) delay(5);
      if (gotHi) {
        hubChannel = ch;
        addPeer(hubMac, ch);
        Serial.printf("[test-node] hub %02X:%02X:%02X:%02X:%02X:%02X answered on channel %u\n",
                      hubMac[0], hubMac[1], hubMac[2], hubMac[3], hubMac[4], hubMac[5], ch);
      }
    }
    if (!hubChannel) {
      Serial.println("[test-node] no hub on channels 1-13, trying again in 5 s");
      delay(5000);
    }
  }
  failsInRow = 0;
}

static bool sendText(const char *text) {
  sendDone = false;
  if (esp_now_send(hubMac, (const uint8_t *)text, strlen(text)) != ESP_OK) return false;
  uint32_t t0 = millis();
  while (!sendDone && millis() - t0 < 500) delay(2);
  return sendDone && sendOk;
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  if (PIN_STATUS_LED >= 0) { pinMode(PIN_STATUS_LED, OUTPUT); led(false); }

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  Serial.printf("\n[test-node] my MAC %s\n", WiFi.macAddress().c_str());

  if (esp_now_init() != ESP_OK) {
    Serial.println("[test-node] ESP-NOW init failed, restarting");
    delay(2000);
    ESP.restart();
  }
  esp_now_register_recv_cb(onRecv);
  esp_now_register_send_cb(onSent);

  findHub();
  lastSendMs = millis() - SEND_INTERVAL_MS;    // send the first reading right away
}

void loop() {
  if (millis() - lastSendMs < SEND_INTERVAL_MS) { delay(20); return; }
  lastSendMs = millis();

  seq++;
  char msg[96];
  snprintf(msg, sizeof(msg), "seq=%lu&temp=%.2f&uptime=%lu", (unsigned long)seq,
           temperatureRead(), (unsigned long)(millis() / 1000));

  bool ok = false;
  for (int t = 1; t <= MAX_TRIES && !ok; t++) {
    led(true);
    ok = sendText(msg);
    led(false);
    Serial.printf("[test-node] %s  try %d: %s\n", msg, t, ok ? "delivered" : "no ack");
    if (!ok) delay(200);
  }

  failsInRow = ok ? 0 : failsInRow + 1;
  if (failsInRow >= 5) {
    Serial.println("[test-node] hub lost, looking for it again");
    findHub();
  }
}

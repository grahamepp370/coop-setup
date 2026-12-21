// Types shared by the hub sketch. They live in a header so the Arduino IDE's
// automatic function prototypes can use them.
#pragma once
#include <Arduino.h>
#include "config.h"

#define ESPNOW_TEXT_MAX 250   // Lab Rax nodes send under 250 bytes

// One ESP-NOW message, copied out of the receive callback into a FreeRTOS queue.
struct RxMsg {
  uint8_t  mac[6];
  uint8_t  len;
  int8_t   rssi;
  uint32_t ms;                          // millis() when it arrived
  char     data[ESPNOW_TEXT_MAX + 1];
};

// One reading waiting to be posted. values is a JSON fragment without the
// braces, e.g.  "temp":4.25,"battery":3.92
struct Reading {
  uint8_t  mac[6];
  uint32_t measuredMs;                  // millis() when it was measured
  char     values[VALUES_MAX_LEN + 1];
};

// A node heard over ESP-NOW.
struct Node {
  bool     used;
  bool     hasSeq;
  bool     isPeer;                      // added with esp_now_add_peer (to send "hi")
  int8_t   rssi;                        // last ESP-NOW signal, dBm
  uint8_t  mac[6];
  uint32_t lastSeenMs;
  uint32_t lastSeq;
};

enum PostResult {
  POST_OK,           // 2xx: batch saved, remove it
  POST_DROPPED,      // 400: bad batch, remove it
  POST_KEY_REFUSED,  // 401: stop posting
  POST_BLOCKED,      // 403: Cloudflare (or similar); keep the queue, back off
  POST_RETRY         // 5xx, timeout, no connection; keep the queue, back off
};

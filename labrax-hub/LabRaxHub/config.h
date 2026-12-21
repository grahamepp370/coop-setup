// ============================================================================
//  Lab Rax hub (ESP32-C3) - compile-time settings
//  Wi-Fi and the gateway key are NOT here: they are entered in the setup
//  portal (Wi-Fi network "LabRax-Hub-XXXX") and stored in flash (NVS).
//  Never put a real gk_ key in this file or anywhere else in the code.
// ============================================================================
#pragma once

#define FW_VERSION            "1.0.0"

// ---- Own sensor: DS18B20 waterproof probe on 1-Wire --------------------------
// Data (yellow) -> GPIO 4, with a 4.7k resistor from data to 3V3.
// GPIO 4 avoids the C3 strapping pins (2, 8, 9) and the USB pins (18, 19).
#define PIN_ONEWIRE           4
#define DS18B20_RESOLUTION    12        // 12 bit = 0.0625 C steps, 750 ms per reading

// ---- Timing -------------------------------------------------------------------
#define OWN_READING_INTERVAL_S  300     // hub's own probe: every 5 minutes
#define BATCH_INTERVAL_S        60      // post the queue every 60 s ...
#define BATCH_EARLY_COUNT       100     // ... or sooner when this many readings wait

// ---- Queue ----------------------------------------------------------------------
#define QUEUE_SIZE            500       // readings kept in RAM; oldest dropped when full
#define POST_MAX_READINGS     100       // readings per POST (server allows 1000; 100 keeps
                                        // the request body small enough for the C3's RAM)
#define VALUES_MAX_LEN        200       // bytes of JSON values kept per reading

// ---- Lab Rax server ------------------------------------------------------------
#define LABRAX_GATEWAY_URL    "https://api.epplabs.ca/v1/gateway"
#define HTTP_TIMEOUT_MS       15000

// ---- Wi-Fi ----------------------------------------------------------------------
// SuperMini antenna quirk: many C3 SuperMini boards can't join Wi-Fi at full
// power. 1 = use 8.5 dBm (works on almost all of them; node range drops a little).
// 0 = full power.
#define WIFI_TX_POWER_FIX     1
#define WIFI_CONNECT_WAIT_S   30        // wait this long at boot before opening the portal
#define PORTAL_RETRY_TIMEOUT_S 180      // portal opened because the saved Wi-Fi failed
                                        // closes after 3 min and the hub tries again
                                        // (the portal with no Wi-Fi or key saved never closes)

// ---- ESP-NOW nodes ---------------------------------------------------------------
#define NODE_TABLE_SIZE       32        // nodes remembered (MAC, last seq, RSSI)
#define ADD_LINK_RSSI         1         // 1 = add "link_rssi" (ESP-NOW signal) to node readings
#define RX_QUEUE_DEPTH        32        // ESP-NOW messages buffered while a post is running

// ---- Reset button (BOOT, GPIO 9) -----------------------------------------------------
// Held 3 s within the first 5 s after boot (or at any time while the key is refused):
// clears Wi-Fi and the key and opens the portal again.
#define PIN_BOOT_BUTTON       9
#define RESET_WINDOW_MS       5000
#define RESET_HOLD_MS         3000

// ---- Status LED: blue LED on GPIO 8 on the SuperMini, lit when LOW. -1 = no LED. ----------
#define PIN_STATUS_LED        8
#define STATUS_LED_ON         LOW

// ---- Watchdog -------------------------------------------------------------------------
#define TASK_WDT_TIMEOUT_S    60        // loop() frozen this long -> reboot
#define STUCK_REBOOT_MIN      30        // no Wi-Fi, or posts failing, this long -> reboot

#pragma once

// Copy this file to secrets.h and fill your own values.
// secrets.h is in .gitignore and must never be committed.

// ---- WiFi ----
#define WIFI_SSID "YOUR_WIFI"
#define WIFI_PASS "YOUR_PASSWORD"

// ---- espapi server ----
// Host must match a SAN in the server certificate.
#define ESPAPI_HOST "203.0.113.10"
#define ESPAPI_PORT 8443

// Persistent device key created on the router:
//   espapi-token add esp32 rw config_read
#define ESPAPI_TOKEN "PUT_DEVICE_TOKEN_HERE"

// Refresh interval for the remote config
#define CONFIG_REFRESH_MS 60000

// Speaker on D4 = GPIO4 through N-MOSFET
#define SPEAKER_PIN 4

// ---- Battery monitor (voltage divider) ----
// Battery+ -- R1 --+-- ADC pin -- R2 -- GND, 100 nF from ADC pin to GND.
// Current hardware: 220k / 220k -> 2.1 V at 4.2 V (1S Li-ion).
// WARNING: 220k/220k is only safe up to ~6 V. Do not connect 12 V!
// ADC1 pins: GPIO1..GPIO6 (GPIO4 is the speaker).
#define BATTERY_ADC_PIN 1
#define BATTERY_R1 220000.0f
#define BATTERY_R2 220000.0f
// Fine calibration: compare the reported voltage with a multimeter and adjust.
#define BATTERY_CAL 1.0f
// Linear percentage thresholds; set for your battery:
//   1S Li-ion: 3000..4200 mV
//   (for a 12 V battery use a different divider, e.g. 47k/10k)
#define BATTERY_EMPTY_MV 3000
#define BATTERY_FULL_MV 4200
#define BATTERY_SEND_MS 300000u

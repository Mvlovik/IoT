#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>

#include "secrets.h"

#ifndef RELAY_COUNT
#define RELAY_COUNT 1
#endif

// WT8266-S5 / ESP-12F: IO4 — затвор N-MOSFET (реле), IO14 — светодиод.
static const uint8_t LED_PIN = 14;
static const uint8_t RELAY_PINS[RELAY_COUNT] = { 4 };

static ESP8266WebServer server(80);
static bool relayOn[RELAY_COUNT];
static bool wifiOk = false;
static unsigned long lastBlink = 0;
static bool blinkPhase = false;
static const unsigned long BLINK_MS = 500;
static const char* DEVICE_NAME = "relay-unit";

static bool anyRelayOn() {
    for (int i = 0; i < RELAY_COUNT; ++i) {
        if (relayOn[i]) return true;
    }
    return false;
}

static void writeRelay(int index, bool on) {
    if (index < 0 || index >= RELAY_COUNT) return;
    relayOn[index] = on;
    // N-MOSFET: высокий уровень на затворе открывает транзистор и включает реле
    digitalWrite(RELAY_PINS[index], on ? HIGH : LOW);
}

static String stateJson() {
    String json = "{\"ok\":true,\"name\":\"" + String(DEVICE_NAME) + "\",\"channels\":[";
    for (int i = 0; i < RELAY_COUNT; ++i) {
        if (i) json += ",";
        json += "{\"ch\":" + String(i + 1) + ",\"on\":" + (relayOn[i] ? "1" : "0") + "}";
    }
    json += "]}";
    return json;
}

static void sendState() {
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json; charset=utf-8", stateJson());
}

static void handleRoot() {
    sendState();
}

static void handleInfo() {
    String json = "{\"ok\":true,\"name\":\"" + String(DEVICE_NAME) + "\",\"ip\":\"";
    json += WiFi.localIP().toString() + "\",\"channels\":" + String(RELAY_COUNT);
    json += ",\"uptime\":" + String(millis() / 1000) + ",\"rssi\":" + String(WiFi.RSSI()) + "}";
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json; charset=utf-8", json);
}

static void handleSet() {
    if (!server.hasArg("ch") || !server.hasArg("on")) {
        server.send(400, "application/json; charset=utf-8", "{\"ok\":false,\"error\":\"ch_and_on_required\"}");
        return;
    }
    int ch = server.arg("ch").toInt();
    int on = server.arg("on").toInt();
    if (ch < 1 || ch > RELAY_COUNT) {
        server.send(400, "application/json; charset=utf-8", "{\"ok\":false,\"error\":\"bad_channel\"}");
        return;
    }
    writeRelay(ch - 1, on != 0);
    sendState();
}

static void handleNotFound() {
    server.send(404, "application/json; charset=utf-8", "{\"ok\":false,\"error\":\"not_found\"}");
}

void setup() {
    for (int i = 0; i < RELAY_COUNT; ++i) {
        pinMode(RELAY_PINS[i], OUTPUT);
        digitalWrite(RELAY_PINS[i], LOW);
        relayOn[i] = false;
    }
    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, LOW);

    Serial.begin(115200);
    Serial.println();
    Serial.println("=== Relay Unit ===");

    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.config(IPAddress(STATIC_IP), IPAddress(STATIC_GW), IPAddress(STATIC_MASK), IPAddress(STATIC_DNS));
    WiFi.setAutoReconnect(true);
    WiFi.begin(WIFI_SSID, WIFI_PASS);

    unsigned long started = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - started < 12000) {
        delay(200);
    }

    // если статический адрес не подошёл к подсети — пробуем DHCP
    if (WiFi.status() != WL_CONNECTED) {
        Serial.println("static IP failed, trying DHCP");
        WiFi.disconnect();
        delay(200);
        WiFi.config(IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0),
                    IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0));
        WiFi.begin(WIFI_SSID, WIFI_PASS);
        started = millis();
        while (WiFi.status() != WL_CONNECTED && millis() - started < 15000) {
            delay(200);
        }
    }

    wifiOk = WiFi.status() == WL_CONNECTED;
    if (wifiOk) {
        Serial.print("Wi-Fi connected, IP: ");
        Serial.println(WiFi.localIP());
        digitalWrite(LED_PIN, HIGH);
    } else {
        Serial.println("Wi-Fi failed, working offline");
    }

    server.on("/", handleRoot);
    server.on("/state", sendState);
    server.on("/info", handleInfo);
    server.on("/set", HTTP_GET, handleSet);
    server.on("/set", HTTP_POST, handleSet);
    server.onNotFound(handleNotFound);
    server.begin();
    Serial.println("HTTP server on port 80");
}

void loop() {
    server.handleClient();

    bool connected = WiFi.status() == WL_CONNECTED;
    if (connected != wifiOk) {
        wifiOk = connected;
        Serial.println(wifiOk ? "Wi-Fi up" : "Wi-Fi down");
    }

    if (!wifiOk) {
        digitalWrite(LED_PIN, LOW);
    } else if (anyRelayOn()) {
        unsigned long now = millis();
        if (now - lastBlink >= BLINK_MS) {
            lastBlink = now;
            blinkPhase = !blinkPhase;
            digitalWrite(LED_PIN, blinkPhase ? HIGH : LOW);
        }
    } else {
        digitalWrite(LED_PIN, HIGH);
    }

    delay(5);
}

/*
 * ESP32-C5 Super Mini -> OpenWrt espapi
 *
 * Network and speaker are decoupled:
 *   - configTask: WiFi + NTP + HTTPS GET /api/v1/config (can block/reconnect)
 *   - loop():     LEDC beeps continuously, independent of the network
 *
 * The key is a normal persistent espapi token:
 *   espapi-token add esp32 rw
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <time.h>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "secrets.h"
#include "espapi_ca.h"

// ---- Battery monitor -------------------------------------------------------
// Voltage divider: Battery+ -- R1 --+-- ADC pin -- R2 -- GND.
// Current hardware: 220k / 220k, i.e. 2.1 V at 4.2 V (1S Li-ion).
// WARNING: this divider is only safe up to ~6 V; do not connect 12 V.
// For other batteries set R1/R2 in secrets.h.
// ADC1 pins on ESP32-C5: GPIO1..GPIO6. GPIO4 is used by the speaker.
#ifndef BATTERY_ADC_PIN
#define BATTERY_ADC_PIN 1
#endif
#ifndef BATTERY_R1
#define BATTERY_R1 220000.0f
#endif
#ifndef BATTERY_R2
#define BATTERY_R2 220000.0f
#endif
#ifndef BATTERY_CAL
#define BATTERY_CAL 1.0f
#endif
#ifndef BATTERY_EMPTY_MV
#define BATTERY_EMPTY_MV 3000
#endif
#ifndef BATTERY_FULL_MV
#define BATTERY_FULL_MV 4200
#endif
#ifndef BATTERY_SEND_MS
#define BATTERY_SEND_MS 300000u
#endif

struct SpeakerCfg {
    bool     enabled     = true;
    uint32_t freq_hz     = 2000;
    uint32_t beep_ms     = 150;
    uint32_t period_ms   = 5000;
    uint32_t fade_in_ms  = 20;
    uint32_t fade_out_ms = 20;
    uint32_t volume_pct  = 100;   // 100 = max (50% duty)
};

// ---- access schedule (Xiaomi router blackList) ----
struct AccessRule {
    uint8_t  days = 0x7F;   // bit0 = Пн ... bit6 = Вс
    uint16_t on   = 0;      // минуты от 00:00
    uint16_t off  = 0;
};

struct AccessDevice {
    String   name;
    String   mac;
    bool     enabled  = true;
    bool     allow    = true;   // true = allow, false = block
    bool     has_rules = false;
    std::vector<AccessRule> rules;
};

struct AccessConfig {
    bool   enabled = false;
    bool   dry_run = true;
    String host    = "192.168.0.1";
    String cookie  = "ecos_pw=YOUR_ROUTER_COOKIE; language=cn; bLanguage=ru";
    int    tz_offset_min = 180;
    std::vector<AccessDevice> devices;
};

enum class BeepPhase { Idle, FadeIn, Hold, FadeOut };

static SpeakerCfg       g_cfg;
static portMUX_TYPE     g_cfg_mux = portMUX_INITIALIZER_UNLOCKED;
static BeepPhase        g_phase = BeepPhase::Idle;
static uint32_t         g_phase_start = 0;
static uint32_t         g_last_start = 0;
static uint32_t         g_last_duty = 0xFFFFFFFFu;
static uint32_t         g_beep_count = 0;

static SpeakerCfg snapshot_cfg()
{
    SpeakerCfg c;
    portENTER_CRITICAL(&g_cfg_mux);
    c = g_cfg;
    portEXIT_CRITICAL(&g_cfg_mux);
    return c;
}

// ---------------------------------------------------------------------------
// access schedule: JSON -> structs
// ---------------------------------------------------------------------------
static AccessConfig   g_access;
static std::mutex     g_access_mux;

static AccessConfig snapshot_access()
{
    std::lock_guard<std::mutex> lk(g_access_mux);
    return g_access;
}

static String normalize_mac(const char* raw)
{
    String s(raw ? raw : "");
    s.trim();
    s.toLowerCase();
    s.replace("-", ":");
    if (s.length() != 17) return String();
    for (int i = 0; i < 17; ++i) {
        if ((i % 3) == 2) {
            if (s[i] != ':') return String();
        } else if (!isxdigit((unsigned char)s[i])) {
            return String();
        }
    }
    return s;
}

static int parse_hhmm(const char* value)
{
    if (!value || !*value) return -1;
    int h = 0, m = 0;
    if (sscanf(value, "%d:%d", &h, &m) != 2) return -1;
    if (h < 0 || h > 23 || m < 0 || m > 59) return -1;
    return h * 60 + m;
}

static uint8_t parse_days(JsonVariantConst value)
{
    uint8_t mask = 0;
    auto add = [&](int day) {
        if (day >= 1 && day <= 7) mask |= (uint8_t)(1u << (day - 1));
    };

    if (value.is<const char*>()) {
        const char* s = value.as<const char*>();
        while (s && *s) {
            while (*s && !isdigit((unsigned char)*s)) ++s;
            if (!*s) break;
            add(atoi(s));
            while (*s && isdigit((unsigned char)*s)) ++s;
        }
    } else if (value.is<JsonArrayConst>()) {
        for (JsonVariantConst item : value.as<JsonArrayConst>()) {
            if (item.is<int>()) add(item.as<int>());
            else if (item.is<const char*>()) add(atoi(item.as<const char*>()));
        }
    }

    return mask ? mask : 0x7F;
}

static AccessConfig parse_access(JsonObjectConst root)
{
    AccessConfig c;
    JsonObjectConst access = root["access"].as<JsonObjectConst>();
    if (access.isNull()) return c;

    c.enabled = access["enabled"] | true;
    c.dry_run = access["dry_run"] | true;

    JsonObjectConst router = access["router"].as<JsonObjectConst>();
    if (!router.isNull()) {
        c.host   = String((const char*)(router["host"] | "192.168.0.1"));
        c.cookie = String((const char*)(router["cookie"] |
                                        "ecos_pw=YOUR_ROUTER_COOKIE; language=cn; bLanguage=ru"));
    }

    c.tz_offset_min = root["tz_offset_min"] | 180;
    if (!access["tz_offset_min"].isNull())
        c.tz_offset_min = access["tz_offset_min"] | c.tz_offset_min;
    if (c.tz_offset_min < -720) c.tz_offset_min = -720;
    if (c.tz_offset_min > 840)  c.tz_offset_min = 840;

    JsonArrayConst devices = access["devices"].as<JsonArrayConst>();
    for (JsonObjectConst d : devices) {
        if (c.devices.size() >= 32) break;

        AccessDevice dev;
        dev.name = String((const char*)(d["name"] | ""));
        dev.mac  = normalize_mac((const char*)(d["mac"] | ""));
        if (!dev.mac.length()) continue;

        dev.enabled = d["enabled"] | true;
        const char* mode = d["mode"] | "allow";
        dev.allow = strcmp(mode, "block") != 0;

        JsonArrayConst rules = d["rules"].as<JsonArrayConst>();
        for (JsonObjectConst r : rules) {
            if (dev.rules.size() >= 16) break;

            int on  = parse_hhmm((const char*)(r["on"] | ""));
            int off = parse_hhmm((const char*)(r["off"] | ""));
            if (on < 0 || off < 0 || on == off) continue;

            AccessRule rule;
            rule.on  = (uint16_t)on;
            rule.off = (uint16_t)off;
            rule.days = parse_days(r["days"]);
            dev.rules.push_back(rule);
        }

        dev.has_rules = !dev.rules.empty();
        c.devices.push_back(dev);
    }

    return c;
}

static void apply_cfg(const JsonDocument& doc)
{
    SpeakerCfg c;
    portENTER_CRITICAL(&g_cfg_mux);
    c = g_cfg;
    portEXIT_CRITICAL(&g_cfg_mux);

    JsonObjectConst sp = doc["speaker"];
    if (!sp.isNull()) {
        c.enabled     = sp["enabled"]     | true;
        c.freq_hz     = sp["freq_hz"]     | 2000u;
        c.beep_ms     = sp["beep_ms"]     | 150u;
        c.period_ms   = sp["period_ms"]   | 5000u;
        c.fade_in_ms  = sp["fade_in_ms"]  | 20u;
        c.fade_out_ms = sp["fade_out_ms"] | 20u;
        c.volume_pct  = sp["volume_pct"]  | 100u;
        if (c.freq_hz < 100)        c.freq_hz = 100;
        if (c.freq_hz > 20000)      c.freq_hz = 20000;
        if (c.beep_ms < 10)         c.beep_ms = 10;
        if (c.beep_ms > 5000)       c.beep_ms = 5000;
        if (c.period_ms < 100)      c.period_ms = 100;
        if (c.fade_in_ms > 2000)    c.fade_in_ms = 2000;
        if (c.fade_out_ms > 2000)   c.fade_out_ms = 2000;
        if (c.volume_pct > 100)     c.volume_pct = 100;
    }

    portENTER_CRITICAL(&g_cfg_mux);
    g_cfg = c;
    portEXIT_CRITICAL(&g_cfg_mux);

    AccessConfig ac = parse_access(doc.as<JsonObjectConst>());
    {
        std::lock_guard<std::mutex> lk(g_access_mux);
        g_access = ac;
    }

    Serial.printf("[cfg] access: enabled=%d devices=%u dry_run=%d router=%s\n",
                  (int)ac.enabled, (unsigned)ac.devices.size(),
                  (int)ac.dry_run, ac.host.c_str());
}

static bool fetch_config()
{
    WiFiClientSecure tls;
    tls.setCACert(ESPAPI_CA);
    tls.setTimeout(10);

    HTTPClient http;
    http.setTimeout(10000);
    http.setConnectTimeout(6000);
    String url = String("https://") + ESPAPI_HOST + ":" + ESPAPI_PORT + "/api/v1/config";
    if (!http.begin(tls, url)) {
        Serial.println("[cfg] begin() failed");
        return false;
    }
    http.useHTTP10(true);
    http.addHeader("Accept", "application/json");
    http.addHeader("X-Api-Key", ESPAPI_TOKEN);

    int code = http.GET();
    if (code != 200) {
        String body = http.getString();
        Serial.printf("[cfg] HTTP %d: %s\n", code, body.c_str());
        http.end();
        return false;
    }

    String body = http.getString();
    http.end();

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, body);
    if (err) {
        Serial.printf("[cfg] JSON error: %s\n", err.c_str());
        return false;
    }

    apply_cfg(doc);
    SpeakerCfg c = snapshot_cfg();
    Serial.printf("[cfg] ok: enabled=%d freq=%lu beep=%lu period=%lu vol=%lu fade=%lu/%lu\n",
                  (int)c.enabled, (unsigned long)c.freq_hz,
                  (unsigned long)c.beep_ms, (unsigned long)c.period_ms,
                  (unsigned long)c.volume_pct,
                  (unsigned long)c.fade_in_ms, (unsigned long)c.fade_out_ms);
    return true;
}

static bool time_sync()
{
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    Serial.print("[time] syncing");
    time_t now = 0;
    for (int i = 0; i < 30; ++i) {
        now = time(nullptr);
        if (now > 1700000000) break;
        delay(500);
        Serial.print('.');
    }
    Serial.printf("\n[time] %ld\n", (long)now);
    return now > 1700000000;
}

static void wifi_scan_band(const char* label, wifi_band_mode_t mode)
{
    if (!WiFi.setBandMode(mode)) {
        Serial.printf("[wifi] band %s: not supported\n", label);
        return;
    }
    Serial.printf("[wifi] scan %s...\n", label);
    int n = WiFi.scanNetworks(false, true);
    Serial.printf("[wifi] %s: found %d network(s)\n", label, n);
    for (int i = 0; i < n; ++i) {
        int ch = WiFi.channel(i);
        Serial.printf("[wifi] %s %2d: %-32s rssi=%4d ch=%3d enc=%d\n",
                      label, i, WiFi.SSID(i).c_str(), WiFi.RSSI(i), ch,
                      (int)WiFi.encryptionType(i));
    }
    WiFi.scanDelete();
}

static void wifi_scan_log()
{
    wifi_scan_band("2.4G", WIFI_BAND_MODE_2G_ONLY);
    wifi_scan_band("5G", WIFI_BAND_MODE_5G_ONLY);
    WiFi.setBandMode(WIFI_BAND_MODE_AUTO);
    Serial.println("[wifi] band mode: auto");
}

// Проверка сети и TLS без токена: /espapi-ca.crt отдаётся без авторизации.
static void probe_server()
{
    WiFiClientSecure tls;
    tls.setCACert(ESPAPI_CA);
    tls.setTimeout(10);

    HTTPClient http;
    http.setTimeout(8000);
    http.setConnectTimeout(5000);
    String url = String("https://") + ESPAPI_HOST + ":" + ESPAPI_PORT + "/espapi-ca.crt";
    if (!http.begin(tls, url)) {
        Serial.println("[net] probe begin failed");
        return;
    }
    http.useHTTP10(true);
    int code = http.GET();
    Serial.printf("[net] %s -> HTTP %d\n", url.c_str(), code);
    http.end();
}

static uint32_t read_battery_mv()
{
    uint32_t sum = 0;
    const int samples = 16;
    for (int i = 0; i < samples; ++i) {
        int32_t mv = analogReadMilliVolts(BATTERY_ADC_PIN);
        if (mv > 0) sum += (uint32_t)mv;
        delay(2);
    }
    float adc_mv = (float)sum / (float)samples;
    float ratio = (BATTERY_R1 + BATTERY_R2) / BATTERY_R2;
    return (uint32_t)(adc_mv * ratio * BATTERY_CAL + 0.5f);
}

static int battery_pct(uint32_t mv)
{
    if (mv <= BATTERY_EMPTY_MV) return 0;
    if (mv >= BATTERY_FULL_MV) return 100;
    return (int)((uint64_t)(mv - BATTERY_EMPTY_MV) * 100u /
                 (uint64_t)(BATTERY_FULL_MV - BATTERY_EMPTY_MV));
}

static bool send_battery()
{
    uint32_t mv = read_battery_mv();
    int pct = battery_pct(mv);
    int rssi = WiFi.RSSI();

    Serial.printf("[batt] %lu mV, %d%%, rssi=%d\n",
                  (unsigned long)mv, pct, rssi);

    WiFiClientSecure tls;
    tls.setCACert(ESPAPI_CA);
    tls.setTimeout(10);

    HTTPClient http;
    http.setTimeout(10000);
    http.setConnectTimeout(6000);
    String url = String("https://") + ESPAPI_HOST + ":" + ESPAPI_PORT +
                 "/api/v1/telemetry/battery?mv=" + String(mv) +
                 "&pct=" + String(pct) + "&rssi=" + String(rssi);
    if (!http.begin(tls, url)) {
        Serial.println("[batt] begin() failed");
        return false;
    }
    http.useHTTP10(true);
    http.addHeader("X-Api-Key", ESPAPI_TOKEN);
    int code = http.POST("");
    if (code != 200) {
        String body = http.getString();
        Serial.printf("[batt] HTTP %d: %s\n", code, body.c_str());
        http.end();
        return false;
    }
    http.end();
    Serial.println("[batt] sent");
    return true;
}

// Runs in its own task: blocking network code must not stop the beeper.
static void config_task(void*)
{
    WiFi.mode(WIFI_STA);
    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);
    WiFi.setSleep(false);
    WiFi.setTxPower(WIFI_POWER_19_5dBm);

    WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info) {
        if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED) {
            Serial.printf("[wifi] event: connected ch=%d\n",
                          info.wifi_sta_connected.channel);
        } else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
            Serial.printf("[wifi] event: disconnected reason=%d\n",
                          info.wifi_sta_disconnected.reason);
        } else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
            Serial.printf("[wifi] event: got ip %s\n",
                          WiFi.localIP().toString().c_str());
        }
    });

    wifi_scan_log();

    // «YOUR_WIFI_SSID» найдена на 2.4 ГГц; фиксируем диапазон, чтобы C5 не тратил
    // время на 5 ГГц и не терял слабый 2.4-сигнал.
    WiFi.setBandMode(WIFI_BAND_MODE_2G_ONLY);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    Serial.printf("[wifi] connecting to \"%s\"", WIFI_SSID);

    uint32_t last_reconnect = millis();
    uint32_t last_fetch = 0;
    uint32_t next_battery = 0;
    bool announced = false;
    bool time_ok = false;

    for (;;) {
        wl_status_t st = WiFi.status();

        if (st == WL_CONNECTED) {
            if (!announced) {
                Serial.printf("\n[wifi] %s rssi=%d\n",
                              WiFi.localIP().toString().c_str(), WiFi.RSSI());
                announced = true;
                last_reconnect = millis();
                last_fetch = 0;
                if (!time_ok) time_ok = time_sync();
                if (time_ok) probe_server();
            }
            if (last_fetch == 0 || millis() - last_fetch >= CONFIG_REFRESH_MS) {
                fetch_config();
                last_fetch = millis();
            }
            if (next_battery == 0 || (int32_t)(millis() - next_battery) >= 0) {
                bool ok = send_battery();
                next_battery = millis() + (ok ? BATTERY_SEND_MS : 30000u);
            }
        } else {
            if (announced) {
                Serial.println("[wifi] lost");
                announced = false;
            }
            // Полный перезапуск станции: WiFi.reconnect() может вернуть
            // "sta is connecting", если драйвер завис в попытке подключения.
            if (millis() - last_reconnect > 30000) {
                Serial.printf("[wifi] status=%d, restart\n", (int)st);
                WiFi.disconnect();
                delay(100);
                WiFi.begin(WIFI_SSID, WIFI_PASS);
                last_reconnect = millis();
            }
        }

        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

// ---------------------------------------------------------------------------
// access schedule: Xiaomi router blackList (getQos / setQoS)
// ---------------------------------------------------------------------------
static bool mac_in(const std::vector<String>& list, const String& mac)
{
    for (const auto& item : list) {
        if (item.equalsIgnoreCase(mac)) return true;
    }
    return false;
}

static void add_unique(std::vector<String>& list, const String& mac)
{
    if (mac.length() && !mac_in(list, mac)) list.push_back(mac);
}

static void remove_mac(std::vector<String>& list, const String& mac)
{
    for (size_t i = 0; i < list.size();) {
        if (list[i].equalsIgnoreCase(mac)) list.erase(list.begin() + i);
        else ++i;
    }
}

static JsonObjectConst find_device(JsonArrayConst arr, const String& mac)
{
    for (JsonObjectConst o : arr) {
        const char* m = o["qosListMac"] | "";
        if (mac.equalsIgnoreCase(m)) return o;
    }
    return JsonObjectConst();
}

static bool router_get_snapshot(const AccessConfig& cfg, String& out)
{
    WiFiClient client;
    HTTPClient http;
    http.setTimeout(8000);
    http.setConnectTimeout(5000);

    String url = String("http://") + cfg.host + "/goform/getQos??random=" +
                 String(millis()) + "%26modules%3Dlocalhost%2ConlineList%2CblackList";
    if (!http.begin(client, url)) {
        Serial.println("[access] router: begin failed");
        return false;
    }

    http.addHeader("Accept", "*/*");
    http.addHeader("Referer", String("http://") + cfg.host + "/index.html");
    http.addHeader("User-Agent",
                   "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
                   "AppleWebKit/537.36 (KHTML, like Gecko) "
                   "Chrome/154.0.0.0 Safari/537.36");
    http.addHeader("Cookie", cfg.cookie);

    int code = http.GET();
    if (code == 200) out = http.getString();
    http.end();

    if (code != 200) {
        Serial.printf("[access] router: getQos HTTP %d\n", code);
        return false;
    }
    if (!out.startsWith("{")) {
        Serial.println("[access] router: getQos returned non-JSON (cookie?)");
        return false;
    }
    return true;
}

static bool router_post_qos(const AccessConfig& cfg, const String& body, int& code)
{
    WiFiClient client;
    HTTPClient http;
    http.setTimeout(8000);
    http.setConnectTimeout(5000);

    String url = String("http://") + cfg.host + "/goform/setQoS?random=" +
                 String(millis());
    if (!http.begin(client, url)) {
        Serial.println("[access] router: begin failed");
        return false;
    }

    http.addHeader("Accept", "*/*");
    http.addHeader("Referer", String("http://") + cfg.host + "/index.html");
    http.addHeader("User-Agent",
                   "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
                   "AppleWebKit/537.36 (KHTML, like Gecko) "
                   "Chrome/154.0.0.0 Safari/537.36");
    http.addHeader("Cookie", cfg.cookie);
    http.addHeader("Content-Type", "application/json");

    code = http.POST((uint8_t*)body.c_str(), body.length());
    http.end();
    return code > 0;
}

static bool apply_access_policy(const AccessConfig& cfg,
                                const std::vector<String>& blocked)
{
    static const char* kBlockRemark = "blocked-by-esp32c5";

    String state;
    if (!router_get_snapshot(cfg, state)) return false;

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, state);
    if (err) {
        Serial.printf("[access] router: JSON %s\n", err.c_str());
        return false;
    }

    JsonArrayConst oldArr    = doc["blackList"].as<JsonArrayConst>();
    JsonArrayConst onlineArr = doc["onlineList"].as<JsonArrayConst>();
    if (doc["onlineList"].isNull()) {
        Serial.println("[access] router: no onlineList");
        return false;
    }

    std::vector<String> old_all;   // all entries currently in blackList
    std::vector<String> base;      // entries not created by this firmware
    for (JsonObjectConst o : oldArr) {
        String mac = normalize_mac((const char*)(o["qosListMac"] | ""));
        if (!mac.length()) continue;
        add_unique(old_all, mac);
        const char* remark = o["qosListRemark"] | "";
        if (strcmp(remark, kBlockRemark) != 0) add_unique(base, mac);
    }

    std::vector<String> managed;
    for (const auto& dev : cfg.devices) {
        if (dev.enabled && dev.has_rules) add_unique(managed, dev.mac);
    }

    // preserve manual blocks; remove only devices managed by this schedule
    std::vector<String> want = base;
    for (const auto& mac : managed) remove_mac(want, mac);
    for (const auto& mac : blocked) add_unique(want, mac);

    bool same = want.size() == old_all.size();
    if (same) {
        for (const auto& mac : want) {
            if (!mac_in(old_all, mac)) { same = false; break; }
        }
    }
    if (same) return true;

    if (cfg.dry_run) {
        Serial.printf("[access] dry-run: blocked=%u (router not changed)\n",
                      (unsigned)want.size());
        return true;
    }

    JsonDocument newDoc;
    JsonArray nb = newDoc.to<JsonArray>();
    for (const String& mac : want) {
        JsonObject dst = nb.add<JsonObject>();

        JsonObjectConst src = find_device(onlineArr, mac);
        if (src.isNull()) src = find_device(oldArr, mac);
        if (!src.isNull()) {
            dst.set(src);
        } else {
            dst["qosListHostname"]    = "unknown";
            dst["qosListIP"]          = "0.0.0.0";
            dst["qosListConnectType"] = "wires";
            dst["qosListMac"]         = mac;
            dst["qosListDownSpeed"]   = "0";
            dst["qosListUpSpeed"]     = "0";
            dst["qosListDownLimit"]   = "0";
            dst["qosListUpLimit"]     = "0";
        }
        dst["qosListRemark"] = kBlockRemark;
        dst["qosListAccess"] = "false";
        if (dst["qosListMac"].isNull()) dst["qosListMac"] = mac;
    }
    doc["blackList"].set(nb);

    String payload;
    serializeJson(doc, payload);

    Serial.printf("[access] setQoS: blocked=%u\n", (unsigned)want.size());
    int code = 0;
    if (!router_post_qos(cfg, payload, code)) {
        Serial.println("[access] router: setQoS request failed");
        return false;
    }
    if (code != 200 && code != 204) {
        Serial.printf("[access] router: setQoS HTTP %d\n", code);
        return false;
    }
    Serial.println("[access] applied");
    return true;
}

static bool access_rule_active(const AccessRule& rule, int weekday, int minutes)
{
    if (weekday < 1 || weekday > 7) return false;
    if (!(rule.days & (uint8_t)(1u << (weekday - 1)))) return false;
    if (rule.on < rule.off) return minutes >= rule.on && minutes < rule.off;
    return minutes >= rule.on || minutes < rule.off;
}

static void access_task(void*)
{
    uint32_t last_check = 0;

    for (;;) {
        if (WiFi.status() == WL_CONNECTED) {
            time_t now = time(nullptr);
            if (now > 1700000000) {
                if (last_check == 0 || millis() - last_check >= 30000) {
                    last_check = millis();

                    AccessConfig cfg = snapshot_access();
                    if (!cfg.enabled) {
                        // nothing: keep whatever is on the router
                    } else {
                        time_t local = now + (time_t)cfg.tz_offset_min * 60;
                        struct tm tmv {};
                        gmtime_r(&local, &tmv);
                        int weekday = tmv.tm_wday == 0 ? 7 : tmv.tm_wday;
                        int minutes = tmv.tm_hour * 60 + tmv.tm_min;

                        std::vector<String> blocked;
                        for (const auto& dev : cfg.devices) {
                            if (!dev.enabled || !dev.has_rules) continue;
                            bool active = false;
                            for (const auto& rule : dev.rules) {
                                if (access_rule_active(rule, weekday, minutes)) {
                                    active = true;
                                    break;
                                }
                            }
                            bool block = dev.allow ? !active : active;
                            if (block) add_unique(blocked, dev.mac);
                        }

                        apply_access_policy(cfg, blocked);
                    }
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void setup()
{
    // Прижимаем затвор N-MOSFET к земле с первой инструкции.
    pinMode(SPEAKER_PIN, OUTPUT);
    digitalWrite(SPEAKER_PIN, LOW);

    Serial.begin(115200);
    delay(1200);
    Serial.println("\nESP32-C5 espapi client");

    bool ledc_ok = ledcAttach(SPEAKER_PIN, 2000, 10);
    ledcWrite(SPEAKER_PIN, 0);
    Serial.printf("[ledc] pin=%d attach=%d\n", SPEAKER_PIN, (int)ledc_ok);

    analogReadResolution(12);
    analogSetPinAttenuation(BATTERY_ADC_PIN, ADC_11db);

    xTaskCreate(config_task, "config", 16384, nullptr, 1, nullptr);
    xTaskCreate(access_task, "access", 16384, nullptr, 1, nullptr);
}

static void set_duty(uint32_t d)
{
    if (d != g_last_duty) {
        ledcWrite(SPEAKER_PIN, d);
        g_last_duty = d;
    }
}

void loop()
{
    SpeakerCfg cfg = snapshot_cfg();
    uint32_t now = millis();
    uint32_t target = (512u * cfg.volume_pct) / 100u;

    if (!cfg.enabled || target == 0) {
        if (g_phase != BeepPhase::Idle) {
            set_duty(0);
            g_phase = BeepPhase::Idle;
        }
        g_last_start = now;
        delay(5);
        return;
    }

    switch (g_phase) {
        case BeepPhase::Idle:
            if (now - g_last_start >= cfg.period_ms) {
                g_last_start = now;
                g_phase_start = now;
                ledcChangeFrequency(SPEAKER_PIN, cfg.freq_hz, 10);
                if (cfg.fade_in_ms > 0) {
                    g_phase = BeepPhase::FadeIn;
                    set_duty(0);
                } else {
                    g_phase = BeepPhase::Hold;
                    set_duty(target);
                }
                if ((++g_beep_count % 10) == 1)
                    Serial.printf("[beep] #%lu freq=%lu beep=%lums period=%lums vol=%lu fade=%lu/%lu\n",
                                  (unsigned long)g_beep_count,
                                  (unsigned long)cfg.freq_hz,
                                  (unsigned long)cfg.beep_ms,
                                  (unsigned long)cfg.period_ms,
                                  (unsigned long)cfg.volume_pct,
                                  (unsigned long)cfg.fade_in_ms,
                                  (unsigned long)cfg.fade_out_ms);
            }
            break;

        case BeepPhase::FadeIn: {
            uint32_t el = now - g_phase_start;
            if (el >= cfg.fade_in_ms) {
                set_duty(target);
                g_phase = BeepPhase::Hold;
                g_phase_start = now;
            } else {
                set_duty((uint32_t)((uint64_t)target * el / cfg.fade_in_ms));
            }
            break;
        }

        case BeepPhase::Hold:
            if (now - g_phase_start >= cfg.beep_ms) {
                if (cfg.fade_out_ms > 0) {
                    g_phase = BeepPhase::FadeOut;
                    g_phase_start = now;
                } else {
                    set_duty(0);
                    g_phase = BeepPhase::Idle;
                }
            }
            break;

        case BeepPhase::FadeOut: {
            uint32_t el = now - g_phase_start;
            if (el >= cfg.fade_out_ms) {
                set_duty(0);
                g_phase = BeepPhase::Idle;
            } else {
                set_duty((uint32_t)((uint64_t)target * (cfg.fade_out_ms - el) / cfg.fade_out_ms));
            }
            break;
        }
    }

    delay(5);
}

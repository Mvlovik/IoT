# IoT — умный дом на OpenWrt

Демон `espapi` для OpenWrt, веб-интерфейс и устройства на ESP32/ESP8266.

## Возможности

- HTTPS API и веб-интерфейс.
- Ключи доступа с правами на конфиг, свет, воду, реле и телеметрию.
- Хранение конфигурации в JSON на роутере.
- Управление светом, реле и водяной станцией.
- Расписание доступа клиентов роутера по MAC-адресам.
- Телеметрия батареи ESP32.
- Let's Encrypt или локальный CA для HTTPS.

## Архитектура

```text
ESP32/ESP8266 ──HTTPS (pinned CA, X-Api-Key)──> OpenWrt: espapi
Браузер       ──HTTPS────────────────────────> espapi
espapi        ──JSON─────────────────────────> /etc/espapi/data/config.json
```

## Структура

| Путь | Назначение |
|---|---|
| `router/` | демон `espapi`, init-скрипты, LuCI |
| `web/` | веб-интерфейс (React + Vite) |
| `esp32-config-client/` | прошивка ESP32 |
| `relay-unit/` | прошивка ESP8266 для реле |
| `build_*.sh` | сборка OpenSSL и `espapi` |
| `deploy.py`, `provision*.py` | деплой и выдача ключей |
| `config.example.json` | пример конфигурации |

## Быстрый старт

### Роутер

```sh
./build_openssl.sh
./build_espapi.sh
python deploy.py
```

`deploy.py` копирует демон, init-скрипты и веб-интерфейс на роутер.
Пароль задаётся через `ROUTER_PASSWORD`.

### Веб-интерфейс

```sh
cd web
npm ci
npm run build
```

### ESP32

```sh
cd esp32-config-client
cp include/secrets.example.h include/secrets.h
# заполните Wi-Fi, адрес сервера и токен
pio run -t upload
```

`secrets.h` не коммитится.

### Ключи

```sh
espapi-token add phone rw
espapi-token add tablet ro
espapi-token add esp32 rw config_read
```

## API

Авторизация: `X-Api-Key: <token>` или `Authorization: Bearer <token>`.

| Метод | Путь | Право |
|---|---|---|
| GET/PUT | `/api/v1/config` | `config_read` / `config_write` |
| GET/POST/PATCH/DELETE | `/api/v1/tokens` | `admin` |
| GET | `/api/v1/devices` | `devices` |
| POST | `/api/v1/devices/wake` | `devices` |
| GET/POST | `/api/v1/light` | `light` |
| GET/POST | `/api/v1/water/...` | `water` / `water_control` |
| GET/POST/PATCH/DELETE | `/api/v1/relays` | `relays` |
| GET/POST | `/api/v1/telemetry/battery` | `config_read` / `telemetry` |

## Конфигурация

Пример — `config.example.json`. Основные секции:

```json
{
  "device": "esp32",
  "speaker": { "enabled": true, "freq_hz": 2000, "beep_ms": 150 },
  "access": {
    "enabled": true,
    "router": { "host": "192.0.2.1", "cookie": "ecos_pw=YOUR_ROUTER_COOKIE" },
    "devices": []
  }
}
```

## Безопасность

- Используйте HTTPS и закрепите CA в прошивке.
- Административные ключи создавайте только локально через LuCI или CLI.
- Не коммитьте `secrets.h`, `tokens.local.txt`, `config.json` и ключи.
- Замените примерные адреса и токены на свои.

## Примечание

Адреса `192.0.2.0/24`, `203.0.113.0/24` и `2001:db8::/32` — документационные примеры.

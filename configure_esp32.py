import os, re, paramiko

PWD = os.environ["ROUTER_PASSWORD"]
ROOT = r"C:\espapi"
secrets = os.path.join(ROOT, "esp32-config-client", "include", "secrets.h")

c = paramiko.SSHClient()
c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
c.connect("192.168.10.1", username="root", password=PWD, look_for_keys=False, allow_agent=False, timeout=15)

def run(cmd):
    _, out, err = c.exec_command(cmd, timeout=60)
    o = out.read().decode("utf-8", "replace")
    e = err.read().decode("utf-8", "replace")
    rc = out.channel.recv_exit_status()
    if rc != 0:
        raise RuntimeError(f"{cmd}: rc={rc} {e}")
    return o

ssid = run("uci get wireless.default_radio0.ssid").strip()
enc  = run("uci get wireless.default_radio0.encryption").strip()
try:
    key = run("uci get wireless.default_radio0.key").strip()
except Exception:
    key = ""
if not key:
    ssid = run("uci get wireless.default_radio1.ssid").strip()
    enc  = run("uci get wireless.default_radio1.encryption").strip()
    key = run("uci get wireless.default_radio1.key").strip()

esp32 = run("/etc/espapi/bin/espapi-token show esp32").strip()

with open(secrets, encoding="utf-8") as f:
    src = f.read()
src = re.sub(r'#define WIFI_SSID "[^"]*"', f'#define WIFI_SSID "{ssid}"', src)
src = re.sub(r'#define WIFI_PASS "[^"]*"', f'#define WIFI_PASS "{key}"', src)
m = re.search(r'#define ESPAPI_TOKEN "([^"]*)"', src)
tok_changed = False
if not m or m.group(1) != esp32:
    src = re.sub(r'#define ESPAPI_TOKEN "[^"]*"', f'#define ESPAPI_TOKEN "{esp32}"', src)
    tok_changed = True
with open(secrets, "w", encoding="utf-8") as f:
    f.write(src)

print(f"wifi: ssid='{ssid}' encryption='{enc}' key_len={len(key)}")
print("esp32 token:", "updated" if tok_changed else "matches server")
c.close()

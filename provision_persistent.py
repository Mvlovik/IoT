import os, re, paramiko

HOST = "192.168.10.1"
PWD = os.environ["ROUTER_PASSWORD"]
ROOT = r"C:\espapi"

c = paramiko.SSHClient()
c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
c.connect(HOST, username="root", password=PWD, look_for_keys=False, allow_agent=False, timeout=15)

def run(cmd):
    _, out, err = c.exec_command(cmd, timeout=60)
    o = out.read().decode("utf-8", "replace")
    e = err.read().decode("utf-8", "replace")
    rc = out.channel.recv_exit_status()
    if rc != 0:
        raise RuntimeError(f"{cmd}: rc={rc} {e}")
    return o

names = {"admin": "rw", "phone": "rw", "phone1": "rw", "esp32": "rw"}
for name in names:
    run(f"/etc/espapi/bin/espapi-token del {name} 2>/dev/null || true")

tokens = {}
for name, role in names.items():
    out = run(f"/etc/espapi/bin/espapi-token add {name} {role} --persistent").strip().splitlines()
    tokens[name] = out[-1]
    assert len(tokens[name]) == 64

with open(os.path.join(ROOT, "tokens.local.txt"), "w", encoding="utf-8") as f:
    f.write("# espapi PERSISTENT keys - keep secret\n")
    f.write("# Enter once on a device and forget. Revoke a lost device with:\n")
    f.write("#   espapi-token del <name>   (or from the web UI)\n")
    f.write("# New key: espapi-token add <name> rw\n\n")
    for k, v in tokens.items():
        f.write(f"{k}: {v}\n")

secrets = os.path.join(ROOT, "esp32-config-client", "include", "secrets.h")
with open(secrets, encoding="utf-8") as f:
    src = f.read()
if "#define ESPAPI_TOKEN" in src:
    src = re.sub(r'#define ESPAPI_TOKEN "[^"]*"',
                 f'#define ESPAPI_TOKEN "{tokens["esp32"]}"', src)
else:
    src = re.sub(r'#define ESPAPI_ENROLL_TOKEN "[^"]*"',
                 f'#define ESPAPI_TOKEN "{tokens["esp32"]}"', src)
with open(secrets, "w", encoding="utf-8") as f:
    f.write(src)

print("persistent keys issued:", ", ".join(names))
print(run("/etc/espapi/bin/espapi-token list"))
print("saved locally; secrets.h updated with esp32 key")
c.close()

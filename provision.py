import os, re, paramiko

HOST = "192.168.10.1"
PWD = os.environ["ROUTER_PASSWORD"]
ROOT = r"C:\espapi"

c = paramiko.SSHClient()
c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
c.connect(HOST, username="root", password=PWD, look_for_keys=False, allow_agent=False, timeout=15)

def run(cmd):
    stdin, stdout, stderr = c.exec_command(cmd, timeout=60)
    out = stdout.read().decode("utf-8", "replace")
    err = stderr.read().decode("utf-8", "replace")
    rc = stdout.channel.recv_exit_status()
    if rc != 0:
        raise RuntimeError(f"{cmd}: rc={rc} {err}")
    return out

# remove old/test tokens
for name in ["test1", "test2", "testdev", "admin", "phone", "phone1", "esp32"]:
    run(f"/etc/espapi/bin/espapi-token del {name} 2>/dev/null || true")

roles = {
    "admin": "rw",
    "phone": "rw",
    "phone1": "rw",
    "esp32": "rw",
}
tokens = {}
for name, role in roles.items():
    out = run(f"/etc/espapi/bin/espapi-token add {name} {role} --once").strip().splitlines()
    tokens[name] = out[-1]
    assert len(tokens[name]) == 64

with open(os.path.join(ROOT, "tokens.local.txt"), "w", encoding="utf-8") as f:
    f.write("# espapi ONE-TIME codes - keep secret\n")
    f.write("# Each code works exactly once:\n")
    f.write("#   admin/phone/phone1 -> web login (consumed, then 12h session)\n")
    f.write("#   esp32             -> one-time enrollment code (firmware, consumed on first boot)\n")
    f.write("# Create new: ssh root@192.168.10.1 'espapi-token add <name> rw'\n\n")
    for k, v in tokens.items():
        f.write(f"{k}: {v}\n")

# update ESP32 enrollment code
secrets = os.path.join(ROOT, "esp32-config-client", "include", "secrets.h")
with open(secrets, encoding="utf-8") as f:
    src = f.read()
src = re.sub(r'#define ESPAPI_ENROLL_TOKEN "[^"]*"',
             f'#define ESPAPI_ENROLL_TOKEN "{tokens["esp32"]}"', src)
with open(secrets, "w", encoding="utf-8") as f:
    f.write(src)

print("tokens issued:", ", ".join(f"{k}/{roles[k]}/one-time" for k in roles))
print("saved to tokens.local.txt; secrets.h updated with esp32 enroll code")
print(run("/etc/espapi/bin/espapi-token list"))
c.close()

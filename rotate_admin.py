import os, re, paramiko

PWD = os.environ["ROUTER_PASSWORD"]
p = r"C:\espapi\tokens.local.txt"
c = paramiko.SSHClient()
c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
c.connect("192.168.10.1", username="root", password=PWD, look_for_keys=False, allow_agent=False, timeout=15)

def run(cmd):
    _, out, err = c.exec_command(cmd, timeout=60)
    o = out.read().decode(); e = err.read().decode()
    if out.channel.recv_exit_status() != 0:
        raise RuntimeError(e)
    return o

run("/etc/espapi/bin/espapi-token del admin 2>/dev/null || true")
code = run("/etc/espapi/bin/espapi-token add admin rw --once").strip().splitlines()[-1]
assert len(code) == 64
with open(p, encoding="utf-8") as f:
    src = f.read()
src = re.sub(r"^admin: .*$", f"admin: {code}", src, flags=re.M)
with open(p, "w", encoding="utf-8") as f:
    f.write(src)
print(run("/etc/espapi/bin/espapi-token list"))
c.close()
print("admin code rotated (saved locally, not shown)")

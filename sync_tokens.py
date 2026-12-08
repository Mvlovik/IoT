import os, paramiko

PWD = os.environ["ROUTER_PASSWORD"]
p = r"C:\espapi\tokens.local.txt"
c = paramiko.SSHClient()
c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
c.connect("192.168.10.1", username="root", password=PWD, look_for_keys=False, allow_agent=False, timeout=15)

def run(cmd):
    _, out, err = c.exec_command(cmd, timeout=30)
    o = out.read().decode(); e = err.read().decode()
    if out.channel.recv_exit_status() != 0:
        raise RuntimeError(e)
    return o

names = []
for line in run("/etc/espapi/bin/espapi-token list").splitlines()[1:]:
    parts = line.split()
    if parts:
        names.append((parts[0], parts[1], parts[3] if len(parts) > 3 else ""))

with open(p, "w", encoding="utf-8") as f:
    f.write("# espapi PERSISTENT keys - keep secret\n")
    f.write("# perms: config_read,config_write,light,tokens\n\n")
    for name, role, perms in names:
        secret = run(f"/etc/espapi/bin/espapi-token show {name}").strip().splitlines()[-1]
        f.write(f"{name}: {secret}\n")
        f.write(f"  role={role} perms={perms}\n")

print("synced:", ", ".join(n for n, _, _ in names))
c.close()

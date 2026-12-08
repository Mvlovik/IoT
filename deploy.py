import os, sys, io, tarfile, subprocess, shutil, paramiko

HOST = os.environ.get("ROUTER_HOST", "192.168.10.1")
USER = os.environ.get("ROUTER_USER", "root")
PWD  = os.environ["ROUTER_PASSWORD"]
ROOT = r"C:\espapi"

c = paramiko.SSHClient()
c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
c.connect(HOST, username=USER, password=PWD, look_for_keys=False, allow_agent=False,
          timeout=15, banner_timeout=20, auth_timeout=20)

def run(cmd, timeout=180, check=True, stdin_data=None):
    stdin, stdout, stderr = c.exec_command(cmd, timeout=timeout)
    if stdin_data is not None:
        stdin.write(stdin_data)
        stdin.flush()
        stdin.channel.shutdown_write()
    out = stdout.read().decode("utf-8", "replace")
    err = stderr.read().decode("utf-8", "replace")
    rc = stdout.channel.recv_exit_status()
    sys.stdout.write(out)
    if err.strip():
        sys.stderr.write(err)
    if check and rc != 0:
        raise SystemExit(f"remote command failed rc={rc}: {cmd}")
    return out

WEB = os.path.join(ROOT, "web")
DIST = os.path.join(WEB, "dist")

npm = shutil.which("npm") or ("npm.cmd" if os.name == "nt" else "npm")


def npm_run(*args):
    cmd = ["cmd", "/c", npm, *args] if os.name == "nt" else [npm, *args]
    subprocess.run(cmd, cwd=WEB, check=True)


print("building web frontend...")
if not os.path.isdir(os.path.join(WEB, "node_modules")):
    npm_run("ci")
npm_run("run", "build")

FILES = [
    (os.path.join(ROOT, "build", "espapi"),                      "usr/sbin/espapi",                 0o755),
    (os.path.join(ROOT, "router", "etc", "init.d", "espapi"),    "etc/init.d/espapi",               0o755),
    (os.path.join(ROOT, "router", "bin", "espapi-token"),        "etc/espapi/bin/espapi-token",     0o755),
    (os.path.join(ROOT, "router", "bin", "espapi-cert"),         "etc/espapi/bin/espapi-cert",      0o755),
    (os.path.join(ROOT, "router", "bin", "espapi-wifi"),         "usr/sbin/espapi-wifi",            0o755),
    (os.path.join(ROOT, "router", "bin", "espapi-wifi-loop"),    "usr/sbin/espapi-wifi-loop",       0o755),
    (os.path.join(ROOT, "router", "etc", "init.d", "espapi-wifi"), "etc/init.d/espapi-wifi",        0o755),
    (os.path.join(ROOT, "router", "luci", "usr", "libexec", "rpcd", "espapi"),
     "usr/libexec/rpcd/espapi", 0o755),
    (os.path.join(ROOT, "router", "luci", "usr", "share", "luci", "menu.d", "luci-app-espapi.json"),
     "usr/share/luci/menu.d/luci-app-espapi.json", 0o644),
    (os.path.join(ROOT, "router", "luci", "usr", "share", "rpcd", "acl.d", "luci-app-espapi.json"),
     "usr/share/rpcd/acl.d/luci-app-espapi.json", 0o644),
    (os.path.join(ROOT, "router", "luci", "www", "luci-static", "resources", "view", "espapi", "settings.js"),
     "www/luci-static/resources/view/espapi/settings.js", 0o644),
    (os.path.join(ROOT, "router", "bin", "apply.sh"),            "tmp/apply-espapi.sh",             0o755),
    (os.path.join(ROOT, "router", "etc", "config", "acme"),      "etc/config/acme",                 0o644),
    (os.path.join(ROOT, "router", "etc", "hotplug.d", "acme", "10-espapi"),
     "etc/hotplug.d/acme/10-espapi", 0o755),
    (os.path.join(ROOT, "router", "etc", "hotplug.d", "iface", "99-passwall2-wan"),
     "etc/hotplug.d/iface/99-passwall2-wan", 0o755),
]

# React build output -> /etc/espapi/www
for dirpath, _, names in os.walk(DIST):
    for name in names:
        local = os.path.join(dirpath, name)
        rel = os.path.relpath(local, DIST).replace("\\", "/")
        FILES.append((local, "etc/espapi/www/" + rel, 0o644))

buf = io.BytesIO()
with tarfile.open(fileobj=buf, mode="w:gz") as tf:
    for local, remote, mode in FILES:
        ti = tf.gettarinfo(local, arcname=remote)
        ti.mode = mode
        ti.uid = ti.gid = 0
        ti.uname = ti.gname = "root"
        with open(local, "rb") as f:
            tf.addfile(ti, f)
data = buf.getvalue()
print(f"uploading {len(data)/1024/1024:.2f} MiB tar.gz")

run("mkdir -p /etc/espapi/www /etc/espapi/bin /etc/espapi/tls /usr/sbin")
run("rm -rf /etc/espapi/www/assets")
run("tar xzf - -C /", timeout=300, stdin_data=data)

run("sh /tmp/apply-espapi.sh")

run("/etc/espapi/bin/espapi-token list")

ca = run("cat /etc/espapi/tls/ca.pem")
with open(os.path.join(ROOT, "espapi-ca.pem"), "w", encoding="utf-8") as f:
    f.write(ca)
hdr = os.path.join(ROOT, "esp32-config-client", "include", "espapi_ca.h")
with open(hdr, "w", encoding="utf-8") as f:
    f.write('static const char ESPAPI_CA[] = R"EOF(\n')
    f.write(ca.strip())
    f.write('\n)EOF";\n')
print("wrote", hdr)

print("--- status ---")
run("netstat -lntp | grep 8443; /etc/init.d/espapi status 2>&1 | head -3", check=False)
print("--- cert ---")
run("/etc/espapi/bin/espapi-cert info", check=False)

c.close()

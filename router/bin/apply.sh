#!/bin/sh
# apply.sh - install/refresh espapi pieces on OpenWrt (run as root on router)
# The daemon runs as nobody:nogroup; secrets stay root-owned/group-readable.
set -e

BASE=/etc/espapi
DATA=$BASE/data
[ -d "$BASE" ] || { echo "error: $BASE missing (upload files first)"; exit 1; }

mkdir -p "$DATA" "$BASE/www" "$BASE/bin" "$BASE/tls"

chown root:root "$BASE"
chmod 755 "$BASE"
chown nobody:nogroup "$DATA"
chmod 700 "$DATA"

# migrate old config location -> data/
if [ -s "$BASE/config.json" ] && [ ! -s "$DATA/config.json" ]; then
	mv "$BASE/config.json" "$DATA/config.json"
fi
if [ -s "$BASE/config.json.bak" ] && [ ! -s "$DATA/config.json.bak" ]; then
	mv "$BASE/config.json.bak" "$DATA/config.json.bak"
fi

# default config
if [ ! -s "$DATA/config.json" ]; then
	cat > "$DATA/config.json" <<'EOF'
{
  "device": "esp32-c5",
  "version": 2,
  "speaker": {
    "enabled": true,
    "freq_hz": 2000,
    "beep_ms": 150,
    "period_ms": 5000,
    "volume_pct": 100,
    "fade_in_ms": 20,
    "fade_out_ms": 20
  }
}
EOF
fi
chown nobody:nogroup "$DATA" 2>/dev/null || true
chown nobody:nogroup "$DATA"/* 2>/dev/null || true
chmod 600 "$DATA"/* 2>/dev/null || true

# scripts (root-owned, root-executable only)
chmod 755 "$BASE/bin" "$BASE/tls" "$BASE/www"
chown root:root "$BASE/bin"/* 2>/dev/null || true
chmod 755 "$BASE/bin"/* 2>/dev/null || true

# tokens: daemon-owned (it consumes one-time codes and issues device tokens)
if [ -s "$BASE/tokens" ] && [ ! -s "$DATA/tokens" ]; then
	mv "$BASE/tokens" "$DATA/tokens"
fi
[ -f "$DATA/tokens" ] || : > "$DATA/tokens"
chown nobody:nogroup "$DATA/tokens"
chmod 600 "$DATA/tokens"

# TLS (CA + server cert) if missing or not signed by our CA
if [ ! -s "$BASE/tls/ca.pem" ] || ! openssl verify -CAfile "$BASE/tls/ca.pem" "$BASE/tls/cert.pem" >/dev/null 2>&1; then
	"$BASE/bin/espapi-cert" set "espapi.lan,espapi.local,192.168.10.1,203.0.113.10"
fi

chown root:root "$BASE/tls/ca.key" 2>/dev/null || true
chmod 600 "$BASE/tls/ca.key" 2>/dev/null || true
chown root:nogroup "$BASE/tls/cert.pem" "$BASE/tls/cert.der" "$BASE/tls/key.pem" "$BASE/tls/key.der" 2>/dev/null || true
chmod 640 "$BASE/tls/cert.pem" "$BASE/tls/cert.der" "$BASE/tls/key.pem" "$BASE/tls/key.der" 2>/dev/null || true
chmod 644 "$BASE/tls/ca.pem" 2>/dev/null || true

# web UI (public, read-only for nobody)
chown -R root:root "$BASE/www" 2>/dev/null || true
find "$BASE/www" -type d -exec chmod 755 {} + 2>/dev/null || true
find "$BASE/www" -type f -exec chmod 644 {} + 2>/dev/null || true

# firewall: port forwards + input accept for 8443
find_fw() { # type name
	for s in $(uci show firewall 2>/dev/null | sed -n "s/^firewall\.\([^.=]*\)=$1$/\1/p"); do
		[ "$(uci -q get "firewall.$s.name")" = "$2" ] && { echo "$s"; return 0; }
	done
	return 1
}

ensure_redirect() { # name src_dport dest_port
	_sec=$(find_fw redirect "$1") || {
		uci add firewall redirect >/dev/null
		_sec=$(uci show firewall | sed -n 's/^firewall\.\([^.=]*\)=redirect$/\1/p' | tail -n 1)
		echo "firewall: added redirect $1 ($2 -> $3)"
	}
	uci set "firewall.$_sec.name=$1"
	uci set "firewall.$_sec.src=wan"
	uci set "firewall.$_sec.proto=tcp"
	uci set "firewall.$_sec.src_dport=$2"
	uci set "firewall.$_sec.dest=lan"
	uci set "firewall.$_sec.dest_ip=192.168.10.1"
	uci set "firewall.$_sec.dest_port=$3"
	uci set "firewall.$_sec.target=DNAT"
	uci set "firewall.$_sec.family=ipv4"
	FW_CHANGED=1
}

FW_CHANGED=0
if ! find_fw rule espapi-https >/dev/null; then
	uci add firewall rule >/dev/null
	_sec=$(uci show firewall | sed -n 's/^firewall\.\([^.=]*\)=rule$/\1/p' | tail -n 1)
	uci set "firewall.$_sec.name=espapi-https"
	uci set "firewall.$_sec.src=wan"
	uci set "firewall.$_sec.proto=tcp"
	uci set "firewall.$_sec.dest_port=8443"
	uci set "firewall.$_sec.target=ACCEPT"
	uci set "firewall.$_sec.family=any"
	uci set "firewall.$_sec.limit=60/sec"
	uci set "firewall.$_sec.limit_burst=20"
	FW_CHANGED=1
	echo "firewall: added espapi-https (8443/tcp from wan)"
fi

# WAN 443 -> espapi LE listener; WAN 8443 -> espapi local-CA listener.
# The enabled state of these two is controlled by the LuCI internet toggle.
ensure_redirect espapi-web 443 8444
ensure_redirect espapi-https 8443 8443
# HTTP-01 for certificate renewal is not part of the internet toggle and must
# stay enabled, otherwise the Let's Encrypt certificate cannot be renewed.
ensure_redirect acme-http 80 8088
_sec=$(find_fw redirect acme-http) && uci set "firewall.$_sec.enabled=1"

if [ "$FW_CHANGED" = 1 ]; then
	uci commit firewall
	/etc/init.d/firewall reload >/dev/null 2>&1 || true
fi

# service
chmod 755 /etc/init.d/espapi
/etc/init.d/espapi enable
/etc/init.d/espapi restart

# root helper for Wi-Fi station cache
chmod 755 /usr/sbin/espapi-wifi /usr/sbin/espapi-wifi-loop /etc/init.d/espapi-wifi 2>/dev/null || true
/etc/init.d/espapi-wifi enable 2>/dev/null || true
/etc/init.d/espapi-wifi restart 2>/dev/null || true
sleep 1

# LuCI app: menu, ACL, JS view, rpcd backend
chmod 755 /usr/libexec/rpcd/espapi 2>/dev/null || true
chmod 644 /usr/share/luci/menu.d/luci-app-espapi.json \
          /usr/share/rpcd/acl.d/luci-app-espapi.json \
          /www/luci-static/resources/view/espapi/settings.js 2>/dev/null || true
rm -f /tmp/luci-indexcache* 2>/dev/null || true
rm -rf /tmp/luci-modulecache 2>/dev/null || true
[ -x /etc/init.d/rpcd ] && /etc/init.d/rpcd reload >/dev/null 2>&1 || true
sleep 1
sleep 2
echo "--- service ---"
/etc/init.d/espapi status 2>/dev/null || true
echo "--- process ---"
ps w | grep '/usr/sbin/espapi' | grep -v grep || echo "NOT RUNNING"
echo "--- listening ---"
netstat -lntp 2>/dev/null | grep 8443 || echo "NOT LISTENING"

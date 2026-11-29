#!/bin/sh
# Join a WiFi network. Usage:
#   sh /usr/local/bin/join-wifi            (prompts for the PSK)
#   sh /usr/local/bin/join-wifi SSID PSK
# POSIX sh, so it works when the login shell is fish.

SSID="${1:-Gaurish5G}"

if [ -n "$2" ]; then
	PSK="$2"
else
	printf 'PSK for %s: ' "$SSID"
	stty -echo 2>/dev/null
	read -r PSK
	stty echo 2>/dev/null
	echo
fi

[ -n "$PSK" ] || { echo "no PSK given"; exit 1; }

pkill -f wpa_supplicant 2>/dev/null
sleep 1

{
	printf 'ctrl_interface=/var/run/wpa_supplicant\n'
	printf 'update_config=1\n'
	printf 'network={\n'
	printf '\tssid="%s"\n' "$SSID"
	printf '\tpsk="%s"\n' "$PSK"
	printf '}\n'
} > /etc/wpa_supplicant/wpa_supplicant.conf
chmod 600 /etc/wpa_supplicant/wpa_supplicant.conf

mkdir -p /var/run/wpa_supplicant
ip link set wlan0 up
/usr/sbin/wpa_supplicant -i wlan0 -c /etc/wpa_supplicant/wpa_supplicant.conf > /tmp/wpa.log 2>&1 &
sleep 10

echo "=== state"
wpa_cli -i wlan0 status 2>/dev/null | grep -E 'wpa_state|ssid|freq'
echo "=== dhcp"
udhcpc -i wlan0 -b -q 2>&1 | tail -2
ip -4 addr show wlan0 2>/dev/null | grep inet
echo "=== last log lines"
tail -5 /tmp/wpa.log

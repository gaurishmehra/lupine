#!/bin/sh
# Host side for the USB link. Run as root after every laptop reboot or replug:
#
#   doas sh hostup.sh
#
# Assigns 172.16.42.2/24 to the phone's USB NIC, keeps NetworkManager from
# flushing it, and sets up NAT so the phone gets internet through this machine.
#
# WAN is the interface that has internet. Override if it is not wlo1:
#   WAN=eth0 doas sh hostup.sh

WAN="${WAN:-wlo1}"
IF=$(ls /sys/class/net | grep '^enp0s20f0u' | head -1)
[ -n "$IF" ] || { echo "no USB NIC (enp0s20f0u*) found, is the phone plugged in?"; exit 1; }

# NetworkManager kept dropping the manual address
mkdir -p /etc/NetworkManager/conf.d
printf '[keyfile]\nunmanaged-devices=interface-name:enp0s20f0u*\n' \
	> /etc/NetworkManager/conf.d/99-usb-phone.conf
nmcli device set "$IF" managed no 2>/dev/null || true

ip link set "$IF" up
ip addr replace 172.16.42.2/24 dev "$IF"

sysctl -q -w net.ipv4.ip_forward=1

if ! nft list table ip pmosnat >/dev/null 2>&1; then
	nft add table ip pmosnat
	nft 'add chain ip pmosnat post { type nat hook postrouting priority srcnat; }'
	nft add rule ip pmosnat post ip saddr 172.16.42.0/24 oifname "$WAN" masquerade
	echo "nat: created on $WAN"
fi

echo "host ready: $IF $(ip -4 -o addr show "$IF" | awk '{print $4}')"

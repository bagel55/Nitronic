# Fake system services for the automation check (nix/tests/automation.nix), on the bus in
# DBUS_SYSTEM_BUS_ADDRESS: NetworkManager with a connected wired device and a Wi-Fi device
# joined to one access point (with a second in range), and UPower with a discharging
# battery, so the shell builds its network and power items at startup and disposes them
# at shutdown. Prints "ready" once everything is in place, then serves until killed.
import signal
import sys

import dbus
import dbusmock
from dbusmock.templates.networkmanager import DeviceState

ACTIVATED = DeviceState.ACTIVATED
INFRA, WPA_PSK = 2, 0x100  # NM80211Mode infrastructure, NM_802_11_AP_SEC_KEY_MGMT_PSK

bus = dbusmock.DBusTestCase.get_dbus(system_bus=True)
servers = []


def spawn(template):
    server, obj = dbusmock.DBusTestCase.spawn_server_template(template, {}, stdout=sys.stderr)
    servers.append(server)
    return dbus.Interface(obj, dbusmock.MOCK_IFACE)


nm = spawn("networkmanager")
nm.AddEthernetDevice("mock_Ethernet1", "eth0", ACTIVATED)
wifi = nm.AddWiFiDevice("mock_WiFi1", "wlan0", ACTIVATED)
ap = nm.AddAccessPoint(wifi, "Mock_AP1", "Nitronic Home", "00:23:F8:7E:12:BB", INFRA, 2425, 5400, 82, WPA_PSK)
nm.AddAccessPoint(wifi, "Mock_AP2", "Cafe", "00:23:F8:7E:12:BC", INFRA, 5180, 5400, 40, 0)
conn = nm.AddWiFiConnection(wifi, "Mock_Con1", "Nitronic Home", "wpa-psk")
nm.AddActiveConnection([wifi], conn, ap, "Mock_Active1", ACTIVATED)

upower = spawn("upower")
upower.AddDischargingBattery("mock_BAT", "Mock Battery", 64.0, 3 * 3600)
# type battery, state discharging, percentage, energy, full, rate, to empty, to full, present, icon, warning none
upower.SetupDisplayDevice(2, 2, 64.0, 32.0, 50.0, 10.0, 3 * 3600, 0, True, "battery-good-symbolic", 1)

print("ready", flush=True)


def stop(*_):
    for server in servers:
        server.terminate()
    sys.exit(0)


signal.signal(signal.SIGTERM, stop)
signal.pause()

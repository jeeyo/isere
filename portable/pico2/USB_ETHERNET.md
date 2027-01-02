# Ethernet over USB on Pico 2

The Pico 2's own USB port presents a **CDC-NCM Ethernet adapter** called **isere Pico 2 Ethernet**. TinyUSB carries Ethernet frames in USB transfer blocks and hands each received frame to lwIP. When the host enables the NCM data interface, lwIP starts an IPv4 DHCP client. The lease supplies the Pico's address, gateway, and DNS. isère serves HTTP on port 8080 and uses the same interface for outbound `fetch()` and TCP sockets.

```mermaid
flowchart LR
    Pico["Pico 2<br/>lwIP and isère"] <-->|USB CDC-NCM| USB["Host USB Ethernet"]
    USB <--> Bridge["Host Ethernet bridge"]
    Bridge <-->|Wired Ethernet| LAN["LAN switch or router<br/>Existing DHCP server"]
```

The bridge forwards Ethernet frames, including DHCP broadcasts. The Pico and the host bridge have their own MAC addresses and can each get a separate LAN lease. The Pico derives its device MAC and the host-facing adapter MAC from its flash ID. Connect the Picoprobe separately over USB if you also want SWD or UART logging.

## Bridge on macOS

Use a **wired Ethernet uplink** from the Mac or its dock to the LAN. macOS supports this bridge with wired Ethernet. If Wi-Fi is your only uplink, [Internet Sharing](https://support.apple.com/guide/mac-help/share-internet-connection-mac-network-users-mchlp1540/mac) can supply the Pico a lease on a separate subnet for Mac-to-Pico and outbound tests. [Apple's bridge setup guide](https://support.apple.com/en-om/guide/mac-help/mh43557/mac)

1. Connect the Pico's USB port to the Mac with a data cable. Connect the Mac's Ethernet adapter to the LAN.
2. In **System Settings → Network**, open the **…** menu and choose **Manage Virtual Interfaces**. Click **+ → New Bridge**.
3. Select **isere Pico 2 Ethernet** and the wired LAN adapter. Create the bridge, then open its **Details → TCP/IP** and set **Configure IPv4** to **Using DHCP**.
4. Find the Pico's lease in the router's DHCP table, usually under `isere-pico2`. In a `-DDEBUG=ON` build, look for `isere: ip <address>` in the UART record body. The address listed for the bridge in Network settings belongs to the Mac. A `169.254.x.x` self-assigned address on the Mac's USB interface before bridging tells you the Mac didn't get a lease on that link.

For example, on the test Mac, `bridge1` contained `en7` (wired LAN) and `en8` (Pico USB Ethernet). The Mac's bridge was `192.0.2.49` and the Pico was `192.0.2.50`. Use the names and lease on your own machine.

```sh
networksetup -listallhardwareports
ioreg -p IOUSB -w0 | grep -i 'isere Pico 2 Ethernet'
ifconfig bridge1
arp -an
```

## Bridge on Linux

The host uses the `cdc_ncm` driver. Add the Pico's USB Ethernet interface and a wired uplink to the same bridge, and put the host's IP configuration on the bridge.

For example, on a NetworkManager test host, use a dedicated wired NIC or work from the local console because moving a live uplink changes the host's network connection. Find the two names with `nmcli device status` and confirm the USB device's driver with `ethtool -i <usb-ifname>`. Substitute the actual names below.

```sh
WIRED=enp2s0
USB=enx020000000000
sudo nmcli con add type bridge ifname br-isere con-name isere-bridge ipv4.method auto ipv6.method disabled
sudo nmcli con add type ethernet ifname "$WIRED" con-name isere-uplink master isere-bridge
sudo nmcli con add type ethernet ifname "$USB" con-name isere-usb master isere-bridge
sudo nmcli con up isere-uplink
sudo nmcli con up isere-usb
bridge link show
```

## Verify DHCP and HTTP

To watch a fresh DHCP exchange while reconnecting USB, run `sudo tcpdump -eni en8 'udp port 67 or 68'` on macOS. Use your Pico USB interface name in place of `en8`, or use the bridge interface `br-isere` on Linux. Look for the DHCP acknowledgment from the LAN server.

Use the Pico's current lease. These requests can run from the USB host or from another machine on the same wired LAN.

```sh
PICO_IP=192.0.2.50
curl -fsS "http://$PICO_IP:8080/__version"
curl -fsS "http://$PICO_IP:8080/__metrics"
```

To test the other direction, use a firmware build that overlays `tests/e2e/app` with `'-DISERE_APP_DIRS=examples/jwks/app;tests/e2e/app'`. On a reachable LAN machine, start a temporary HTTP server from a directory containing only test files.

```sh
python3 -m http.server 8000
```

Set `LAN_HOST_IP` below to that machine's address. The response from the Pico should contain the server's status and body.

```sh
LAN_HOST_IP=192.0.2.49
curl -fsS --get \
  --data-urlencode "url=http://$LAN_HOST_IP:8000/" \
  "http://$PICO_IP:8080/__test/fetch"
```

### After an SWD reset

We saw a warm OpenOCD reset leave macOS showing the old NCM interface while the Pico rebooted and logged `waiting for USB Ethernet`. At that point the firmware is still waiting for the host to enable NCM, so DHCP has yet to start. Unplug and reconnect the **Pico's USB data cable** to force enumeration, then look up its lease again. A targeted host-side USB reset of the Pico also restored HTTP on the existing bridge in our test. The firmware now stays off the USB bus for half a second at each boot, so that the host notices the device was gone and enumerates it again. This still has to be confirmed on hardware. If HTTP doesn't come back, replug the cable.

For flashing, serial logging, and the rest of the hardware checklist, see the [Pico 2 board guide](AGENTS.md).

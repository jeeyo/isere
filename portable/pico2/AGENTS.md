# Raspberry Pi Pico 2

The RP2350 port runs JerryScript, upstream FreeRTOS on Arm core 0, and lwIP over TinyUSB CDC-NCM on the Pico's USB device port. The Pico runs its own IPv4 DHCP client and gets its address, subnet, gateway and DNS from the attached network. It can receive HTTP connections on port 8080 and initiate connections with `fetch()` and `isere:sockets`. The firmware builds in CI. A Pico 2 on a wired macOS bridge has passed LAN DHCP, inbound and outbound HTTP, USB reconnect and HTTP during an SWD attach. The Linux and Windows host setups still need hardware validation.

## Build

Use CMake, Python 3 and Arm GNU Toolchain 14.2.Rel1 (`arm-none-eabi-gcc`). The [vendored SDK and TinyUSB files](sdk/README.md) are included in isère source checkouts and the npm package.

```sh
# From an isère source checkout. An npm app already has these libraries.
git submodule update --init 3rdparty/FreeRTOS 3rdparty/jerryscript 3rdparty/lwip 3rdparty/mbedtls

cmake -S . -B build-pico2 -DISERE_BOARD=pico2
cmake --build build-pico2 -j
```

Put the compiler on `PATH` or set `-DARM_TOOLCHAIN_PATH=/path/to/toolchain/bin`. Builds produce `isere.elf` and `isere.bin` (or the app's target name). SWD builds work without picotool. With [picotool](https://github.com/raspberrypi/picotool) 2.1.1 or later installed, set `-DPICO_NO_PICOTOOL=OFF` to enable UF2 output.

## Flash and read the log

Use an OpenOCD build with RP2350 support. Connect the CMSIS-DAP Picoprobe or Raspberry Pi Debug Probe to SWDIO, SWCLK and GND. For UART logging, connect the probe RX to GP0 (UART0 TX) and GND. Use the Pico 2's own USB connector for the network link and power.

```sh
openocd -f interface/cmsis-dap.cfg -f target/rp2350.cfg \
  -c 'adapter speed 5000' \
  -c 'program build-pico2/isere.elf verify reset exit'
```

The UART runs at 115200 8N1. Look for `isere: USB Ethernet ready, waiting for DHCP`, then `isere: ip <address>`. The first boot waits up to ten seconds for SNTP before serving. For a lab with a local time server, build with `-DISERE_BOARD_ENV=ISERE_NTP_SERVER=<hostname-or-ip>`. For SWD debugging, run OpenOCD with the same interface and target options, then use `arm-none-eabi-gdb build-pico2/isere.elf` and `target extended-remote localhost:3333`.

## Attach to an existing LAN

Use a Linux USB host with the `cdc_ncm` driver and a wired uplink on the desired LAN. Put the Pico's CDC-NCM interface and the wired uplink in the same Linux bridge. This forwards Ethernet frames and DHCP broadcasts, so the Pico uses the LAN's existing DHCP server. Keep any host IP configuration on the bridge. Each Pico derives a separate device MAC and host-facing adapter MAC from its flash ID.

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

A standard Wi-Fi station uplink generally cannot bridge a second MAC onto the access point. Use a wired uplink for the existing LAN lease. Host sharing or NAT can supply connectivity on a separate subnet where direct bridging is unavailable.

## Hardware acceptance

1. Check USB enumeration with `lsusb -t` and verify both bridge ports are forwarding. Capture `udp port 67 or 68` with `tcpdump -eni br-isere` and confirm the lease came from the LAN DHCP server. Compare the UART address with the lease table.
2. From another LAN machine, run `curl -fsS http://<pico-ip>:8080/__version` and `curl -fsS http://<pico-ip>:8080/__metrics`.
3. In an isère checkout, build with `'-DISERE_APP_DIRS=examples/jwks/app;tests/e2e/app'` for outbound smoke tests. Request `/__test/fetch` with `curl -fsS --get --data-urlencode 'url=http://<lan-hostname>:8000/' http://<pico-ip>:8080/__test/fetch`. Serve a known response on a separate LAN machine and check that the Pico returns its status and body. Repeat via a server beyond the LAN gateway to exercise default routing and DNS. For HTTPS, use an app with the server's trust root embedded via `CA_FILE`.
4. Keep the board powered, disconnect and reconnect the USB data link, then check the lease and repeat both traffic directions. Also test powering up without a USB link and attaching it after boot.
5. On Windows 11, verify that Device Manager loads `UsbNcm.sys` and that the USB adapter has no device error. On a Windows host bridged to the test LAN, repeat the DHCP and HTTP checks.

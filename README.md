# HSP - RF Repeater

RADIO_RECEIVER_PIN = 18


## Wi-Fi networks

Copy `wifi_networks.example.h` to `wifi_networks.h` and list your networks in priority order.
On boot, and every time the connection is lost, they are tried from first to last until one connects.
The repeater stays on that network until its connection is lost, even if a higher-priority one comes back.

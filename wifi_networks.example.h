#pragma once

// Copy this file to wifi_networks.h (git-ignored) and fill in your networks.
// Order is priority: the first network is always tried first, then the next ones.
// All networks must be 2.4 GHz with WPA2, and able to reach the TCP server.

struct WifiNetwork {
    const char *ssid;
    const char *password;
};

static const WifiNetwork WIFI_NETWORKS[] = {
    {"first-choice", "password1"},
    {"second-choice", "password2"},
};

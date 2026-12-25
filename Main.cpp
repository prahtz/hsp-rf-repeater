/**
 * Copyright (c) 2020 Raspberry Pi (Trading) Ltd.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <stdio.h>
#include <iostream>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/watchdog.h"
#include "rc-switch-pico/radio-switch.h"
#include "TCPComm.cpp"
#include "wifi_networks.h"


using namespace std;

const uint32_t WIFI_CONNECT_TIMEOUT_MS = 20000; // per network
const uint32_t WIFI_REBOOT_AFTER_MS = 5 * 60 * 1000; // reboot if Wi-Fi can't be recovered
const uint32_t LINK_CHECK_INTERVAL_US = 1000 * 1000;
const int MAX_SEND_FAILURES = 3; // consecutive failures before forcing a Wi-Fi reconnection


void receive() {
    const uint RADIO_RECEIVER_PIN = 18;
    gpio_init(RADIO_RECEIVER_PIN);
    
    RCSwitch rcSwitch;
    rcSwitch.enableReceive(RADIO_RECEIVER_PIN);
    gpio_disable_pulls(RADIO_RECEIVER_PIN);
    while (true) {
        if (rcSwitch.available()) {
            unsigned int code = rcSwitch.getReceivedValue();
            std::cout << "VALUE RECEIVED: " << code << std::endl;
            rcSwitch.resetAvailable();
            multicore_fifo_push_blocking(code);
            
        }
        sleep_ms(10);
    }
}

// Must only succeed once: the driver can't be initialized twice
void wifiInit() {
    while (cyw43_arch_init()) {
        printf("Wifi Initialization Failed\n");
        sleep_ms(1000);
    }
    cyw43_arch_enable_sta_mode();
}

bool wifiIsUp() {
    return cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA) == CYW43_LINK_UP;
}

// Keeps retrying for WIFI_CONNECT_TIMEOUT_MS: with a weak signal a join can fail
// within a few seconds and still succeed on the next attempt.
bool tryNetwork(const WifiNetwork &network) {
    absolute_time_t deadline = make_timeout_time_ms(WIFI_CONNECT_TIMEOUT_MS);
    while (!time_reached(deadline)) {
        printf("Connecting to Wi-Fi %s...\n", network.ssid);
        cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA); // drop any stale association
        sleep_ms(1000);
        int err = cyw43_arch_wifi_connect_timeout_ms(network.ssid, network.password, CYW43_AUTH_WPA2_AES_PSK, WIFI_CONNECT_TIMEOUT_MS);
        if (err == 0) {
            printf("Connected to %s\n", network.ssid);
            return true;
        }
        printf("Connection Failed %d\n", err);
    }
    return false;
}

// The driver never rejoins the network by itself after losing the link.
// Tries the networks in WIFI_NETWORKS order, always starting from the first one.
// Returns once connected, or reboots the board if that takes too long.
void wifiConnect() {
    absolute_time_t rebootTime = make_timeout_time_ms(WIFI_REBOOT_AFTER_MS);
    while (true) {
        for (const WifiNetwork &network : WIFI_NETWORKS) {
            if (tryNetwork(network)) {
                return;
            }
        }
        if (time_reached(rebootTime)) {
            printf("Wi-Fi not recovered, rebooting\n");
            watchdog_reboot(0, 0, 100);
            while (true) {
                tight_loop_contents();
            }
        }
    }
}

bool sendCode(unsigned int code) {
    TCPComm tcp;
    return tcp.open() && tcp.sendMessage(to_string(code) + "//code//eom");
}

int main() {
    stdio_init_all();
    wifiInit();
    wifiConnect();
    multicore_launch_core1(receive);
    int sendFailures = 0;
    while (true) {
        if (!wifiIsUp()) {
            printf("Wi-Fi link lost\n");
            wifiConnect();
            sendFailures = 0;
        }
        uint32_t code;
        if (!multicore_fifo_pop_timeout_us(LINK_CHECK_INTERVAL_US, &code)) {
            continue; // nothing received, check the link again
        }
        cout << code << endl;
        if (sendCode(code)) {
            sendFailures = 0;
        } else if (++sendFailures >= MAX_SEND_FAILURES) {
            // The link can look up while no traffic goes through
            printf("Too many send failures, reconnecting Wi-Fi\n");
            wifiConnect();
            sendFailures = 0;
        }
    }
}

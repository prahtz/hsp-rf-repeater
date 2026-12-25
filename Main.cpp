/**
 * Copyright (c) 2020 Raspberry Pi (Trading) Ltd.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <stdio.h>
#include <iostream>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/util/queue.h"
#include "hardware/watchdog.h"
#include "rc-switch-pico/radio-switch.h"
#include "TCPComm.cpp"
#include "wifi_networks.h"


using namespace std;

const uint32_t WIFI_CONNECT_TIMEOUT_MS = 20000; // per network
const uint32_t WIFI_REBOOT_AFTER_MS = 5 * 60 * 1000; // reboot if Wi-Fi can't be recovered
const int MAX_SEND_FAILURES = 3; // consecutive failures before forcing a Wi-Fi reconnection
const uint32_t SEND_RETRY_DELAY_MS = 1000;
const int64_t CODE_MAX_AGE_US = 2 * 60 * 1000 * 1000; // older codes are dropped instead of sent late
const uint CODE_QUEUE_SIZE = 64; // sensors send about 9 copies of a code each time

struct ReceivedCode {
    unsigned int code;
    absolute_time_t time;
};

queue_t codeQueue; // filled by core 1, emptied by core 0


void receive() {
    const uint RADIO_RECEIVER_PIN = 18;
    gpio_init(RADIO_RECEIVER_PIN);
    
    RCSwitch rcSwitch;
    rcSwitch.enableReceive(RADIO_RECEIVER_PIN);
    gpio_disable_pulls(RADIO_RECEIVER_PIN);
    while (true) {
        if (rcSwitch.available()) {
            ReceivedCode received = {(unsigned int)rcSwitch.getReceivedValue(), get_absolute_time()};
            rcSwitch.resetAvailable();
            printf("VALUE RECEIVED: %u\n", received.code);
            if (!queue_try_add(&codeQueue, &received)) {
                printf("Queue full, code dropped: %u\n", received.code);
            }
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
    queue_init(&codeQueue, sizeof(ReceivedCode), CODE_QUEUE_SIZE);
    multicore_launch_core1(receive); // codes received while connecting wait in the queue
    wifiInit();
    wifiConnect();
    int sendFailures = 0;
    bool pending = false; // current is still to be confirmed by the server
    ReceivedCode current;
    while (true) {
        if (!wifiIsUp()) {
            printf("Wi-Fi link lost\n");
            wifiConnect();
            sendFailures = 0;
        }
        if (!pending) {
            pending = queue_try_remove(&codeQueue, &current);
        }
        if (!pending) {
            sleep_ms(10);
            continue;
        }
        if (absolute_time_diff_us(current.time, get_absolute_time()) > CODE_MAX_AGE_US) {
            printf("Code too old, dropped: %u\n", current.code);
            pending = false;
            continue;
        }
        if (sendCode(current.code)) {
            printf("Sent: %u\n", current.code);
            pending = false;
            sendFailures = 0;
        } else if (++sendFailures >= MAX_SEND_FAILURES) {
            // The link can look up while no traffic goes through
            printf("Too many send failures, reconnecting Wi-Fi\n");
            wifiConnect();
            sendFailures = 0;
        } else {
            sleep_ms(SEND_RETRY_DELAY_MS);
        }
    }
}

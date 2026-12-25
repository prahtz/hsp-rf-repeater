#include <string.h>
#include <time.h>
#include <string>
#include <iostream>
#include <atomic>

using namespace std;

#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"

#include "lwip/pbuf.h"
#include "lwip/tcp.h"

#define BUF_SIZE 2048
#define TCP_PORT 33470

#define TCP_CONNECT_TIMEOUT_MS 10000
#define TCP_ACK_TIMEOUT_MS 5000

class TCPState {
    public:
    struct tcp_pcb *tcp_pcb;
    ip_addr_t remote_addr;
    atomic<bool> connected;
    atomic<bool> complete;
    atomic<bool> ack;
    TCPState() {
        tcp_pcb = NULL;
        connected = false;
        complete = false;
        ack = false;
    }
};

// lwIP has already freed the pcb when this is called, so it must not be used again.
// Connection timeouts are reported here as ERR_ABRT.
static void tcp_client_err(void *arg, err_t err) {
    TCPState* state = (TCPState*)arg;
    printf("tcp_client_err %d\n", err);
    if (state != NULL) {
        state->tcp_pcb = NULL;
        state->complete = true;
    }
}

static err_t tcp_client_sent(void *arg, struct tcp_pcb *tpcb, u16_t len) {
    TCPState* state = (TCPState*)arg;
    if (state != NULL) {
        state->ack = true;
    }
    return ERR_OK;
}

// Without this callback lwIP closes the pcb by itself when the server disconnects,
// leaving us with a dangling pointer. We only close it in TCPComm::close().
static err_t tcp_client_recv(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err) {
    if (p != NULL) {
        tcp_recved(tpcb, p->tot_len);
        pbuf_free(p);
    }
    return ERR_OK;
}

static err_t tcp_client_connected(void *arg, struct tcp_pcb *tpcb, err_t err) {
    TCPState *state = (TCPState*)arg;
    state->connected = true;
    return ERR_OK;
}

class TCPComm {
    private:
    TCPState state;

    // Waits for flag to be set. Returns false on connection error or timeout.
    bool waitFor(atomic<bool> &flag, uint32_t timeout_ms) {
        absolute_time_t deadline = make_timeout_time_ms(timeout_ms);
        while (!flag && !state.complete) {
            if (time_reached(deadline)) {
                return false;
            }
            sleep_ms(10);
        }
        return flag;
    }

    public:
    TCPComm() {
        ip4addr_aton(TCP_SERVER_IP, &state.remote_addr);
    }

    void close() {
        cyw43_arch_lwip_begin();
        if (state.tcp_pcb != NULL) {
            // Detach every callback: the pcb can outlive this object
            tcp_arg(state.tcp_pcb, NULL);
            tcp_sent(state.tcp_pcb, NULL);
            tcp_recv(state.tcp_pcb, NULL);
            tcp_err(state.tcp_pcb, NULL);
            err_t err = tcp_close(state.tcp_pcb);
            if (err != ERR_OK) {
                printf("close failed %d, calling abort\n", err);
                tcp_abort(state.tcp_pcb);
            }
            state.tcp_pcb = NULL;
        }
        cyw43_arch_lwip_end();
    }
    
    bool open() {
        cyw43_arch_lwip_begin();
        state.tcp_pcb = tcp_new_ip_type(IP_GET_TYPE(&state.remote_addr));
        if (!state.tcp_pcb) {
            cyw43_arch_lwip_end();
            printf("Failed to create pcb\n");
            return false;
        }
        tcp_arg(state.tcp_pcb, &state);
        tcp_sent(state.tcp_pcb, tcp_client_sent);
        tcp_recv(state.tcp_pcb, tcp_client_recv);
        tcp_err(state.tcp_pcb, tcp_client_err);
        err_t err = tcp_connect(state.tcp_pcb, &state.remote_addr, TCP_PORT, tcp_client_connected);
        cyw43_arch_lwip_end();

        // On an immediate error (e.g. no route) no callback will ever be called
        if (err != ERR_OK) {
            printf("connect failed %d\n", err);
            return false;
        }
        if (!waitFor(state.connected, TCP_CONNECT_TIMEOUT_MS)) {
            printf("connect failed or timed out\n");
            return false;
        }
        return true;
    }

    // Returns true only if the server acknowledged the message
    bool sendMessage(const string &msg) {
        printf("Writing %u bytes to server\n", (unsigned int)msg.length());
        err_t err = ERR_CONN;
        cyw43_arch_lwip_begin();
        if (state.tcp_pcb != NULL) {
            state.ack = false;
            err = tcp_write(state.tcp_pcb, msg.data(), msg.length(), TCP_WRITE_FLAG_COPY);
            if (err == ERR_OK) {
                err = tcp_output(state.tcp_pcb);
            }
        }
        cyw43_arch_lwip_end();

        if (err != ERR_OK) {
            printf("Failed to write data %d\n", err);
            return false;
        }
        if (!waitFor(state.ack, TCP_ACK_TIMEOUT_MS)) {
            printf("Message not acknowledged by server\n");
            return false;
        }
        return true;
    }

    ~TCPComm() {
        close();
    }
    
};

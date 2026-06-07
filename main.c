#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"

#include "bsp/board_api.h"
#include "tusb.h"

#include "lwip/tcp.h"
#include "lwip/ip_addr.h"

#ifndef WIFI_SSID
#define WIFI_SSID "YOUR_SSID"
#endif

#ifndef WIFI_PASSWORD
#define WIFI_PASSWORD "YOUR_PASSWORD"
#endif

#define TCP_PORT 9888

#define LED_CONNECTED_PERIOD_MS     1000
#define LED_CONNECTED_ON_MS         200

#define LED_DISCONNECTED_PERIOD_MS  1000
#define LED_DISCONNECTED_ON_MS      500

#define WAKE_LED_HOLD_MS            2000
#define SPACE_HOLD_MS               80

static volatile bool wake_requested = false;
static absolute_time_t wake_led_until;

static bool wifi_connected = false;
static int last_link_status = -999;

#define LOG(fmt, ...) \
    do { \
        printf("[%lu ms] " fmt "\n", to_ms_since_boot(get_absolute_time()), ##__VA_ARGS__); \
    } while (0)

static void pico_w_led_set(bool on) {
    cyw43_arch_lwip_begin();
    cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, on ? 1 : 0);
    cyw43_arch_lwip_end();
}

static void update_led(void) {
    static absolute_time_t next_change;
    static bool led_on = false;
    static bool initialised = false;

    if (!initialised) {
        initialised = true;
        next_change = get_absolute_time();
    }

    if (!time_reached(next_change)) {
        return;
    }

    if (!time_reached(wake_led_until)) {
        pico_w_led_set(true);
        next_change = make_timeout_time_ms(50);
        return;
    }

    uint32_t on_ms;
    uint32_t off_ms;

    if (wifi_connected) {
        on_ms = LED_CONNECTED_ON_MS;
        off_ms = LED_CONNECTED_PERIOD_MS - LED_CONNECTED_ON_MS;
    } else {
        on_ms = LED_DISCONNECTED_ON_MS;
        off_ms = LED_DISCONNECTED_PERIOD_MS - LED_DISCONNECTED_ON_MS;
    }

    led_on = !led_on;
    pico_w_led_set(led_on);

    next_change = make_timeout_time_ms(led_on ? on_ms : off_ms);
}

static bool pbuf_contains_wake(struct pbuf *p) {
    char window[4] = {0, 0, 0, 0};
    uint8_t filled = 0;

    for (struct pbuf *q = p; q != NULL; q = q->next) {
        const uint8_t *data = (const uint8_t *)q->payload;

        for (uint16_t i = 0; i < q->len; i++) {
            window[0] = window[1];
            window[1] = window[2];
            window[2] = window[3];
            window[3] = (char)data[i];

            if (filled < 4) {
                filled++;
            }

            if (filled == 4 &&
                window[0] == 'W' &&
                window[1] == 'A' &&
                window[2] == 'K' &&
                window[3] == 'E') {
                return true;
            }
        }
    }

    return false;
}

static err_t tcp_recv_cb(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err) {
    (void)arg;

    if (err != ERR_OK) {
        LOG("tcp recv error: %d", err);

        if (p != NULL) {
            pbuf_free(p);
        }

        tcp_close(tpcb);
        return err;
    }

    if (p == NULL) {
        LOG("tcp peer closed connection");
        tcp_close(tpcb);
        return ERR_OK;
    }

    tcp_recved(tpcb, p->tot_len);

    bool got_wake = pbuf_contains_wake(p);
    uint16_t len = p->tot_len;

    pbuf_free(p);

    LOG("tcp received %u bytes, wake=%d", len, got_wake ? 1 : 0);

    if (got_wake) {
        wake_requested = true;

        const char *reply = "OK\n";
        tcp_write(tpcb, reply, strlen(reply), TCP_WRITE_FLAG_COPY);
        tcp_output(tpcb);
    } else {
        const char *reply = "IGNORED\n";
        tcp_write(tpcb, reply, strlen(reply), TCP_WRITE_FLAG_COPY);
        tcp_output(tpcb);
    }

    tcp_close(tpcb);
    return ERR_OK;
}

static void tcp_err_cb(void *arg, err_t err) {
    (void)arg;
    LOG("tcp error callback: %d", err);
}

static err_t tcp_accept_cb(void *arg, struct tcp_pcb *newpcb, err_t err) {
    (void)arg;

    if (err != ERR_OK || newpcb == NULL) {
        LOG("tcp accept failed: %d", err);
        return ERR_VAL;
    }

    LOG("accepted TCP connection");

    tcp_recv(newpcb, tcp_recv_cb);
    tcp_err(newpcb, tcp_err_cb);

    return ERR_OK;
}

static bool tcp_server_start(void) {
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_ANY);
    if (pcb == NULL) {
        LOG("tcp_new_ip_type failed");
        return false;
    }

    err_t err = tcp_bind(pcb, IP_ANY_TYPE, TCP_PORT);
    if (err != ERR_OK) {
        LOG("tcp_bind failed: %d", err);
        tcp_close(pcb);
        return false;
    }

    struct tcp_pcb *listen_pcb = tcp_listen_with_backlog(pcb, 4);
    if (listen_pcb == NULL) {
        LOG("tcp_listen_with_backlog failed");
        tcp_close(pcb);
        return false;
    }

    tcp_accept(listen_pcb, tcp_accept_cb);

    LOG("listening on TCP port %d", TCP_PORT);
    return true;
}

static void send_space_key_report(bool down) {
    if (!tud_hid_ready()) {
        return;
    }

    uint8_t keycode[6] = {0, 0, 0, 0, 0, 0};

    if (down) {
        keycode[0] = HID_KEY_SPACE;
    }

    tud_hid_keyboard_report(0, 0, keycode);
}

static void wake_usb_and_press_space(void) {
    LOG("WAKE requested");

    wake_led_until = make_timeout_time_ms(WAKE_LED_HOLD_MS);
    pico_w_led_set(true);

    if (tud_suspended()) {
        LOG("USB suspended, requesting remote wakeup");
        tud_remote_wakeup();

        absolute_time_t resume_wait_until = make_timeout_time_ms(500);
        while (!time_reached(resume_wait_until)) {
            tud_task();
            cyw43_arch_poll();
            sleep_ms(5);
        }
    } else {
        LOG("USB not suspended");
    }

    // LOG("tapping SPACE");
    //
    // // Wait until HID is ready after resume.
    // absolute_time_t ready_deadline = make_timeout_time_ms(2000);
    // while (!tud_hid_ready() && !time_reached(ready_deadline)) {
    //     tud_task();
    //     cyw43_arch_poll();
    //     sleep_ms(5);
    // }
    //
    // // One key-down report.
    // send_space_key_report(true);
    //
    // absolute_time_t release_at = make_timeout_time_ms(80);
    // while (!time_reached(release_at)) {
    //     tud_task();
    //     cyw43_arch_poll();
    //     sleep_ms(5);
    // }
    //
    // // Send multiple explicit key-up reports. This prevents stuck/repeating key.
    // for (int i = 0; i < 10; i++) {
    //     send_space_key_report(false);
    //     tud_task();
    //     cyw43_arch_poll();
    //     sleep_ms(20);
    // }
    //
    // LOG("released SPACE");
}

static bool wifi_connect_with_usb_polling(void) {
    LOG("connecting to Wi-Fi SSID: %s", WIFI_SSID);

    wifi_connected = false;

    cyw43_arch_enable_sta_mode();

    int err = cyw43_arch_wifi_connect_async(
        WIFI_SSID,
        WIFI_PASSWORD,
        CYW43_AUTH_WPA2_AES_PSK
    );

    if (err != 0) {
        LOG("cyw43_arch_wifi_connect_async failed: %d", err);
        return false;
    }

    absolute_time_t deadline = make_timeout_time_ms(30000);

    while (!time_reached(deadline)) {
        tud_task();
        cyw43_arch_poll();
        update_led();

        int link = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);

        if (link != last_link_status) {
            LOG("Wi-Fi link status changed: %d", link);
            last_link_status = link;
        }

        if (link == CYW43_LINK_UP) {
            wifi_connected = true;
            LOG("Wi-Fi connected");
            return true;
        }

        sleep_ms(5);
    }

    LOG("Wi-Fi connect timed out");
    return false;
}

static void usb_settle(uint32_t ms) {
    absolute_time_t until = make_timeout_time_ms(ms);

    while (!time_reached(until)) {
        tud_task();
        sleep_ms(1);
    }
}

static void led_self_test(void) {
    LOG("testing onboard LED");

    for (int i = 0; i < 6; i++) {
        tud_task();
        pico_w_led_set(true);
        sleep_ms(150);

        tud_task();
        pico_w_led_set(false);
        sleep_ms(150);
    }

    LOG("LED test complete");
}

int main(void) {
    stdio_init_all();

    board_init();
    tusb_init();

    // Let the CDC + HID composite USB device enumerate before Wi-Fi starts.
    usb_settle(3000);

    LOG("wifi-hid-wake starting");
    LOG("USB/TinyUSB initialised");

    wake_led_until = get_absolute_time();

    if (cyw43_arch_init()) {
        while (true) {
            tud_task();
            pico_w_led_set(true);
            sleep_ms(500);
            pico_w_led_set(false);
            sleep_ms(500);
        }
    }

    LOG("cyw43 init OK");

    led_self_test();

    while (!wifi_connect_with_usb_polling()) {
        LOG("Wi-Fi connect failed, retrying");

        absolute_time_t retry_until = make_timeout_time_ms(5000);
        while (!time_reached(retry_until)) {
            tud_task();
            cyw43_arch_poll();
            update_led();
            sleep_ms(5);
        }
    }

    if (!tcp_server_start()) {
        LOG("TCP server failed");

        while (true) {
            tud_task();
            cyw43_arch_poll();
            update_led();
            sleep_ms(5);
        }
    }

    LOG("ready");

    while (true) {
        tud_task();
        cyw43_arch_poll();

        int link = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);

        if (link != last_link_status) {
            LOG("Wi-Fi link status changed: %d", link);
            last_link_status = link;
        }

        wifi_connected = link == CYW43_LINK_UP;

        if (wake_requested) {
            wake_requested = false;
            wake_usb_and_press_space();
        }

        update_led();

        sleep_ms(5);
    }

    return 0;
}

// TinyUSB callbacks.

uint16_t tud_hid_get_report_cb(
    uint8_t instance,
    uint8_t report_id,
    hid_report_type_t report_type,
    uint8_t *buffer,
    uint16_t reqlen) {
    (void)instance;
    (void)report_id;
    (void)report_type;
    (void)buffer;
    (void)reqlen;

    return 0;
}

void tud_hid_set_report_cb(
    uint8_t instance,
    uint8_t report_id,
    hid_report_type_t report_type,
    uint8_t const *buffer,
    uint16_t bufsize) {
    (void)instance;
    (void)report_id;
    (void)report_type;
    (void)buffer;
    (void)bufsize;
}

void tud_mount_cb(void) {
    LOG("USB mounted/configured");
}

void tud_umount_cb(void) {
    LOG("USB unmounted");
}

void tud_suspend_cb(bool remote_wakeup_en) {
    LOG("USB suspended, remote wakeup enabled: %d", remote_wakeup_en ? 1 : 0);
}

void tud_resume_cb(void) {
    LOG("USB resumed");
}

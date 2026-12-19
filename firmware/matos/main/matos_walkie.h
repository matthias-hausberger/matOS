#pragma once

#include <stdbool.h>
#include <stdint.h>

#define MATOS_WALKIE_MIN_CH 1
#define MATOS_WALKIE_MAX_CH 8

typedef struct {
    bool active;           // Walkie-Talkie screen open OR Companion relay listening
    bool relay_listen;     // Companion Laptop has "Listen" enabled (BLE relay active)
    uint8_t channel;       // 1..8
    uint8_t volume;        // Speaker volume 10..100 (step 10)
    bool tx_active;        // Local PTT currently transmitting
    bool rx_active;        // Currently receiving voice audio
    char rx_sender[16];    // Name of active/last remote speaker (e.g. "MatOS-3C54" or "Mac")
    char last_event[24];   // Short status toast (e.g. "CALL: Mac", "CH 2", "Roger")
    int vu_percent;        // 0..100 live TX or RX level
    uint8_t wave[15];      // 15-bar live waveform
    uint32_t wave_seq;     // Increments on UI state change
    uint32_t tx_packets;
    uint32_t rx_packets;
} matos_walkie_state_t;

void matos_walkie_init(void);
void matos_walkie_set_screen_open(bool open);
void matos_walkie_set_ptt(bool pressed);
void matos_walkie_set_channel(uint8_t ch);
void matos_walkie_next_channel(void);
void matos_walkie_send_beep(void);
void matos_walkie_set_volume(uint8_t pct);
void matos_walkie_volume_step(void); // +10, wraps 100 -> 10
void matos_walkie_get_state(matos_walkie_state_t *out);
bool matos_walkie_consume_wake_request(void);
bool matos_walkie_is_active(void);

// Called by BLE GATT characteristic 0x0005 when Companion writes control or voice packets
void matos_walkie_on_ble_rx(const uint8_t *data, uint16_t len);
void matos_walkie_on_ble_disconnected(void);
void matos_walkie_yield_relay(void);

#pragma once

#include <stdbool.h>

#include <stdint.h>

typedef struct {
    const char *method;       // "GET", "POST", "PATCH", "PUT", "DELETE"
    const char *url;          // Full https://... or http://... URL
    const char *header_key;   // Optional custom header key (e.g. "X-Api-Key")
    const char *header_val;   // Optional custom header value
    const char *body;         // Optional JSON body (NULL if none)
    char *resp_buf;           // Output buffer for response body
    int resp_cap;             // Capacity of resp_buf
    int64_t *out_epoch;       // Optional: receives current UTC epoch when provided by bridge
    int *out_retry_after_s;   // Optional: receives the response's Retry-After header in seconds (0 if absent)
} matos_http_req_t;

// Generic HTTP/HTTPS client:
// - On real M5StickS3 hardware: performs native Wi-Fi TLS request via esp_http_client
// - Inside MatOS Studio emulator (10.0.2.x / MatOS-Lab): transparently routes via UART0 HTTP Bridge
int matos_http_perform(const matos_http_req_t *req);
void matos_sim_poll(void);

// Emulator only: Studio asks the virtual stick to wake its display + Wi-Fi (e.g. before pushing config)
bool matos_sim_take_wake(void);

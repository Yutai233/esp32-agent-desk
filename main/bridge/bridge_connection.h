#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    BUDDY_TRANSPORT_OFFLINE, BUDDY_TRANSPORT_USB, BUDDY_TRANSPORT_BLE,
} buddy_transport_t;

typedef enum {
    BUDDY_CONNECTION_PAIR, BUDDY_CONNECTION_CANCEL_PAIR, BUDDY_CONNECTION_CLEAR_BONDS,
} buddy_connection_action_t;

typedef enum {
    BUDDY_CONNECTION_RESULT_NONE, BUDDY_CONNECTION_RESULT_OK, BUDDY_CONNECTION_RESULT_ERROR,
} buddy_connection_result_t;

enum { BUDDY_CONNECTION_MAX_BONDS = 3 };

typedef struct {
    buddy_transport_t transport;
    bool ble_available;
    bool pending;
    unsigned pairing_seconds; /* Zero outside the pairing window. */
    unsigned pairing_pin;     /* Exposed only during the window. */
    char device_name[24];
    buddy_connection_result_t result; /* Most recent accepted command. */
    bool bonds_ready; /* False when no reliable store snapshot is available. */
    unsigned bond_count;
    char bond_addresses[BUDDY_CONNECTION_MAX_BONDS][18];
} buddy_connection_status_t;

/* Nonblocking: UI reads a snapshot and queues commands; no radio or storage I/O here. */
buddy_connection_status_t buddy_connection_status(int64_t now_us);
bool buddy_connection_request(buddy_connection_action_t action);

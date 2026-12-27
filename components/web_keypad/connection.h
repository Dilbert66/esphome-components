#pragma once

// Helpers for a single connection: the state kept with it, and sending without extra copies.

#include <cstddef>
#include <cstdint>

#include "esphome/components/mg_lib/mongoose.h"
#include "esphome/core/defines.h"
#include "esphome/core/progmem.h"

/// Browsers keep a connection open after a request, next to the event stream. It is closed after this many milliseconds
/// without use, so that an open page only holds its event stream. 0 turns this off: the browser then decides.
/// Off by default on the ESP32, which has enough memory for the extra connections.
/// Set by the `idle_timeout` option.
#ifndef WEB_KEYPAD_IDLE_TIMEOUT_MS
#ifdef USE_ESP32
#define WEB_KEYPAD_IDLE_TIMEOUT_MS 0
#else
#define WEB_KEYPAD_IDLE_TIMEOUT_MS 5000
#endif
#endif
#if WEB_KEYPAD_IDLE_TIMEOUT_MS < 0 || WEB_KEYPAD_IDLE_TIMEOUT_MS > 60000
#error "WEB_KEYPAD_IDLE_TIMEOUT_MS must be between 0 and 60000"
#endif

namespace esphome {
namespace web_keypad {

#ifdef MG_MAX_CONNECTIONS
/// Event streams at the same time. One connection stays free, so that the open pages can always send commands.
/// The ESP32 has no fixed number of connections, so MG_MAX_CONNECTIONS does not exist there.
static constexpr int MAX_EVENT_STREAMS = MG_MAX_CONNECTIONS > 1 ? MG_MAX_CONNECTIONS - 1 : 1;
#endif

/// Per connection state, kept in the user data area of the mongoose connection. Starts zeroed.
struct ConnectionState {
  uint32_t js_offset;          // next byte of the script to send
  uint16_t last_used;          // lower half of millis() when the connection was last busy
  bool keypad_config_pending;  // event stream that is still waiting for the keypad layout
};
static_assert(sizeof(ConnectionState) <= MG_DATA_SIZE, "mongoose user data area is too small");

inline ConnectionState &connection_state(mg_connection *c) { return *reinterpret_cast<ConnectionState *>(c->data); }

/// Make room for `len` more bytes to send. Without this the buffer grows with each part, and for a moment there are two
/// copies of it each time. Returns false when there is not enough memory.
bool reserve_send(mg_connection *c, size_t len);
/// Send a block. `data` may point to flash.
bool send_data(mg_connection *c, const void *data, size_t len);
/// Send a text that is in flash.
bool send_flash(mg_connection *c, ProgmemStr text);
/// Send a status line with headers, followed by the common headers and the empty line.
void send_headers(mg_connection *c, ProgmemStr headers, size_t content_length);
/// Room that an event needs besides its data: up to 50 bytes for the id and retry fields, and 32 for the others.
static constexpr size_t event_overhead(uint32_t retry) { return retry != 0 ? 82 : 32; }
/// Send the parts of a server-sent event around its data. The id and retry fields are left out when `retry` is 0.
bool send_event_head(mg_connection *c, const char *name, uint32_t id, uint32_t retry);
bool send_event_end(mg_connection *c);
/// Send one server-sent event. `data` may point to flash.
void send_event(mg_connection *c, const char *name, const char *data, size_t len, uint32_t id = 0, uint32_t retry = 0);

#ifdef MG_MAX_CONNECTIONS
/// Whether as many pages as possible have an event stream.
bool all_streams_taken(const mg_connection *conns);
#endif

}  // namespace web_keypad
}  // namespace esphome

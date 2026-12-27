#include "connection.h"

#include <cinttypes>
#include <cstring>

#include "esphome/core/hal.h"

namespace esphome {
namespace web_keypad {

// mg_send() reserves the space for a block at once and can read from flash on the ESP8266. mg_printf() can do neither:
// it adds one character at a time and copies the whole buffer whenever it has grown by MG_IO_SIZE.

bool reserve_send(mg_connection *c, size_t len) {
  return c->send.len + len <= c->send.size || mg_iobuf_resize(&c->send, c->send.len + len);
}

bool send_data(mg_connection *c, const void *data, size_t len) {
  if (len == 0)
    return true;
  if (c->send.size - c->send.len < len)
    return mg_send(c, data, len);
  // Not mg_send(): that first resizes the buffer to the exact size, which would also undo reserve_send().
  progmem_memcpy(c->send.buf + c->send.len, data, len);
  c->send.len += len;
  return true;
}

bool send_flash(mg_connection *c, ProgmemStr text) {
  const char *ptr = reinterpret_cast<const char *>(text);
#ifdef USE_ESP8266
  return send_data(c, ptr, strlen_P(ptr));
#else
  return send_data(c, ptr, strlen(ptr));
#endif
}

void send_headers(mg_connection *c, ProgmemStr headers, size_t content_length) {
  char buf[40];
  int len = ESPHOME_snprintf_P(buf, sizeof(buf), ESPHOME_PSTR("Content-Length: %u\r\n\r\n"), (unsigned) content_length);
  send_flash(c, headers);
#if WEB_KEYPAD_IDLE_TIMEOUT_MS > 0
  // Announce 3/5 of the real time: a browser that respects it stops using the connection before we close it, so that a
  // command is not sent on a connection that is just being closed.
  char keep_alive[36];
  int keep_alive_len = ESPHOME_snprintf_P(keep_alive, sizeof(keep_alive), ESPHOME_PSTR("Keep-Alive: timeout=%u\r\n"),
                                          (unsigned) (WEB_KEYPAD_IDLE_TIMEOUT_MS * 3 / 5000));
  send_data(c, keep_alive, keep_alive_len);
#endif
  send_data(c, buf, len);
}

bool send_event_head(mg_connection *c, const char *name, uint32_t id, uint32_t retry) {
  char head[80];
  int head_len;
  if (retry != 0) {
    head_len = ESPHOME_snprintf_P(head, sizeof(head),
                                  ESPHOME_PSTR("id: %" PRIu32 "\r\nretry: %" PRIu32 "\r\nevent: %s\r\ndata: "), id,
                                  retry, name);
  } else {
    head_len = ESPHOME_snprintf_P(head, sizeof(head), ESPHOME_PSTR("event: %s\r\ndata: "), name);
  }
  return send_data(c, head, head_len);
}

bool send_event_end(mg_connection *c) { return send_flash(c, ESPHOME_F("\r\n\r\n")); }

void send_event(mg_connection *c, const char *name, const char *data, size_t len, uint32_t id, uint32_t retry) {
  if (!reserve_send(c, event_overhead(retry) + len) || !send_event_head(c, name, id, retry) ||
      !send_data(c, data, len) || !send_event_end(c)) {
    // Out of memory. A partial event would corrupt the stream; the browser reconnects by itself.
    c->is_closing = 1;
  }
}

#ifdef MG_MAX_CONNECTIONS
bool all_streams_taken(const mg_connection *conns) {
  int streams = 0;
  for (const mg_connection *c = conns; c != nullptr; c = c->next) {
    if (c->is_event && !c->is_closing)
      streams++;
  }
  return streams >= MAX_EVENT_STREAMS;
}
#endif

}  // namespace web_keypad
}  // namespace esphome

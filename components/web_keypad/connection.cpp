#include "connection.h"

#include <cinttypes>
#include <cstring>

namespace esphome {
namespace web_keypad {

// mg_send() reserves the space for a block at once and can read from flash on the ESP8266. mg_printf() can do neither:
// it adds one character at a time and copies the whole buffer whenever it has grown by MG_IO_SIZE.

bool send_data(mg_connection *c, const void *data, size_t len) { return len == 0 || mg_send(c, data, len); }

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

void send_event(mg_connection *c, const char *name, const char *data, size_t len, uint32_t id, uint32_t retry) {
  char head[80];
  int head_len;
  if (retry != 0) {
    head_len = ESPHOME_snprintf_P(head, sizeof(head),
                                  ESPHOME_PSTR("id: %" PRIu32 "\r\nretry: %" PRIu32 "\r\nevent: %s\r\ndata: "), id,
                                  retry, name);
  } else {
    head_len = ESPHOME_snprintf_P(head, sizeof(head), ESPHOME_PSTR("event: %s\r\ndata: "), name);
  }
  if (!send_data(c, head, head_len) || !send_data(c, data, len) || !send_flash(c, ESPHOME_F("\r\n\r\n"))) {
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

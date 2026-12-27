// Network code of mongoose for the platforms without a native socket API (ESP8266, RP2040/RP2350).
//
// Replaces the part of mongoose.c that is disabled by MG_ENABLE_SOCKET=0 with ESPHome's socket component, the same
// code that the native API and OTA use. The functions follow their counterparts in mongoose.c.
//
// Outgoing connections, with DNS and TLS, need MG_LIB_CLIENT: see mongoose_config.h. Without it they are refused with
// an error. UDP is for DNS and other requests to one server; UDP listeners and TLS servers are not supported.

#include "mongoose.h"

#if MG_ARCH == MG_ARCH_CUSTOM

#include <cerrno>
#include <memory>

#include "esphome/components/socket/socket.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#if MG_LIB_CLIENT
#include "mongoose_tls.h"
#elif MG_TLS != MG_TLS_NONE
#error "mg_lib does not support TLS on this platform"
#endif

using esphome::socket::ListenSocket;
using esphome::socket::Socket;

static const char *const TAG = "mg_lib";

/// Reads per connection in each mg_mgr_poll(). One read returns MG_IO_SIZE bytes or less.
static constexpr int MAX_READS_PER_POLL = 6;
/// Size of the second attempt when there is no memory for a large write.
static constexpr size_t SMALL_WRITE_SIZE = 512;

// mg_connection::fd holds a ListenSocket for a listening connection, a UDPSocket for UDP and a Socket for all others.
static ListenSocket *listen_socket(mg_connection *c) { return static_cast<ListenSocket *>(c->fd); }
static Socket *client_socket(mg_connection *c) { return static_cast<Socket *>(c->fd); }

static bool would_block() { return errno == EWOULDBLOCK || errno == EAGAIN; }

static void log_traffic(mg_connection *c, const void *buf, long n, bool is_read) {
  if (!c->is_hexdumping)
    return;
  MG_INFO(("\n-- %lu %s %ld", c->id, is_read ? "<-" : "->", n));
  mg_hexdump(buf, (size_t) n);
}

/// Read once. Returns true when there may be more.
static bool read_conn(mg_connection *c) {
  if (c->recv.len >= MG_MAX_RECV_SIZE) {
    mg_error(c, "request too large");
    return false;
  }
  if (c->recv.len >= c->recv.size && !mg_iobuf_resize(&c->recv, c->recv.len + MG_IO_SIZE)) {
    mg_error(c, "out of memory");
    return false;
  }

  unsigned char *buf = c->recv.buf + c->recv.len;
  long n = client_socket(c)->read(buf, c->recv.size - c->recv.len);
  if (n < 0 && would_block())
    return false;
  if (n <= 0) {
    c->is_closing = 1;  // closed by the other side, or connection lost
    return false;
  }
  log_traffic(c, buf, n, true);
  c->recv.len += (size_t) n;
  mg_call(c, MG_EV_READ, &n);
  return true;
}

static void write_conn(mg_connection *c) {
  long n = mg_io_send(c, c->send.buf, c->send.len);
  if (n == MG_IO_WAIT)
    return;
  if (n <= 0) {
    c->is_closing = 1;
    return;
  }
  log_traffic(c, c->send.buf, n, false);
  mg_iobuf_del(&c->send, 0, (size_t) n);
  mg_call(c, MG_EV_WRITE, &n);
}

#if MG_LIB_CLIENT
using esphome::socket::ConnectPollResult;
using esphome::socket::UDPSocket;

static UDPSocket *udp_socket(mg_connection *c) { return static_cast<UDPSocket *>(c->fd); }
static MgTlsSession *tls_session(mg_connection *c) { return static_cast<MgTlsSession *>(c->tls); }

/// An outgoing connection has no socket until the name of the server has been looked up.
static bool has_socket(const mg_connection *c) {
  return c->fd != nullptr && c->fd != reinterpret_cast<void *>(static_cast<size_t>(MG_INVALID_SOCKET));
}

static sockaddr_in remote_address(const mg_connection *c) {
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = c->rem.port;  // both in network byte order
  addr.sin_addr.s_addr = c->rem.addr.ip4;
  return addr;
}

/// Pass on the packets of the server, one MG_EV_READ for each.
static void read_udp(mg_connection *c) {
  while (!c->is_closing && udp_socket(c)->ready()) {
    if (c->recv.len >= c->recv.size && !mg_iobuf_resize(&c->recv, c->recv.len + MG_IO_SIZE)) {
      mg_error(c, "out of memory");
      return;
    }
    sockaddr_in from{};
    socklen_t from_len = sizeof(from);
    long n = udp_socket(c)->recvfrom(c->recv.buf + c->recv.len, c->recv.size - c->recv.len,
                                     reinterpret_cast<sockaddr *>(&from), &from_len);
    if (n < 0) {
      if (would_block())
        return;
      continue;
    }
    if (n == 0 || from.sin_addr.s_addr != c->rem.addr.ip4 || from.sin_port != c->rem.port)
      continue;  // not from the server
    c->recv.len += (size_t) n;
    mg_call(c, MG_EV_READ, &n);
  }
  if (c->recv.len == 0)
    mg_iobuf_free(&c->recv);  // the DNS connection stays open and is hardly used
}

static void poll_connecting(mg_connection *c) {
  int err = 0;
  switch (esphome::socket::poll_connect(*client_socket(c), err)) {
    case ConnectPollResult::CONNECT_POLL_RESULT_PENDING:
      break;
    case ConnectPollResult::CONNECT_POLL_RESULT_CONNECTED:
      c->is_connecting = 0;
      mg_call(c, MG_EV_CONNECT, nullptr);
      if (!c->is_tls_hs)
        c->is_tls = 0;  // the handler did not call mg_tls_init()
      break;
    case ConnectPollResult::CONNECT_POLL_RESULT_ERROR:
      mg_error(c, "connect: errno %d", err);
      break;
  }
}
#endif  // MG_LIB_CLIENT

static void close_conn(mg_connection *c) {
  // close() still delivers what is queued in lwIP; deleting an open socket would reset the connection.
  if (c->is_listening) {
    if (c->fd != nullptr)
      listen_socket(c)->close();
    delete listen_socket(c);
  } else if (c->is_accepted) {
    if (c->fd != nullptr)
      client_socket(c)->close();
    delete client_socket(c);
#if MG_LIB_CLIENT
  } else if (has_socket(c)) {
    if (c->is_udp) {
      udp_socket(c)->close();
      delete udp_socket(c);
    } else {
      client_socket(c)->close();
      delete client_socket(c);
    }
#endif
  }
  c->fd = nullptr;
  mg_close_conn(c);
}

/// Nothing is being received or sent. Browsers keep such connections open for minutes, in case they need them again.
static bool is_idle(const mg_connection *c) {
  return c->is_accepted && !c->is_closing && c->recv.len == 0 && c->send.len == 0 && !c->is_resp && !c->is_event &&
         !c->is_ota && !c->is_sending;
}

/// Make sure that one more connection is allowed, by closing the oldest idle one if necessary.
static bool make_room(mg_mgr *mgr) {
  int count = 0;
  mg_connection *oldest_idle = nullptr;
  // New connections are added at the head of the list.
  for (mg_connection *c = mgr->conns; c != nullptr; c = c->next) {
    if (c->is_accepted && !c->is_closing)
      count++;
    if (is_idle(c))
      oldest_idle = c;
  }
  if (count < MG_MAX_CONNECTIONS)
    return true;
  if (oldest_idle == nullptr)
    return false;
  oldest_idle->is_closing = 1;
  return true;
}

/// Accept one waiting connection. Returns false when there was none, or when it has to wait.
static bool accept_conn(mg_connection *lsn) {
  // Without room it stays in the queue of the socket, until another connection is closed or becomes idle. A command
  // that arrives while a page is loading is then late instead of lost.
  static bool is_waiting = false;
  if (!make_room(lsn->mgr)) {
    if (!is_waiting)
      ESP_LOGW(TAG, "All %d connections are in use, the next one has to wait", MG_MAX_CONNECTIONS);
    is_waiting = true;
    return false;
  }
  is_waiting = false;

  std::unique_ptr<Socket> sock = listen_socket(lsn)->accept_loop_monitored(nullptr, nullptr);
  if (sock == nullptr)
    return false;
  mg_connection *c = mg_alloc_conn(lsn->mgr);
  if (c == nullptr) {
    ESP_LOGW(TAG, "Connection refused: out of memory");
    return true;
  }

  sock->setblocking(false);
  // Without this, lwIP holds back the data until its next timer tick.
  int enable = 1;
  sock->setsockopt(IPPROTO_TCP, TCP_NODELAY, &enable, sizeof(enable));

  c->fd = sock.release();
  c->is_accepted = 1;
  c->is_hexdumping = lsn->is_hexdumping;
  c->loc = lsn->loc;
  c->pfn = lsn->pfn;
  c->pfn_data = lsn->pfn_data;
  c->fn = lsn->fn;
  c->fn_data = lsn->fn_data;
  LIST_ADD_HEAD(mg_connection, &lsn->mgr->conns, c);
  mg_call(c, MG_EV_OPEN, nullptr);
  mg_call(c, MG_EV_ACCEPT, nullptr);
  return true;
}

extern "C" {

uint64_t mg_millis(void) { return esphome::millis_64(); }

bool mg_random(void *buf, size_t len) { return esphome::random_bytes(static_cast<uint8_t *>(buf), len); }

/// Listens on all addresses; only the port of `url` is used.
bool mg_open_listener(mg_connection *c, const char *url) {
  if (strncmp(url, "udp:", 4) == 0 || mg_url_is_ssl(url)) {
    ESP_LOGE(TAG, "Not supported: %s", url);
    return false;
  }
  const uint16_t port = mg_url_port(url);
  std::unique_ptr<ListenSocket> sock = esphome::socket::socket_ip_loop_monitored(SOCK_STREAM, 0);
  if (sock == nullptr) {
    ESP_LOGE(TAG, "Cannot create a socket for port %u", port);
    return false;
  }
  int enable = 1;
  sock->setsockopt(SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(enable));
  sock->setblocking(false);

  struct sockaddr_storage addr;
  const socklen_t addr_len =
      esphome::socket::set_sockaddr_any(reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr), port);
  if (addr_len == 0 || sock->bind(reinterpret_cast<struct sockaddr *>(&addr), addr_len) != 0 ||
      sock->listen(MG_MAX_CONNECTIONS) != 0) {
    ESP_LOGE(TAG, "Cannot listen on port %u: errno %d", port, errno);
    return false;
  }
  c->loc.port = mg_htons(port);
  c->fd = sock.release();
  return true;
}

#if MG_LIB_CLIENT
/// Called when the address of the server is known: opens the connection.
void mg_connect_resolved(mg_connection *c) {
  c->is_resolving = 0;
  if (c->rem.is_ip6) {
    mg_error(c, "IPv6 is not supported");
    return;
  }

  if (c->is_udp) {
    std::unique_ptr<UDPSocket> sock = esphome::socket::socket_udp_loop_monitored(AF_INET, IPPROTO_UDP);
    if (sock == nullptr) {
      mg_error(c, "socket: errno %d", errno);
      return;
    }
    sock->setblocking(false);
    c->fd = sock.release();
    mg_call(c, MG_EV_RESOLVE, nullptr);
    mg_call(c, MG_EV_CONNECT, nullptr);
    return;
  }

  std::unique_ptr<Socket> sock = esphome::socket::socket_loop_monitored(AF_INET, SOCK_STREAM, 0);
  if (sock == nullptr) {
    mg_error(c, "socket: errno %d", errno);
    return;
  }
  sock->setblocking(false);
  int enable = 1;
  sock->setsockopt(IPPROTO_TCP, TCP_NODELAY, &enable, sizeof(enable));
  c->fd = sock.release();
  mg_call(c, MG_EV_RESOLVE, nullptr);

  const sockaddr_in addr = remote_address(c);
  if (client_socket(c)->connect(reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0 && errno != EINPROGRESS) {
    mg_error(c, "connect: errno %d", errno);
    return;
  }
  c->is_connecting = 1;  // continued in poll_connecting()
}

// The other mg_tls_ functions are not needed: mg_mgr_poll() below uses MgTlsSession directly.
void mg_tls_free(mg_connection *c) {
  delete tls_session(c);
  c->tls = nullptr;
}
void mg_tls_ctx_init(mg_mgr *mgr) {}
void mg_tls_ctx_free(mg_mgr *mgr) {}
#else
void mg_connect_resolved(mg_connection *c) {
  c->is_resolving = 0;
  mg_error(c, "outgoing connections are not supported");
}
#endif

long mg_io_send(mg_connection *c, const void *buf, size_t len) {
#if MG_LIB_CLIENT
  if (c->is_listening || !has_socket(c))
    return MG_IO_ERR;
  if (c->is_udp) {
    const sockaddr_in addr = remote_address(c);
    const long sent = udp_socket(c)->sendto(buf, len, 0, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr));
    return sent < 0 ? MG_IO_ERR : sent;
  }
#else
  if (!c->is_accepted || c->fd == nullptr)
    return MG_IO_ERR;
#endif
  long n = client_socket(c)->write(buf, len);
  // lwIP copies the data into one block. When memory is short or fragmented, a small one may still fit.
  if (n < 0 && would_block() && len > SMALL_WRITE_SIZE)
    n = client_socket(c)->write(buf, SMALL_WRITE_SIZE);
  if (n < 0 && would_block())
    return MG_IO_WAIT;
  if (n < 0 && errno == ECONNRESET)
    return MG_IO_RESET;
  return n <= 0 ? MG_IO_ERR : n;
}

/// `buf` may point to flash.
bool mg_send(mg_connection *c, const void *buf, size_t len) {
  if (len == 0)
    return true;
  if (c->is_udp)
    return mg_io_send(c, buf, len) == (long) len;  // a packet is sent at once, or not at all
  const size_t old_len = c->send.len;
  if (mg_iobuf_add(&c->send, old_len, nullptr, len) == 0)
    return false;
  esphome::progmem_memcpy(c->send.buf + old_len, buf, len);
  return true;
}

// The parts of mongoose that use these (mDNS, waking up from another thread) are not available.
void mg_multicast_add(mg_connection *c, char *ip) { mg_error(c, "multicast is not supported"); }
bool mg_wakeup_init(mg_mgr *mgr) { return false; }
bool mg_wakeup(mg_mgr *mgr, unsigned long id, const void *buf, size_t len) { return false; }

/// Never waits: `ms` is ignored, because this runs in ESPHome's main loop.
void mg_mgr_poll(mg_mgr *mgr, int ms) {
  uint64_t now = mg_millis();
  mg_timer_poll(&mgr->timers, now);

  mg_connection *next;
  for (mg_connection *c = mgr->conns; c != nullptr; c = next) {
    next = c->next;
    const bool was_resp = c->is_resp;
    mg_call(c, MG_EV_POLL, &now);
    if (was_resp && !c->is_resp) {
      // The response is complete: handle a request that arrived in the meantime.
      long n = 0;
      mg_call(c, MG_EV_READ, &n);
    }

    if (c->is_closing || c->is_resolving) {
      // Nothing to do
    } else if (c->is_listening) {
      // Empty the queue: the socket component holds only 2 waiting connections and resets the others.
      for (int i = 0; i < MG_MAX_CONNECTIONS && listen_socket(c)->ready(); i++) {
        if (!accept_conn(c))
          break;
      }
#if MG_LIB_CLIENT
    } else if (c->is_connecting) {
      poll_connecting(c);
    } else if (c->is_udp) {
      read_udp(c);
    } else if (c->is_tls) {
      if (c->tls != nullptr)
        tls_session(c)->run(c);
    } else if (c->is_accepted || c->is_client) {
#else
    } else if (c->is_accepted) {
#endif
      for (int i = 0; i < MAX_READS_PER_POLL && !c->is_closing && !c->is_full && client_socket(c)->ready(); i++) {
        if (!read_conn(c))
          break;
      }
      if (!c->is_closing && c->send.len > 0)
        write_conn(c);
    }

#if MG_LIB_CLIENT
    const bool has_unsent = c->send.len > 0 || (c->tls != nullptr && tls_session(c)->has_unsent());
#else
    const bool has_unsent = c->send.len > 0;
#endif
    if (c->is_draining && !has_unsent)
      c->is_closing = 1;
    if (c->is_closing)
      close_conn(c);
  }
}

}  // extern "C"

#endif  // MG_ARCH == MG_ARCH_CUSTOM

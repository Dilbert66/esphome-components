#pragma once

// Interface between the network code in mongoose_esphome.cpp and the TLS client in mongoose_tls.cpp.
//
// The network code only uses these virtual methods. mg_tls_init() is the only link to the implementation, so the
// linker leaves out all TLS code when nothing calls it.

#include "mongoose.h"

#if MG_ARCH == MG_ARCH_CUSTOM && MG_LIB_CLIENT

/// Stored in mg_connection::tls.
struct MgTlsSession {
  virtual ~MgTlsSession() = default;
  /// Continue the handshake, and move data between the socket and the recv and send buffers of the connection.
  virtual void run(mg_connection *c) = 0;
  /// Whether encrypted data is still waiting to be sent.
  virtual bool has_unsent() const = 0;
};

#endif

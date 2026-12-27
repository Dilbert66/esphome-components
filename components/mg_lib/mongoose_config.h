#pragma once

// Mongoose settings for the platforms without a native socket API: ESP8266 and RP2040/RP2350.
// The network code is in mongoose_esphome.cpp. The ESP32 does not use these settings; the check is needed because
// ESPHome includes every header of a component in the generated main.cpp.
#ifndef USE_ESP32

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>

// Neither the BSD sockets nor the TCP/IP stack of mongoose: ESPHome's socket component is used instead.
#define MG_ENABLE_SOCKET 0
#define MG_ENABLE_TCPIP 0

// mg_millis() and mg_random() use ESPHome's functions. The fallbacks of mongoose are a 32 bit clock, which wraps
// after 49 days, and rand(), which is predictable.
#define MG_ENABLE_CUSTOM_MILLIS 1
#define MG_ENABLE_CUSTOM_RANDOM 1

#define MG_ENABLE_DIRLIST 0
#define MG_ENABLE_POSIX_FS 0
#define MG_PATH_MAX 64

#define MG_IO_SIZE 512
#define MG_DATA_SIZE 8

// Outgoing connections, with DNS and TLS. Set by __init__.py: RP2040 and RP2350 only. The ESP8266 has too little memory
// for TLS.
#ifndef MG_LIB_CLIENT
#define MG_LIB_CLIENT 0
#endif
#if MG_LIB_CLIENT
#define MG_TLS MG_TLS_CUSTOM  // mongoose_tls.cpp
#endif

// Largest request, or response from a server, that is collected in memory. The default of 3 MB would let one request
// use up the heap. A firmware upload is not affected, because it is written to flash as it arrives.
#ifndef MG_MAX_RECV_SIZE
#if MG_LIB_CLIENT
#define MG_MAX_RECV_SIZE 16384
#else
#define MG_MAX_RECV_SIZE 8192
#endif
#endif

// Open connections, without the listening socket. When all are in use, an idle one makes room for the next.
#ifndef MG_MAX_CONNECTIONS
#define MG_MAX_CONNECTIONS MG_LIB_MAX_CONNECTIONS  // set by __init__.py
#endif

// The ESP8266 keeps string constants in RAM, so the log messages of mongoose cost too much there.
#if defined(USE_ESP8266) && !defined(MG_ENABLE_LOG)
#define MG_ENABLE_LOG 0
#endif

#endif  // !USE_ESP32

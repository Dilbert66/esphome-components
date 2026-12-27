# mongoose web server library
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import __version__ as ESPHOME_VERSION
from esphome.core import CORE, Version
from esphome.types import ConfigType


def AUTO_LOAD() -> list[str]:
    # The ESP32 has a native socket API, which mongoose uses directly.
    return [] if CORE.is_esp32 else ["socket"]


# MG_MAX_CONNECTIONS in mongoose_config.h
MAX_CONNECTIONS = 5

# Connections that the device itself opens, for example to Telegram
MAX_OUTGOING_CONNECTIONS = 2


def _has_client() -> bool:
    """Whether outgoing connections are possible.

    The ESP32 does not need this, because mongoose supports them there itself. The ESP8266 has too little memory for
    TLS.
    ESPHome's sockets can connect to a server and receive UDP packets on the RP2040 since 2026.11.
    """
    return CORE.is_rp2 and Version.parse(ESPHOME_VERSION) >= Version.parse("2026.11.0")


def _consume_sockets(config: ConfigType) -> ConfigType:
    """Reserve the connections and the listening socket.

    The RP2040 has fixed size pools for both. A closed connection keeps its place until the other side has confirmed
    it, so the pool must be larger than the number of open connections; the components that use mg_lib add theirs.
    """
    if not CORE.is_esp32:
        from esphome.components import socket

        socket.consume_sockets(MAX_CONNECTIONS, "mg_lib")(config)
        socket.consume_sockets(1, "mg_lib", socket.SocketType.TCP_LISTEN)(config)
        if _has_client():
            socket.consume_sockets(MAX_OUTGOING_CONNECTIONS, "mg_lib")(config)
            socket.consume_sockets(1, "mg_lib", socket.SocketType.UDP)(config)  # DNS
    return config


CONFIG_SCHEMA = cv.All(cv.Schema({}), _consume_sockets)


def FILTER_SOURCE_FILES() -> list[str]:
    return ["mongoose_esphome.cpp", "mongoose_tls.cpp"] if CORE.is_esp32 else []


async def to_code(config: ConfigType) -> None:
    if CORE.is_esp32:
        cg.add_build_flag("-DMG_ARCH=MG_ARCH_ESP32")
        cg.add_build_flag("-DMG_TLS=MG_TLS_MBED")
        cg.add_build_flag("-DMG_IO_SIZE=512")
        if Version.parse(ESPHOME_VERSION) >= Version.parse("2026.10.0"):
            from esphome.components.esp32 import require_mbedtls_tls

            require_mbedtls_tls()
    else:
        # Settings in mongoose_config.h, network code in mongoose_esphome.cpp
        cg.add_build_flag("-DMG_ARCH=MG_ARCH_CUSTOM")
        if _has_client():
            cg.add_build_flag("-DMG_LIB_CLIENT=1")

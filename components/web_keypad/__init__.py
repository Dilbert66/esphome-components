"""Web server with an alarm keypad page, for the DSC and Vista alarm panel components."""

import gzip
import hashlib
import json
import logging
import os
import re

import requests
import yaml

import esphome.codegen as cg
from esphome.components.logger import request_log_listener
import esphome.config_validation as cv
from esphome.const import (
    CONF_AUTH,
    CONF_CSS_INCLUDE,
    CONF_CSS_URL,
    CONF_ENABLE_PRIVATE_NETWORK_ACCESS,
    CONF_ID,
    CONF_INCLUDE_INTERNAL,
    CONF_JS_INCLUDE,
    CONF_JS_URL,
    CONF_LOCAL,
    CONF_LOG,
    CONF_NAME,
    CONF_OTA,
    CONF_PASSWORD,
    CONF_PORT,
    CONF_USERNAME,
    CONF_VERSION,
    __version__ as ESPHOME_VERSION,
)
from esphome.core import CORE, Version, coroutine_with_priority
from esphome.helpers import fnv1a_32bit_hash
from esphome.types import ConfigType

_LOGGER = logging.getLogger(__name__)

DEPENDENCIES = ["network"]
AUTO_LOAD = ["json", "mg_lib"]

CONF_ALLOWED_ORIGINS = "allowed_origins"
CONF_CERTIFICATE = "certificate"
CONF_CERTIFICATE_KEY = "certificate_key"
CONF_CONFIG_LOCAL = "config_local"
CONF_CONFIG_URL = "config_url"
CONF_ENCRYPTION = "encryption"
CONF_IDLE_TIMEOUT = "idle_timeout"
CONF_JS_LOCAL = "js_local"
CONF_PARTITIONS = "partitions"
CONF_SERVICE_LAMBDA = "service_lambda"
CONF_SHOW_KEYPAD = "show_keypad"
CONF_SORTING_GROUP_ID = "sorting_group_id"
CONF_SORTING_GROUPS = "sorting_groups"
CONF_SORTING_WEIGHT = "sorting_weight"
CONF_STACK_SIZE = "stack_size"
CONF_WEB_KEYPAD = "web_keypad"
CONF_WEB_KEYPAD_ID = "web_keypad_id"

DEFAULT_SORTING_WEIGHT = 50
DOWNLOAD_TIMEOUT_SECONDS = 30
MAX_IDLE_TIMEOUT_SECONDS = 60

# Still accepted, so that existing configurations keep working, but the server does not use them.
OPTIONS_WITHOUT_EFFECT = (CONF_CERTIFICATE, CONF_CERTIFICATE_KEY, CONF_STACK_SIZE)

# The page for each version of the `version` option
DEFAULT_JS_URLS = {
    2: "https://dilbert66.github.io/js_files/www.js",
    3: "https://dilbert66.github.io/js_files/www_v3.js",
}

web_keypad_ns = cg.esphome_ns.namespace("web_keypad")
WebKeypad = web_keypad_ns.class_("WebServer", cg.Component)


# ----------------------------------------------------------------------------
# Configuration
# ----------------------------------------------------------------------------


def _set_default_urls(config: ConfigType) -> ConfigType:
    return {
        CONF_JS_LOCAL: "",
        CONF_CSS_URL: "",
        CONF_JS_URL: DEFAULT_JS_URLS[config[CONF_VERSION]],
        **config,
    }


def _validate_sorting_groups(config: ConfigType) -> ConfigType:
    if CONF_SORTING_GROUPS in config and config[CONF_VERSION] != 3:
        raise cv.Invalid(
            f"'{CONF_SORTING_GROUPS}' is only supported in 'web_keypad' version 3"
        )
    return config


def _validate_origin(value) -> str:
    """An address as browsers send it, `scheme://host[:port]`, or * for any website."""
    value = cv.string_strict(value)
    if value != "*" and not re.fullmatch(r"https?://[^/\s\"\\]+", value, re.IGNORECASE):
        raise cv.Invalid(
            f"'{value}' must look like 'https://example.com', without a path or slash at the end, or be '*'"
        )
    return value


def _validate_ota(config: ConfigType) -> ConfigType:
    # The code that writes the firmware is part of the ota component.
    if config[CONF_OTA]:
        cv.requires_component("ota")(config)
    return config


def _warn_options_without_effect(config: ConfigType) -> ConfigType:
    for option in OPTIONS_WITHOUT_EFFECT:
        if option in config:
            _LOGGER.warning("web_keypad: the option '%s' has no effect", option)
    return config


def _consume_sockets(config: ConfigType) -> ConfigType:
    """Reserve 1 listening socket and 2 for the connections of a browser (page and event stream)."""
    from esphome.components import socket

    socket.consume_sockets(3, "web_keypad")(config)
    return config


SORTING_GROUP_SCHEMA = {
    cv.Required(CONF_ID): cv.declare_id(cg.int_),
    cv.Required(CONF_NAME): cv.string,
    cv.Optional(CONF_SORTING_WEIGHT): cv.float_,
}

# Other components can add this to their entity schema, and then call add_entity_config().
WEBKEYPAD_SORTING_SCHEMA = cv.Schema(
    {
        cv.Optional(CONF_WEB_KEYPAD): cv.Schema(
            {
                cv.OnlyWith(CONF_WEB_KEYPAD_ID, "web_keypad"): cv.use_id(WebKeypad),
                cv.Optional(CONF_SORTING_WEIGHT): cv.All(
                    cv.requires_component("web_keypad"),
                    cv.float_,
                ),
                cv.Optional(CONF_SORTING_GROUP_ID): cv.All(
                    cv.requires_component("web_keypad"),
                    cv.use_id(cg.int_),
                ),
            }
        )
    }
)

AUTH_SCHEMA = cv.Schema(
    {
        cv.Required(CONF_USERNAME): cv.All(cv.string_strict, cv.Length(min=1)),
        cv.Required(CONF_PASSWORD): cv.All(cv.string_strict, cv.Length(min=1)),
        cv.Optional(CONF_ENCRYPTION, default=False): cv.boolean,
    }
)

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(WebKeypad),
            cv.Optional(CONF_PORT, default=80): cv.port,
            cv.Optional(CONF_VERSION, default=3): cv.one_of(2, 3, int=True),
            cv.Optional(CONF_AUTH): AUTH_SCHEMA,
            # Other websites that may send requests to the device. All others are refused.
            cv.Optional(CONF_ALLOWED_ORIGINS): cv.ensure_list(_validate_origin),
            # Close a connection after this time without use; 0s: never. The default depends on the chip.
            cv.Optional(CONF_IDLE_TIMEOUT): cv.All(
                cv.positive_time_period_milliseconds,
                cv.Range(max=cv.TimePeriod(seconds=MAX_IDLE_TIMEOUT_SECONDS)),
            ),
            # Page: js_local replaces the page that is otherwise downloaded from js_url while compiling. With
            # `local: false` the browser loads it from js_url instead.
            cv.Optional(CONF_CSS_URL): cv.string,
            cv.Optional(CONF_CSS_INCLUDE): cv.file_,
            cv.Optional(CONF_JS_URL): cv.string,
            cv.Optional(CONF_JS_INCLUDE): cv.file_,
            cv.Optional(CONF_JS_LOCAL): cv.string,
            cv.Optional(CONF_LOCAL, default=True): cv.boolean,
            cv.Optional(CONF_ENABLE_PRIVATE_NETWORK_ACCESS, default=True): cv.boolean,
            # Keypad layout, from a file or a URL
            cv.Optional(CONF_CONFIG_LOCAL): cv.file_,
            cv.Optional(CONF_CONFIG_URL): cv.string,
            cv.Optional(CONF_SHOW_KEYPAD, default=True): cv.boolean,
            cv.Optional(CONF_PARTITIONS): cv.int_,
            cv.Optional(CONF_SERVICE_LAMBDA): cv.lambda_,
            # Page contents
            cv.Optional(CONF_INCLUDE_INTERNAL, default=False): cv.boolean,
            cv.Optional(CONF_LOG, default=False): cv.boolean,
            cv.Optional(CONF_OTA, default=False): cv.boolean,
            cv.Optional(CONF_SORTING_GROUPS): cv.ensure_list(SORTING_GROUP_SCHEMA),
            # See OPTIONS_WITHOUT_EFFECT
            cv.Optional(CONF_CERTIFICATE): cv.string,
            cv.Optional(CONF_CERTIFICATE_KEY): cv.string,
            cv.Optional(CONF_STACK_SIZE): cv.int_,
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _set_default_urls,
    _validate_sorting_groups,
    _validate_ota,
    _warn_options_without_effect,
    _consume_sockets,
)


# ----------------------------------------------------------------------------
# Sorting
# ----------------------------------------------------------------------------


def _sorting_group_hash(group_id) -> int:
    """Number that identifies a sorting group. Always the same for an id, unlike Python's hash()."""
    return fnv1a_32bit_hash(str(group_id)) if group_id is not None else 0


async def add_entity_config(entity, config: ConfigType) -> None:
    """Set the position of an entity on the page, from its WEBKEYPAD_SORTING_SCHEMA options."""
    web_keypad = await cg.get_variable(config[CONF_WEB_KEYPAD_ID])
    cg.add_define("USE_WEBSERVER_SORTING")
    cg.add(
        web_keypad.add_entity_config(
            entity,
            config.get(CONF_SORTING_WEIGHT, DEFAULT_SORTING_WEIGHT),
            _sorting_group_hash(config.get(CONF_SORTING_GROUP_ID)),
        )
    )


# ----------------------------------------------------------------------------
# Resources stored in flash
# ----------------------------------------------------------------------------


def _read_file(path) -> str:
    with open(CORE.relative_config_path(path), encoding="utf-8") as file:
        return file.read()


def _download(url: str) -> str:
    response = requests.get(url, timeout=DOWNLOAD_TIMEOUT_SECONDS)
    # Without this check an error page would end up in the firmware.
    response.raise_for_status()
    return response.text


def _add_resource(name: str, content: str, compress: bool = True) -> None:
    """Add the constants ESPHOME_WEBKEYPAD_<name> and ESPHOME_WEBKEYPAD_<name>_SIZE to the firmware."""
    data = content.encode("utf-8")
    if compress:
        # A fixed time gives the same bytes on every run, which avoids needless rebuilds.
        data = gzip.compress(data, mtime=0)
    data_as_int = ", ".join(str(x) for x in data)
    symbol = f"ESPHOME_WEBKEYPAD_{name}"
    cg.add_global(
        cg.RawExpression(
            f"const uint8_t {symbol}[{len(data)}] PROGMEM = {{{data_as_int}}}"
        )
    )
    cg.add_global(cg.RawExpression(f"const size_t {symbol}_SIZE = {len(data)}"))


def _get_embedded_js(config: ConfigType) -> str | None:
    """The script to store on the device, or None when the browser loads it from js_url."""
    if config[CONF_JS_LOCAL]:
        return _read_file(config[CONF_JS_LOCAL])
    if CONF_JS_INCLUDE in config:
        return _read_file(config[CONF_JS_INCLUDE])
    if config[CONF_JS_URL] and config[CONF_LOCAL]:
        return _download(config[CONF_JS_URL])
    return None


def _get_keypad_config(config: ConfigType) -> str | None:
    """The keypad layout as YAML, if any is configured."""
    if CONF_CONFIG_LOCAL in config:
        return _read_file(config[CONF_CONFIG_LOCAL])
    if config.get(CONF_CONFIG_URL):
        return _download(config[CONF_CONFIG_URL])
    return None


def _resource_url(path: str, content: str) -> str:
    """URL that changes with the content, because browsers keep the file as long as the URL stays the same."""
    return f"{path}?v={hashlib.sha256(content.encode('utf-8')).hexdigest()[:12]}"


def _build_index_html(
    config: ConfigType, embedded_js: str | None, embedded_css: str | None
) -> str:
    html = "<!DOCTYPE html><html><head><meta charset=UTF-8><link rel=icon href=data:>"
    if embedded_css is not None:
        html += f'<link rel=stylesheet href="{_resource_url("/0.css", embedded_css)}">'
    if config[CONF_CSS_URL]:
        html += f'<link rel=stylesheet href="{config[CONF_CSS_URL]}">'
    html += "</head><body><esp-app></esp-app>"
    if embedded_js is not None:
        html += f'<script src="{_resource_url("/0.js", embedded_js)}"></script>'
    if config[CONF_JS_URL] and not config[CONF_LOCAL] and not config[CONF_JS_LOCAL]:
        html += f'<script src="{config[CONF_JS_URL]}"></script>'
    html += "</body></html>"
    return html


# ----------------------------------------------------------------------------
# Code generation
# ----------------------------------------------------------------------------


def _remove_old_mongoose_source() -> None:
    """Older versions of this component copied mongoose.c into the build folder; mg_lib provides it now."""
    path = CORE.relative_build_path("src/mongoose.c")
    if os.path.isfile(path):
        os.remove(path)


@coroutine_with_priority(40.0)
async def to_code(config: ConfigType) -> None:
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)

    # Makes the entities report their changes to the server
    if Version.parse(ESPHOME_VERSION) < Version.parse("2026.10.0"):
        CORE.register_controller()
    else:
        CORE.register_controller(var)

    cg.add_define("USE_WEBKEYPAD")
    cg.add_define("USE_WEBKEYPAD_PORT", config[CONF_PORT])
    cg.add_define("USE_WEBKEYPAD_VERSION", config[CONF_VERSION])

    cg.add(var.set_port(config[CONF_PORT]))
    cg.add(var.set_allow_ota(config[CONF_OTA]))
    cg.add(var.set_expose_log(config[CONF_LOG]))
    cg.add(var.set_show_keypad(config[CONF_SHOW_KEYPAD]))
    cg.add(var.set_include_internal(config[CONF_INCLUDE_INTERNAL]))
    if CONF_PARTITIONS in config:
        cg.add(var.set_partitions(config[CONF_PARTITIONS]))
    if config[CONF_LOG]:
        request_log_listener()
    if config[CONF_OTA]:
        cg.add_define("USE_WEBKEYPAD_OTA")
    if config[CONF_ENABLE_PRIVATE_NETWORK_ACCESS]:
        cg.add_define("USE_WEBKEYPAD_PRIVATE_NETWORK_ACCESS")

    if CONF_IDLE_TIMEOUT in config:
        cg.add_define(
            "WEB_KEYPAD_IDLE_TIMEOUT_MS", config[CONF_IDLE_TIMEOUT].total_milliseconds
        )
    if origins := config.get(CONF_ALLOWED_ORIGINS):
        if "*" in origins:
            cg.add_define("USE_WEBKEYPAD_ALLOW_ANY_ORIGIN")
        else:
            # The items of a C++ list
            cg.add_define(
                "USE_WEBKEYPAD_ALLOWED_ORIGINS",
                cg.RawExpression(", ".join(f'"{origin}"' for origin in origins)),
            )

    if (lambda_config := config.get(CONF_SERVICE_LAMBDA)) is not None:
        lambda_ = await cg.process_lambda(
            lambda_config,
            [(cg.std_string, "keys"), (cg.uint8, "partition")],
            return_type=None,
        )
        cg.add(var.set_service_lambda(lambda_))

    if (auth := config.get(CONF_AUTH)) is not None:
        if auth[CONF_ENCRYPTION]:
            cg.add_define("USE_WEBKEYPAD_ENCRYPTION")
        cg.add(
            var.set_auth(
                auth[CONF_USERNAME], auth[CONF_PASSWORD], auth[CONF_ENCRYPTION]
            )
        )

    embedded_js = _get_embedded_js(config)
    embedded_css = (
        _read_file(config[CONF_CSS_INCLUDE]) if CONF_CSS_INCLUDE in config else None
    )
    # The index page is so short that compressing it gains nothing.
    _add_resource(
        "INDEX_HTML",
        _build_index_html(config, embedded_js, embedded_css),
        compress=False,
    )
    if embedded_js is not None:
        cg.add_define("USE_WEBKEYPAD_JS_INCLUDE")
        _add_resource("JS_INCLUDE", embedded_js)
    if embedded_css is not None:
        cg.add_define("USE_WEBKEYPAD_CSS_INCLUDE")
        _add_resource("CSS_INCLUDE", embedded_css)
    if (keypad_config := _get_keypad_config(config)) is not None:
        cg.add_define("USE_WEBKEYPAD_CONFIG_INCLUDE")
        # Sent as part of an event, so it can't be compressed.
        _add_resource(
            "CONFIG_INCLUDE", json.dumps(yaml.safe_load(keypad_config)), compress=False
        )

    if (sorting_groups := config.get(CONF_SORTING_GROUPS)) is not None:
        cg.add_define("USE_WEBSERVER_SORTING")
        for group in sorting_groups:
            cg.add(
                var.add_sorting_group(
                    _sorting_group_hash(group[CONF_ID]),
                    group[CONF_NAME],
                    group.get(CONF_SORTING_WEIGHT, DEFAULT_SORTING_WEIGHT),
                )
            )

    _remove_old_mongoose_source()

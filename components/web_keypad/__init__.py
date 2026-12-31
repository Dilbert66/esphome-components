"""Web server with an alarm keypad page, for the DSC and Vista alarm panel components."""

import gzip
import hashlib
import hmac
import json
import logging
import os
import re
import secrets
import string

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
    CONF_PLATFORM,
    CONF_PORT,
    CONF_USERNAME,
    CONF_VERSION,
    __version__ as ESPHOME_VERSION,
)
from esphome.core import CORE, CoroPriority, Version, coroutine_with_priority
from esphome.helpers import fnv1a_32bit_hash
from esphome.types import ConfigType

_LOGGER = logging.getLogger(__name__)

DEPENDENCIES = ["network"]
AUTO_LOAD = ["json", "mg_lib"]

# Counters in CORE.data
KEY_SORTING_ENTRIES = "web_keypad_sorting_entries"
KEY_SORTING_GROUPS = "web_keypad_sorting_groups"

CONF_ALLOWED_ORIGINS = "allowed_origins"
CONF_AUTO_SORT = "auto_sort"
CONF_CERTIFICATE = "certificate"
CONF_CERTIFICATE_KEY = "certificate_key"
CONF_CONFIG_LOCAL = "config_local"
CONF_CONFIG_URL = "config_url"
CONF_ENCRYPTION = "encryption"
CONF_ID_CODE = "id_code"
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

# The keys for the encryption are made with PBKDF2. The many rounds make it slow to guess the password from recorded
# traffic. Only the browser and this script do this calculation, not the device.
LOGIN_METHOD = "pbkdf2-sha256"  # also in the script of each page that supports it
LOGIN_ROUNDS = 600000
OLD_LOGIN_SALT = "77992288"  # part of the method of older pages, must not change
# In the script of each page that numbers its encrypted messages
SENDS_SEQUENCE = re.compile(r'"seq\\?":')

MIN_PASSWORD_LENGTH = 8
GOOD_PASSWORD_LENGTH = 12
# Compared without the digits and symbols around them
COMMON_PASSWORDS = {
    *("abc", "abcd", "abcdef", "access", "admin", "administrator", "alarm", "alarmpanel", "alarmsystem", "alexa"),
    *("asdf", "asdfgh", "asdfghjkl", "baseball", "batman", "changeme", "computer", "default", "dragon", "dsc"),
    *("dscalarm", "esphome", "family", "football", "guest", "hello", "home", "homeassistant", "honeywell", "house"),
    *("iloveyou", "internet", "keypad", "letmein", "login", "master", "monkey", "mypassword", "pass", "passw"),
    *("password", "passwort", "princess", "qwerty", "qwertyuiop", "root", "secret", "security", "shadow", "smarthome"),
    *("starwars", "sunshine", "superman", "system", "test", "trustno", "user", "vista", "vistaalarm", "welcome"),
    *("whatever", "wifi", "zxcvbn", "zxcvbnm"),
}

# Still accepted, so that existing configurations keep working, but the server does not use them.
OPTIONS_WITHOUT_EFFECT = (CONF_CERTIFICATE, CONF_CERTIFICATE_KEY, CONF_STACK_SIZE)

# For `auto_sort`: the components with alarm sensors, and the order of their id codes on the page. The codes of the
# partitions are without the partition number.
ALARM_PLATFORMS = ("dsc_alarm_panel", "vista_alarm_panel", "dsc_classic_alarm_panel", "vista20se")
PARTITION_CODES = [
    *("ss", "ps", "msg", "ln1", "ln2", "rdy", "arm", "arma", "arms", "armi", "armn", "al", "alm", "fa", "fire"),
    *("tr", "trbl", "byp", "chm", "za", "user", "kp", "bp"),
]
PANEL_CODES = ["ss", "tr", "tr_msg", "ac", "bat", "zs", "evt", "lrr", "rf", "kb"]
FIRST_AUTO_GROUP_WEIGHT = -4  # before the groups of the page itself, which start at -1
AUTO_GROUP_WEIGHT_STEP = 0.01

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


def _validate_sorting(config: ConfigType) -> ConfigType:
    if config[CONF_VERSION] == 3:
        return {CONF_AUTO_SORT: True, **config}
    if CONF_SORTING_GROUPS in config:
        raise cv.Invalid(
            f"'{CONF_SORTING_GROUPS}' is only supported in 'web_keypad' version 3"
        )
    if config.get(CONF_AUTO_SORT):
        raise cv.Invalid(f"'{CONF_AUTO_SORT}' is only supported in 'web_keypad' version 3")
    return {**config, CONF_AUTO_SORT: False}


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


def _is_easy_to_guess(password: str, username: str) -> bool:
    if len(password) < GOOD_PASSWORD_LENGTH or len(set(password)) < 5 or password.isdigit():
        return True
    # "P4ssword!2024" is as easy as "password"
    word = password.lower().strip(string.digits + string.punctuation + " ")
    word = word.translate(str.maketrans("013457@$", "oieastas"))
    return word in COMMON_PASSWORDS or word == username.lower()


def _generate_password() -> str:
    return "".join(secrets.choice(string.ascii_letters + string.digits) for _ in range(20))


def _check_password(auth: ConfigType) -> ConfigType:
    password = auth[CONF_PASSWORD]
    if len(password) < MIN_PASSWORD_LENGTH:
        raise cv.Invalid(
            f"The password must have at least {MIN_PASSWORD_LENGTH} characters. A generated one is the safest, for "
            f'example "{_generate_password()}"',
            path=[CONF_PASSWORD],
        )
    if _is_easy_to_guess(password, auth[CONF_USERNAME]):
        _LOGGER.warning(
            "web_keypad: the password is easy to guess for someone on your network. Use at least %d characters and no "
            'common words. A generated one is the safest, for example "%s"',
            GOOD_PASSWORD_LENGTH,
            _generate_password(),
        )
    return auth


def _warn_unprotected(config: ConfigType) -> ConfigType:
    if CONF_AUTH not in config:
        _LOGGER.warning(
            "web_keypad: there is no login, so anyone on your network can use the keypad. Add 'auth' with "
            "'encryption: true'"
        )
    elif not config[CONF_AUTH][CONF_ENCRYPTION]:
        _LOGGER.warning(
            "web_keypad: without encryption, others on your network can read the codes you type. Set "
            "'encryption: true' under 'auth', unless you need to send commands by URL"
        )
    if config[CONF_OTA]:
        # Also with encryption: the upload is a plain HTTP request, and the image holds all of these as they are
        _LOGGER.warning(
            "web_keypad: with 'ota: true', firmware that you upload on the page is not encrypted. It contains your "
            "Wi-Fi and login passwords, so others on your network can read them during an upload"
        )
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

AUTH_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.Required(CONF_USERNAME): cv.All(cv.string_strict, cv.Length(min=1)),
            cv.Required(CONF_PASSWORD): cv.string_strict,
            cv.Optional(CONF_ENCRYPTION, default=False): cv.boolean,
        }
    ),
    _check_password,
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
            # Group and sort the alarm sensors by their id codes. On by default with version 3.
            cv.Optional(CONF_AUTO_SORT): cv.boolean,
            cv.Optional(CONF_SORTING_GROUPS): cv.ensure_list(SORTING_GROUP_SCHEMA),
            # See OPTIONS_WITHOUT_EFFECT
            cv.Optional(CONF_CERTIFICATE): cv.string,
            cv.Optional(CONF_CERTIFICATE_KEY): cv.string,
            cv.Optional(CONF_STACK_SIZE): cv.int_,
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _set_default_urls,
    _validate_sorting,
    _validate_ota,
    _warn_unprotected,
    _warn_options_without_effect,
    _consume_sockets,
)


# ----------------------------------------------------------------------------
# Sorting
# ----------------------------------------------------------------------------


def _sorting_group_hash(group_id) -> int:
    """Number that identifies a sorting group. Always the same for an id, unlike Python's hash()."""
    return fnv1a_32bit_hash(str(group_id)) if group_id is not None else 0


def _add_sorting_group(web_keypad, group_id, name: str, weight: float) -> None:
    CORE.data[KEY_SORTING_GROUPS] = CORE.data.get(KEY_SORTING_GROUPS, 0) + 1
    cg.add(web_keypad.add_sorting_group(_sorting_group_hash(group_id), name, weight))


def _add_sorting_entry(web_keypad, entity, weight: float, group_id) -> None:
    CORE.data[KEY_SORTING_ENTRIES] = CORE.data.get(KEY_SORTING_ENTRIES, 0) + 1
    cg.add(web_keypad.add_entity_config(entity, weight, _sorting_group_hash(group_id)))


@coroutine_with_priority(CoroPriority.FINAL)
async def _add_sorting_sizes() -> None:
    """Set the sizes of the sorting lists, once everything has been added to them."""
    cg.add_define("WEBKEYPAD_SORTING_GROUPS", CORE.data.get(KEY_SORTING_GROUPS, 0))
    cg.add_define("WEBKEYPAD_SORTING_ENTRIES", CORE.data.get(KEY_SORTING_ENTRIES, 0))


def _auto_position(code: str) -> tuple[str, float] | None:
    """The id of the group and the weight for the id code of an alarm sensor."""
    if match := re.fullmatch(r"z(\d+)", code):
        return "zones", int(match[1])
    if match := re.fullmatch(r"r(\d+)", code):
        return "relays", int(match[1])
    if code in PANEL_CODES:
        return "panel", PANEL_CODES.index(code)
    if (match := re.fullmatch(r"(\w+)_(\d+)", code)) and match[1] in PARTITION_CODES:
        return f"partition{int(match[2])}", PARTITION_CODES.index(match[1])
    return None


def _get_alarm_sensors() -> list[ConfigType]:
    """Only these surely have an id: some other platforms are a group of sensors without one."""
    return [
        sensor
        for domain in ("binary_sensor", "text_sensor")
        for sensor in CORE.config.get(domain, [])
        if sensor.get(CONF_PLATFORM) in ALARM_PLATFORMS
    ]


def _get_auto_positions() -> dict[str, tuple[str, float]]:
    """The group and weight of each alarm sensor, by the id of the sensor. Empty without `auto_sort`."""
    if not CORE.config[CONF_WEB_KEYPAD][CONF_AUTO_SORT]:
        return {}
    positions = {}
    for sensor in _get_alarm_sensors():
        sensor_id = sensor[CONF_ID].id
        if position := _auto_position(sensor.get(CONF_ID_CODE) or sensor_id):
            positions[sensor_id] = position
    return positions


def _get_auto_groups(positions: dict, sorting_groups: list[ConfigType]) -> list[tuple[str, str, float]]:
    """Id, name and weight of the groups that `auto_sort` needs and that are not in `sorting_groups`."""
    used = {group for group, _ in positions.values()}
    own_weights = {
        group[CONF_ID].id: group.get(CONF_SORTING_WEIGHT, DEFAULT_SORTING_WEIGHT) for group in sorting_groups
    }
    partitions = sorted(
        int(match[1]) for group in used | set(own_weights) if (match := re.fullmatch(r"partition(\d+)", group))
    )
    names = {
        "zones": "Zones",
        **{f"partition{number}": f"Partition {number}" for number in partitions},
        "panel": "Panel",
        "relays": "Relays",
    }
    groups = []
    weight = FIRST_AUTO_GROUP_WEIGHT
    for group_id, name in names.items():
        if group_id in own_weights:
            weight = own_weights[group_id]  # the next one comes right after it
        elif group_id in used:
            weight = round(weight + AUTO_GROUP_WEIGHT_STEP, 2)
            groups.append((group_id, name, weight))
    return groups


async def _add_auto_sorting(web_keypad, config: ConfigType) -> None:
    """Set the positions of the alarm sensors without sorting options of their own."""
    positions = _get_auto_positions()
    for group_id, name, weight in _get_auto_groups(positions, config.get(CONF_SORTING_GROUPS, [])):
        _add_sorting_group(web_keypad, group_id, name, weight)
    for sensor in _get_alarm_sensors():
        # Those with options of their own call add_entity_config()
        if (position := positions.get(sensor[CONF_ID].id)) and not sensor.get(CONF_WEB_KEYPAD):
            entity = await cg.get_variable(sensor[CONF_ID])
            group_id, weight = position
            _add_sorting_entry(web_keypad, entity, weight, group_id)


async def add_entity_config(entity, config: ConfigType) -> None:
    """Set the position of an entity on the page, from its WEBKEYPAD_SORTING_SCHEMA options.

    With `auto_sort`, an option that is not set gets the automatic value.
    """
    auto_group, auto_weight = _get_auto_positions().get(str(entity), (None, DEFAULT_SORTING_WEIGHT))
    web_keypad = await cg.get_variable(config[CONF_WEB_KEYPAD_ID])
    cg.add_define("USE_WEBSERVER_SORTING")
    _add_sorting_entry(
        web_keypad,
        entity,
        config.get(CONF_SORTING_WEIGHT, auto_weight),
        config.get(CONF_SORTING_GROUP_ID, auto_group),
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


def _add_resource(name: str, content: str | bytes, compress: bool = True) -> None:
    """Add the constants ESPHOME_WEBKEYPAD_<name> and ESPHOME_WEBKEYPAD_<name>_SIZE to the firmware."""
    data = content.encode("utf-8") if isinstance(content, str) else content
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
# Encryption keys
# ----------------------------------------------------------------------------


def _get_page_script(config: ConfigType, embedded_js: str | None) -> str:
    """The script of the page, to check what it supports. Empty if it could not be downloaded."""
    if embedded_js is not None:
        return embedded_js
    try:
        return _download(config[CONF_JS_URL])
    except requests.RequestException as err:
        _LOGGER.warning("web_keypad: could not check the page: %s", err)
        return ""


def _get_login_salt() -> str:
    """Random text, different for each device. Kept between builds, because with a new one everyone has to log in again."""
    path = os.path.join(str(CORE.data_dir), "web_keypad", f"{CORE.name}.salt")
    if os.path.isfile(path):
        with open(path, encoding="utf-8") as file:
            salt = file.read().strip()
        if re.fullmatch(r"[0-9a-f]{32}", salt):
            return salt
    salt = secrets.token_hex(16)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as file:
        file.write(salt)
    return salt


def _make_keys(secret: bytes) -> bytes:
    """The AES key, followed by the HMAC key."""
    return b"".join(
        hmac.digest(secret, purpose, "sha256") for purpose in (b"aeskey", b"hmackey")
    )


def _add_encryption(var, config: ConfigType, embedded_js: str | None) -> None:
    username, password = (
        config[CONF_AUTH][key].encode("utf-8") for key in (CONF_USERNAME, CONF_PASSWORD)
    )
    js = _get_page_script(config, embedded_js)
    # Older pages, like version 2, can't calculate the keys with LOGIN_METHOD
    if LOGIN_METHOD in js:
        salt = _get_login_salt()
        secret = hashlib.pbkdf2_hmac(
            "sha256", password, salt.encode() + username, LOGIN_ROUNDS
        )
        # Tells the page how to calculate the same keys
        login = {"method": LOGIN_METHOD, "salt": salt, "rounds": LOGIN_ROUNDS}
        cg.add_define("USE_WEBKEYPAD_LOGIN_INCLUDE")
        _add_resource("LOGIN_INCLUDE", json.dumps(login), compress=False)
    else:
        _LOGGER.warning(
            "web_keypad: this page only supports the older login, which makes it easier to guess the password from "
            "recorded traffic. Use the latest version 3 page if you can."
        )
        secret = username + OLD_LOGIN_SALT.encode() + password

    # The device refuses messages without a number, except with version 2, which doesn't send any. The script is what
    # counts, because js_url and js_local can be a page of another version.
    if not (SENDS_SEQUENCE.search(js) if js else config[CONF_VERSION] != 2):
        _LOGGER.warning(
            "web_keypad: with this page, someone on your network can record commands and send them again. Use the "
            "latest version 3 page if you can."
        )
        cg.add_define("USE_WEBKEYPAD_OPTIONAL_SEQUENCE")

    cg.add_define("USE_WEBKEYPAD_ENCRYPTION")
    _add_resource("KEYS", _make_keys(secret), compress=False)
    cg.add(var.set_encryption_keys(cg.RawExpression("ESPHOME_WEBKEYPAD_KEYS")))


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
        cg.add(var.set_auth(auth[CONF_USERNAME], auth[CONF_PASSWORD]))

    embedded_js = _get_embedded_js(config)
    if auth is not None and auth[CONF_ENCRYPTION]:
        _add_encryption(var, config, embedded_js)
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
        # Sent as part of an event, so it can't be compressed. No spaces, because it is copied to RAM as a whole.
        layout = json.dumps(yaml.safe_load(keypad_config), separators=(",", ":"))
        _add_resource("CONFIG_INCLUDE", layout, compress=False)

    if (sorting_groups := config.get(CONF_SORTING_GROUPS)) is not None:
        cg.add_define("USE_WEBSERVER_SORTING")
        for group in sorting_groups:
            _add_sorting_group(
                var, group[CONF_ID], group[CONF_NAME], group.get(CONF_SORTING_WEIGHT, DEFAULT_SORTING_WEIGHT)
            )

    if config[CONF_AUTO_SORT]:
        cg.add_define("USE_WEBSERVER_SORTING")
        # A job of its own, because it waits for the sensors
        CORE.add_job(_add_auto_sorting, var, config)
    CORE.add_job(_add_sorting_sizes)

    _remove_old_mongoose_source()

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID
from esphome.core import CORE
import re
import logging
from esphome.components.esp32 import add_idf_sdkconfig_option, include_builtin_idf_component

_LOGGER = logging.getLogger(__name__)
component_ns = cg.esphome_ns.namespace("alarm_panel")
AlarmComponent = component_ns.class_("DSCkeybushome", cg.PollingComponent)

# Version of the esphome-components repository. Keep it the same in dsc_alarm_panel and vista_alarm_panel.
# A release has the same number as its git tag. Work after a release has the next number with "-dev".
VERSION = "2027.1.0-dev"

# The code uses both sensor types, also when the configuration has none of one type
AUTO_LOAD = ["binary_sensor", "text_sensor"]
if CORE.is_esp32:
    AUTO_LOAD.append("ring_buffer")

CONF_ACCESSCODE = "accesscode"
CONF_MAXZONES = "maxzones"
CONF_USERCODES = "usercodes"
CONF_DEFAULTPARTITION = "defaultpartition"
CONF_DEBUGLEVEL = "dscdebuglevel"
CONF_READPIN = "dscreadpin"
CONF_WRITEPIN = "dscwritepin"
CONF_CLOCKPIN = "dscclockpin"
CONF_INVERT_WRITE = "invert_write"
CONF_EXPANDER1 = "expanderaddr1"
CONF_EXPANDER2 = "expanderaddr2"
CONF_DEBOUNCE = "debounce"
CONF_CLEAN = "clean_build"
CONF_AUTOPOPULATE = "autopopulate"
CONF_DETAILEDPARTITIONSTATE = "detailed_partition_state"
CONF_REFRESHTIME = "trouble_fetch_update_time"
CONF_TROUBLEFETCH = "trouble_fetch"
CONF_TROUBLEFETCHCMD = "trouble_fetch_cmd"
CONF_EVENTFORMAT = "event_format"
CONF_STACK_SIZE = "stack_size"
CONF_USE_ESP_IDF_TIMER = "use_esp_idf_timer"
CONF_TYPE_ID = "id_code"
CONF_PARTITION = "partition"
CONF_ALARM_ID = "alarm_id"
CONF_SORTING_GROUP_ID = "sorting_group_id"
CONF_SORTING_WEIGHT = "sorting_weight"
CONF_WEB_KEYPAD_ID = "web_keypad_id"
CONF_WEB_KEYPAD = "web_keypad"

BINARY_SENSOR_TYPE_ID_REGEX = r"^(tr|tr_\d+|bat|ac|rdy_\d+|arm_\d+|al_\d+|fa_\d+|chm_\d+|r\d+|z\d+)$"
BINARY_SENSOR_TYPE_ID_DESCRIPTION = (
    "tr, tr_<digits>, bat, ac, rdy_<digits>, arm_<digits>, al_<digits>, fa_<digits>, chm_<digits>, r<digits>, z<digits>"
)
TEXT_SENSOR_TYPE_ID_REGEX = r"^(ss|zs|tr_msg|evt|ps_\d+|msg_\d+|ln1_\d+|ln2_\d+|bp_\d+|za_\d+|user_\d+|kp_\d+|kb)$"
TEXT_SENSOR_TYPE_ID_DESCRIPTION = "ss, zs, tr_msg, evt, ps_<digits>, msg_<digits>, ln1_<digits>, ln2_<digits>, bp_<digits>, za_<digits>, user_<digits>, kp_<digits>, kb"

VALID_PINS = {
    "esp32": {
        "bidir": {0, 1, 2, 3, 4, 5, 12, 13, 14, 15, 17, 18, 19, 21, 22, 23, 25, 26, 27, 32, 33},
        "rx_only": {34, 35, 36, 39},
    },
    "esp8266": {
        "bidir": {0, 1, 2, 3, 4, 5, 12, 13, 14, 15},
        "rx_only": set(),
    },
    "rp2040": {
        "bidir": set(range(0, 22)) | {26, 27},
        "rx_only": set(),
    },
}


def _validate_pins_for_chip(rx_pin=False):
    def validator(value):
        value = cv.int_(value)
        if value == -1 or value == 255:
            return 255
        if CORE.is_esp32:
            chip = "esp32"
        elif CORE.is_esp8266:
            chip = "esp8266"
        elif CORE.is_rp2040:
            chip = "rp2040"
        else:
            return value

        pins = VALID_PINS[chip]
        valid = pins["bidir"] | pins["rx_only"] if rx_pin else pins["bidir"]

        if value not in valid:
            direction = "input" if rx_pin else "output"
            _LOGGER.warning(
                f"GPIO{value} is not a valid {direction} pin for {chip.upper()}. " f"Valid pins: {sorted(valid)}"
            )
        return value

    return validator


def _validate_default_partition(value):
    # The ESP8266 and RP2040 builds have 4 partitions
    return cv.int_range(min=1, max=8 if CORE.is_esp32 else 4)(value)


def _option_without_effect(name, validator):
    def validate(value):
        _LOGGER.warning("Option '%s' has no effect and can be removed.", name)
        return validator(value)

    return validate


CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(AlarmComponent),
        cv.Optional(CONF_ACCESSCODE, default=""): cv.string,
        cv.Optional(CONF_MAXZONES, default=32): cv.int_range(min=1, max=64),
        cv.Optional(CONF_USERCODES, default=""): cv.string,
        cv.Optional(CONF_DEFAULTPARTITION, default=1): _validate_default_partition,
        cv.Optional(CONF_DEBUGLEVEL, default=0): cv.int_range(min=0, max=4),
        cv.Optional(CONF_READPIN, default="255"): _validate_pins_for_chip(rx_pin=True),
        cv.Optional(CONF_WRITEPIN, default="255"): _validate_pins_for_chip(rx_pin=False),
        cv.Optional(CONF_CLOCKPIN, default="255"): _validate_pins_for_chip(rx_pin=True),
        cv.Optional(CONF_INVERT_WRITE, default="true"): cv.boolean,
        cv.Optional(CONF_EXPANDER1, default=0): cv.one_of(0, 9, 10, 11, 12, 13, 14, 16, int=True),
        cv.Optional(CONF_EXPANDER2, default=0): cv.one_of(0, 9, 10, 11, 12, 13, 14, 16, int=True),
        cv.Optional(CONF_REFRESHTIME): cv.int_,
        cv.Optional(CONF_TROUBLEFETCHCMD): cv.string,
        cv.Optional(CONF_TROUBLEFETCH): cv.boolean,
        cv.Optional(CONF_DETAILEDPARTITIONSTATE, default="false"): cv.boolean,
        cv.Optional(CONF_EVENTFORMAT, default="plain"): cv.one_of("json", "plain", lower=True),
        # These do nothing. They are still accepted, so that older yaml files keep working.
        cv.Optional(CONF_DEBOUNCE): _option_without_effect(CONF_DEBOUNCE, cv.boolean),
        cv.Optional(CONF_AUTOPOPULATE): _option_without_effect(CONF_AUTOPOPULATE, cv.boolean),
        cv.Optional(CONF_CLEAN): _option_without_effect(CONF_CLEAN, cv.boolean),
        cv.Optional(CONF_STACK_SIZE): _option_without_effect(CONF_STACK_SIZE, cv.int_),
        cv.Optional(CONF_USE_ESP_IDF_TIMER): _option_without_effect(CONF_USE_ESP_IDF_TIMER, cv.boolean),
    }
).extend(cv.polling_component_schema("16ms"))

web_keypad_ns = cg.esphome_ns.namespace("web_keypad")
WebKeypad = web_keypad_ns.class_("WebServer", cg.Component)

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


def _validate_id_code(value, is_binary_sensor=True):
    """Validate the type_id for binary or text sensors."""
    if is_binary_sensor:
        regex = BINARY_SENSOR_TYPE_ID_REGEX
        description = BINARY_SENSOR_TYPE_ID_DESCRIPTION
    else:
        regex = TEXT_SENSOR_TYPE_ID_REGEX
        description = TEXT_SENSOR_TYPE_ID_DESCRIPTION

    if not value or not re.fullmatch(regex, value):
        raise cv.Invalid(f"Invalid type_id '{value}'. Allowed formats: {description}")

    return value


ALARM_SENSOR_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_ALARM_ID): cv.use_id(AlarmComponent),
        cv.Optional(CONF_TYPE_ID, default=""): cv.Any(cv.string_strict, _validate_id_code),
        cv.Optional(CONF_PARTITION, default=0): cv.int_,
    }
)


async def to_code(config):
    if CORE.is_esp32:
        include_builtin_idf_component("esp_driver_gptimer")
        # Keeps the Keybus interrupts running while the flash is being written, such as when saving settings
        add_idf_sdkconfig_option("CONFIG_GPTIMER_CTRL_FUNC_IN_IRAM", True)
        add_idf_sdkconfig_option("CONFIG_GPTIMER_ISR_CACHE_SAFE", True)
    if config[CONF_EVENTFORMAT] == "json":
        cg.add_define("USE_JSON_EVENT")
    cg.add_define("USE_DSC_PANEL")
    cg.add_define("DSC_PANEL_VERSION", VERSION)
    if config[CONF_DETAILEDPARTITIONSTATE]:
        cg.add_define("DETAILED_PARTITION_STATE")
    if not config[CONF_EXPANDER1] and not config[CONF_EXPANDER2]:
        cg.add_define("DISABLE_EXPANDER")

    var = cg.new_Pvariable(
        config[CONF_ID], config[CONF_CLOCKPIN], config[CONF_READPIN], config[CONF_WRITEPIN], config[CONF_INVERT_WRITE]
    )
    if CONF_ACCESSCODE in config:
        cg.add(var.set_accessCode(config[CONF_ACCESSCODE]))
    if CONF_MAXZONES in config:
        cg.add(var.set_maxZones(config[CONF_MAXZONES]))
    if CONF_REFRESHTIME in config:
        cg.add(var.set_refresh_time(config[CONF_REFRESHTIME]))
    if CONF_TROUBLEFETCH in config:
        cg.add(var.set_trouble_fetch(config[CONF_TROUBLEFETCH]))
    if CONF_TROUBLEFETCHCMD in config:
        cg.add(var.set_trouble_fetch_cmd(config[CONF_TROUBLEFETCHCMD]))
    if CONF_USERCODES in config:
        cg.add(var.set_userCodes(config[CONF_USERCODES]))
    if CONF_DEFAULTPARTITION in config:
        cg.add(var.set_defaultPartition(config[CONF_DEFAULTPARTITION]))
    if CONF_DEBUGLEVEL in config:
        cg.add(var.set_debug(config[CONF_DEBUGLEVEL]))
    if CONF_EXPANDER1 in config:
        cg.add(var.set_expanderAddr(config[CONF_EXPANDER1]))
    if CONF_EXPANDER2 in config:
        cg.add(var.set_expanderAddr(config[CONF_EXPANDER2]))

    await cg.register_component(var, config)


async def setup_alarm_sensor(var, config, is_binary_sensor=True):
    """Set up custom properties for an alarm sensor"""
    paren = await cg.get_variable(config[CONF_ALARM_ID])
    if config.get(CONF_TYPE_ID):
        cg.add(paren.createSensorFromObj(var, config[CONF_PARTITION], config[CONF_TYPE_ID], is_binary_sensor))
    elif config[CONF_ID] and config[CONF_ID].is_manual:
        cg.add(paren.createSensorFromObj(var, config[CONF_PARTITION], config[CONF_ID].id, is_binary_sensor))
    if is_binary_sensor:
        cg.add(var.publish_state(False))
        cg.add(var.set_trigger_on_initial_state(True))
    else:
        cg.add(var.publish_state(" "))
    if web_keypad_config := config.get(CONF_WEB_KEYPAD):
        from esphome.components import web_keypad

        await web_keypad.add_entity_config(var, web_keypad_config)


def generate_validate_sensor_config(is_binary_sensor=True):
    """Generate a validation function for sensor configuration."""

    def validate_sensor_config(config):
        id_val = config.get(CONF_TYPE_ID) or config[CONF_ID].id
        _validate_id_code(id_val, is_binary_sensor)
        return config

    return validate_sensor_config

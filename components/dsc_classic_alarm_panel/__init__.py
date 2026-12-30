"""DSC Classic series (PC1500, PC1550, PC2550, PC3000) alarm panel."""

import re

from esphome import pins
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID
from esphome.core import CORE

# These all use the same C++ names
CONFLICTS_WITH = ["dsc_alarm_panel", "vista_alarm_panel"]
AUTO_LOAD = ["binary_sensor", "text_sensor"]
DEPENDENCIES = ["network"]

component_ns = cg.esphome_ns.namespace("alarm_panel")
AlarmComponent = component_ns.class_("DSCClassicPanel", cg.Component)

CONF_ACCESSCODE = "accesscode"
CONF_ALARM_ID = "alarm_id"
CONF_CLOCKPIN = "dscclockpin"
CONF_DEBUGLEVEL = "dscdebuglevel"
CONF_DETAILEDPARTITIONSTATE = "detailed_partition_state"
CONF_INVERT_WRITE = "invert_write"
CONF_PC16PIN = "dscpc16pin"
CONF_READPIN = "dscreadpin"
CONF_TYPE_ID = "id_code"
CONF_WRITEPIN = "dscwritepin"

NO_PIN = 255  # CLASSIC_NO_PIN

BINARY_SENSOR_IDS = r"tr|tr_1|rdy_1|arm_1|al_1|fa_1|z[1-9]|z1[0-6]"
BINARY_SENSOR_IDS_TEXT = "tr, tr_1, rdy_1, arm_1, al_1, fa_1, z1 to z16"
TEXT_SENSOR_IDS = r"ss|zs|ps_1|msg_1|ln1_1|ln2_1|bp_1|za_1|kp_1"
TEXT_SENSOR_IDS_TEXT = "ss, zs, ps_1, msg_1, ln1_1, ln2_1, bp_1, za_1, kp_1"


def _validate_access_code(value):
    value = cv.string_strict(value)
    if value and not re.fullmatch(r"\d{4}|\d{6}", value):
        # Don't show the code itself
        raise cv.Invalid("The access code must have 4 or 6 digits")
    return value


def _validate_different_pins(config):
    used = {}
    for key in (CONF_CLOCKPIN, CONF_READPIN, CONF_PC16PIN, CONF_WRITEPIN):
        if key not in config:
            continue
        pin = config[key]
        if pin in used:
            raise cv.Invalid(f"GPIO{pin} is already used for {used[pin]}", path=[key])
        used[pin] = key
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(AlarmComponent),
            cv.Required(CONF_CLOCKPIN): pins.internal_gpio_input_pin_number,
            cv.Required(CONF_READPIN): pins.internal_gpio_input_pin_number,
            cv.Required(CONF_PC16PIN): pins.internal_gpio_input_pin_number,
            # Without this the panel can only be read
            cv.Optional(CONF_WRITEPIN): pins.internal_gpio_output_pin_number,
            cv.Optional(CONF_INVERT_WRITE, default=True): cv.boolean,
            cv.Optional(CONF_ACCESSCODE, default=""): _validate_access_code,
            cv.Optional(CONF_DEBUGLEVEL, default=0): cv.int_range(min=0, max=4),
            cv.Optional(CONF_DETAILEDPARTITIONSTATE, default=False): cv.boolean,
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _validate_different_pins,
    cv.only_on(["esp32", "esp8266"]),
)


def alarm_sensor_schema(is_binary_sensor):
    """Options that the binary and text sensors of the panel have in common."""
    return cv.Schema(
        {
            cv.GenerateID(CONF_ALARM_ID): cv.use_id(AlarmComponent),
            cv.Optional(CONF_TYPE_ID): _validate_id_code(is_binary_sensor),
        }
    )


def _validate_id_code(is_binary_sensor):
    regex = BINARY_SENSOR_IDS if is_binary_sensor else TEXT_SENSOR_IDS
    text = BINARY_SENSOR_IDS_TEXT if is_binary_sensor else TEXT_SENSOR_IDS_TEXT

    def validator(value):
        value = cv.string_strict(value)
        if not re.fullmatch(regex, value):
            raise cv.Invalid(f"'{value}' is not a sensor of the DSC Classic. Use one of: {text}")
        return value

    return validator


def validate_sensor(is_binary_sensor):
    """The type of the sensor is told by id_code, or else by its id."""

    def validator(config):
        if CONF_TYPE_ID not in config:
            _validate_id_code(is_binary_sensor)(config[CONF_ID].id or "")
        return config

    return validator


async def register_alarm_sensor(var, config):
    paren = await cg.get_variable(config[CONF_ALARM_ID])
    cg.add(paren.addSensor(var, config.get(CONF_TYPE_ID) or config[CONF_ID].id))


async def to_code(config):
    if CORE.is_esp32:
        from esphome.components.esp32 import add_idf_sdkconfig_option, include_builtin_idf_component

        include_builtin_idf_component("esp_driver_gptimer")
        # Keeps the Keybus interrupts running while the flash is being written, such as when saving settings
        add_idf_sdkconfig_option("CONFIG_GPTIMER_CTRL_FUNC_IN_IRAM", True)
        add_idf_sdkconfig_option("CONFIG_GPTIMER_ISR_CACHE_SAFE", True)
    cg.add_define("USE_DSC_CLASSIC_PANEL")

    var = cg.new_Pvariable(
        config[CONF_ID],
        config[CONF_CLOCKPIN],
        config[CONF_READPIN],
        config[CONF_PC16PIN],
        config.get(CONF_WRITEPIN, NO_PIN),
        config[CONF_INVERT_WRITE],
    )
    cg.add(var.set_accessCode(config[CONF_ACCESSCODE]))
    cg.add(var.set_debug(config[CONF_DEBUGLEVEL]))
    cg.add(var.set_detailed_state(config[CONF_DETAILEDPARTITIONSTATE]))
    await cg.register_component(var, config)

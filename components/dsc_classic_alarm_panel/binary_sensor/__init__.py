import esphome.config_validation as cv
from esphome.components import binary_sensor

from .. import alarm_sensor_schema, register_alarm_sensor, validate_sensor

CONFIG_SCHEMA = cv.All(
    binary_sensor.binary_sensor_schema().extend(alarm_sensor_schema(True)).extend(cv.COMPONENT_SCHEMA),
    validate_sensor(True),
)


async def to_code(config):
    var = await binary_sensor.new_binary_sensor(config)
    await register_alarm_sensor(var, config)

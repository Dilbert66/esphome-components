#pragma once

#include "esphome/core/defines.h"

// The alarm panel component that is used together with web_keypad, if any. At most one of these is defined, because
// the panel components can't be combined.
//
// Each one must provide the following in the namespace esphome::alarm_panel:
//   - alarmPanelPtr: pointer to the panel, or nullptr if there is none yet. It has the method
//     alarm_keypress_partition(std::string keys, int32_t partition).
//   - get_id_type(const EntityBase *): the id code of a sensor, such as "ln1_1", or "" if it is not from the panel. The
//     keypad finds its display lines and lights by these codes.
#if defined(USE_DSC_PANEL)
#include "esphome/components/dsc_alarm_panel/dscAlarm.h"
#define USE_WEBKEYPAD_PANEL
#elif defined(USE_VISTA_PANEL)
#include "esphome/components/vista_alarm_panel/vistaalarm.h"
#define USE_WEBKEYPAD_PANEL
#elif defined(USE_DSC_CLASSIC_PANEL)
// https://github.com/Dilbert66/esphome-dscClassic
#include "esphome/components/dsc_classic_alarm_panel/dscClassicAlarm.h"
#define USE_WEBKEYPAD_PANEL
#elif defined(USE_VISTA20SE_PANEL)
// https://github.com/Dilbert66/esphome-vista20SE
#include "esphome/components/vista20se/vista20se.h"
#define USE_WEBKEYPAD_PANEL
#endif

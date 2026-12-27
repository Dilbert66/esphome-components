#pragma once

#include "esphome/core/component_iterator.h"

namespace esphome {
namespace web_keypad {

class WebServer;

/// Walks through all entities, one per loop, and sends each of them to the connected pages.
class ListEntitiesIterator : public ComponentIterator {
 public:
  explicit ListEntitiesIterator(WebServer *web_server) : web_server_(web_server) {}

  bool completed() const { return this->state_ == IteratorState::NONE; }

  // One callback per entity type in this build: on_sensor(), on_switch(), ...
#define ENTITY_TYPE_(type, singular, plural, count, upper) bool on_##singular(type *obj) override;
#define ENTITY_CONTROLLER_TYPE_(type, singular, plural, count, upper, callback) \
  ENTITY_TYPE_(type, singular, plural, count, upper)
#include "esphome/core/entity_types.h"
#undef ENTITY_TYPE_
#undef ENTITY_CONTROLLER_TYPE_

 protected:
  WebServer *web_server_;
};

}  // namespace web_keypad
}  // namespace esphome

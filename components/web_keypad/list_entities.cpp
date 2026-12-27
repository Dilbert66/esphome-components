#include "list_entities.h"

#include "web_server.h"

namespace esphome {
namespace web_keypad {

// Returning true moves the iterator on to the next entity.
#define ENTITY_TYPE_(type, singular, plural, count, upper) \
  bool ListEntitiesIterator::on_##singular(type *obj) { \
    this->web_server_->push_entity(obj, DETAIL_ALL); \
    return true; \
  }
#define ENTITY_CONTROLLER_TYPE_(type, singular, plural, count, upper, callback) \
  ENTITY_TYPE_(type, singular, plural, count, upper)
#include "esphome/core/entity_types.h"
#undef ENTITY_TYPE_
#undef ENTITY_CONTROLLER_TYPE_

}  // namespace web_keypad
}  // namespace esphome

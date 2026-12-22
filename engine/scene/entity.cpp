#include "scene/entity.h"

#include <algorithm>

namespace d3 {

bool Entity::has_tag(std::string_view tag) const {
  return std::find(tags.begin(), tags.end(), tag) != tags.end();
}

}  // namespace d3

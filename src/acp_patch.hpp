#pragma once

#include <optional>
#include <utility>

namespace mitten::acp {

// An ACP v2 patch field. An empty patch keeps the destination, an engaged empty value clears it, and an engaged
// value replaces it. Decoders decide how a malformed wire value maps onto this; see acp_patch_wire.hpp.
template <class T>
using Patch = std::optional<std::optional<T>>;

// Avoids `Patch<T>{std::nullopt}`, which builds an omitted patch rather than a clearing one.
template <class T>
Patch<T> clear_patch() {
  return Patch<T>{std::in_place};
}

template <class T>
void apply_patch(std::optional<T>& field, Patch<T> patch) {
  if (patch) field = std::move(*patch);
}

}  // namespace mitten::acp

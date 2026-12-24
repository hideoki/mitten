#pragma once

#include <expected>
#include <utility>

#include "acp_patch.hpp"
#include "json_rpc.hpp"

namespace mitten::acp::wire {

struct MalformedPatch {};

// Decodes a raw patch field: an omitted field yields an empty patch, `null` a clearing patch, and a value of type
// `T` a replacement. Any other value is malformed; the caller applies the schema's rule for it.
template <class T>
std::expected<Patch<T>, MalformedPatch> read_patch(const rpc::Raw& raw) {
  if (raw.str.empty()) return Patch<T>{};
  if (raw.str == "null") return clear_patch<T>();
  if (auto value = rpc::read<T>(raw.str)) return Patch<T>{std::move(*value)};
  return std::unexpected(MalformedPatch{});
}

}  // namespace mitten::acp::wire

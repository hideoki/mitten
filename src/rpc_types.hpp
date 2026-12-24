#pragma once

#include <concepts>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

namespace mitten::rpc {

using Id = std::variant<std::int64_t, std::string>;

struct Raw {
  Raw() = default;

  template <class T>
    requires(!std::same_as<std::remove_cvref_t<T>, Raw> && std::constructible_from<std::string, T>)
  Raw(T&& json) : str(std::forward<T>(json)) {}

  std::string str;
};

}  // namespace mitten::rpc

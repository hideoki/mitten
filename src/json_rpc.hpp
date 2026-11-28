#pragma once

#include <expected>
#include <glaze/json.hpp>
#include <glaze/util/key_transformers.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "rpc_types.hpp"

// Use Glaze's raw JSON path to retain the original lexeme.
template <>
struct glz::from<glz::JSON, mitten::rpc::Raw> {
  template <auto Opts>
  static void op(auto& value, auto& ctx, auto& it, auto end) {
    glz::raw_json raw;
    glz::from<glz::JSON, glz::raw_json>::op<Opts>(raw, ctx, it, end);
    if (!bool(ctx.error)) value.str = std::move(raw.str);
  }
};

template <>
struct glz::to<glz::JSON, mitten::rpc::Raw> {
  template <auto Opts, class Buffer>
  static void op(const auto& value, auto& ctx, Buffer&& buffer, auto& index) {
    glz::to<glz::JSON, glz::raw_json_view>::op<Opts>(glz::raw_json_view{value.str}, ctx, std::forward<Buffer>(buffer),
                                                     index);
  }
};

namespace mitten::rpc {

struct ReadOptions : glz::opts {
  bool validate_skipped = true;
  bool validate_trailing_whitespace = true;
};

struct Error {
  int code{};
  std::string message;
  std::optional<Raw> data{};
};

struct Incoming {
  std::string jsonrpc;
  std::optional<Id> id;
  std::optional<std::string> method;
  Raw params;
  Raw result;
  std::optional<Error> error;
};

template <class T>
std::expected<T, std::string> read(std::string_view json) {
  T value{};
  constexpr ReadOptions options{{.error_on_unknown_keys = false}};
  if (const auto error = glz::read<options>(value, json)) {
    // Glaze's formatted diagnostic includes the source JSON.
    return std::unexpected(glz::format_error(error.ec));
  }
  return value;
}

std::expected<Incoming, std::string> parse(std::string_view line);

template <class Params>
struct Request {
  std::string_view jsonrpc = "2.0";
  std::optional<Id> id;
  std::string_view method;
  Params params;
};

template <class Result>
struct Response {
  std::string_view jsonrpc = "2.0";
  Id id;
  Result result;
};

struct ErrorResponse {
  std::string_view jsonrpc = "2.0";
  Id id;
  Error error;
};

}  // namespace mitten::rpc

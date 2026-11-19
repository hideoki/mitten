#pragma once

#include <map>
#include <vector>

#include "json_rpc.hpp"

namespace mitten::acp_v1 {

using FormValue = std::variant<std::string, std::int64_t, double, bool, std::vector<std::string>>;
using FormValues = std::map<std::string, FormValue, std::less<>>;

struct FormChoice {
  std::string value;
  std::string title;
};

template <class T>
struct FormRange {
  std::optional<T> minimum;
  std::optional<T> maximum;

  bool contains(T value) const { return (!minimum || value >= *minimum) && (!maximum || value <= *maximum); }
};

struct FormField {
  enum class Type { Text, Number, Integer, Boolean, Select, MultiSelect };
  std::string name;
  std::string title;
  std::string description;
  Type type;
  bool required;
  std::vector<FormChoice> choices;
  std::optional<FormValue> initial{};
  std::optional<std::string> format{};
  std::optional<std::size_t> min_count{};
  std::optional<std::size_t> max_count{};
  FormRange<double> numbers{};
  FormRange<std::int64_t> integers{};
};

struct ElicitationForm {
  std::string message;
  std::vector<FormField> fields;
};

enum class FormAction { Accept, Decline, Cancel };

std::expected<std::vector<FormField>, std::string> read_form_schema(std::string_view json);
std::optional<FormValue> read_form_value(FormField::Type type, std::string_view json);
bool valid_form_value(const FormField& field, const FormValue& value);
std::expected<void, std::string> validate_form(const ElicitationForm& form, const FormValues& values);

}  // namespace mitten::acp_v1

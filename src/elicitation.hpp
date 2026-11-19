#pragma once

#include <map>
#include <vector>

#include "json_rpc.hpp"

namespace mitten::acp_v1 {

using FormValue = std::variant<std::string, double, bool, std::vector<std::string>>;
using FormValues = std::map<std::string, FormValue, std::less<>>;

struct FormChoice {
  std::string value;
  std::string title;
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
  std::optional<double> minimum{};
  std::optional<double> maximum{};
};

struct ElicitationForm {
  std::string message;
  std::vector<FormField> fields;
};

enum class FormAction { Accept, Decline, Cancel };

std::expected<std::vector<FormField>, std::string> read_form_schema(std::string_view json);
bool valid_form_value(const FormField& field, const FormValue& value);
std::expected<void, std::string> validate_form(const ElicitationForm& form, const FormValues& values);

}  // namespace mitten::acp_v1

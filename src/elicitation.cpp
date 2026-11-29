#include "elicitation.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <format>
#include <set>
#include <span>

#include "json_rpc.hpp"

namespace mitten::acp_v1::form_wire {

struct Choice {
  std::optional<std::string> value;
  std::optional<std::string> title;
};

struct Choices {
  std::optional<std::string> type;
  std::optional<std::vector<std::string>> values;
  std::optional<std::vector<Choice>> one_of;
  std::optional<std::vector<Choice>> any_of;
};

struct Field {
  std::string type;
  std::optional<std::string> title;
  std::optional<std::string> description;
  std::optional<rpc::Raw> initial;
  std::optional<std::string> format;
  std::optional<std::size_t> min_length;
  std::optional<std::size_t> max_length;
  std::optional<std::size_t> min_items;
  std::optional<std::size_t> max_items;
  std::optional<std::vector<std::string>> values;
  std::optional<std::vector<Choice>> one_of;
  std::optional<Choices> items;
  bool write_only = false;
};

struct Schema {
  std::string type = "object";
  std::map<std::string, rpc::Raw, std::less<>> properties;
  std::optional<std::vector<std::string>> required;
};

}  // namespace mitten::acp_v1::form_wire

template <>
struct glz::meta<mitten::acp_v1::form_wire::Choice> {
  using T = mitten::acp_v1::form_wire::Choice;
  static constexpr auto value = glz::object("const", &T::value, "title", &T::title);
};

template <>
struct glz::meta<mitten::acp_v1::form_wire::Choices> {
  using T = mitten::acp_v1::form_wire::Choices;
  static constexpr auto value =
      glz::object("type", &T::type, "enum", &T::values, "oneOf", &T::one_of, "anyOf", &T::any_of);
};

template <>
struct glz::meta<mitten::acp_v1::form_wire::Field> {
  using T = mitten::acp_v1::form_wire::Field;
  static constexpr auto value = glz::object(
      "type", &T::type, "title", &T::title, "description", &T::description, "default", &T::initial, "format",
      &T::format, "minLength", &T::min_length, "maxLength", &T::max_length, "minItems", &T::min_items, "maxItems",
      &T::max_items, "enum", &T::values, "oneOf", &T::one_of, "items", &T::items, "writeOnly", &T::write_only);
};

namespace mitten::acp_v1 {
namespace {

using Type = FormField::Type;

bool digit(char c) { return c >= '0' && c <= '9'; }

int decimal(std::string_view text) {
  int number = 0;
  for (const char c : text) {
    if (!digit(c)) return -1;
    number = number * 10 + (c - '0');
  }
  return number;
}

bool valid_date(std::string_view text) {
  if (text.size() != 10 || text[4] != '-' || text[7] != '-') return false;
  const int year = decimal(text.substr(0, 4));
  const int month = decimal(text.substr(5, 2));
  const int day = decimal(text.substr(8, 2));
  if (year < 0 || month < 1 || day < 1) return false;
  return (std::chrono::year(year) / month / day).ok();
}

bool valid_time(std::string_view text) {
  if (text.size() < 9 || text[2] != ':' || text[5] != ':') return false;
  const int hour = decimal(text.substr(0, 2));
  const int minute = decimal(text.substr(3, 2));
  const int second = decimal(text.substr(6, 2));
  if (hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 60) return false;

  text.remove_prefix(8);
  if (text.starts_with('.')) {
    text.remove_prefix(1);
    const auto end = std::ranges::find_if_not(text, digit);
    if (end == text.begin()) return false;
    text.remove_prefix(end - text.begin());
  }
  if (text == "Z" || text == "z") return true;
  if (text.size() != 6 || (text[0] != '+' && text[0] != '-') || text[3] != ':') return false;
  const int zone_hour = decimal(text.substr(1, 2));
  const int zone_minute = decimal(text.substr(4, 2));
  return zone_hour >= 0 && zone_hour <= 23 && zone_minute >= 0 && zone_minute <= 59;
}

bool matches_format(const std::optional<std::string>& format, const std::string& value) {
  if (!format) return true;
  if (*format == "email") {
    const auto at = value.find('@');
    return at != std::string::npos && at > 0 && at + 1 < value.size() && value.find('@', at + 1) == std::string::npos &&
           value.find_first_of(" \r\n\t") == std::string::npos;
  }
  if (*format == "uri") {
    const auto colon = value.find(':');
    const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    return colon != std::string::npos && colon > 0 && colon + 1 < value.size() && letter(value.front()) &&
           value.find_first_of(" \r\n\t") == std::string::npos &&
           std::ranges::all_of(std::string_view(value).substr(1, colon - 1),
                               [&](char c) { return letter(c) || digit(c) || std::string_view{"+.-"}.contains(c); });
  }
  if (*format == "date") {
    return valid_date(value);
  }
  if (*format == "date-time") {
    const std::string_view text(value);
    return text.size() > 11 && (text[10] == 'T' || text[10] == 't') && valid_date(text.substr(0, 10)) &&
           valid_time(text.substr(11));
  }
  return true;
}

bool choice_values(FormField& target, const std::optional<std::vector<std::string>>& values,
                   const std::optional<std::vector<form_wire::Choice>>& titled) {
  if (values && titled) return false;
  if (values) {
    for (const auto& value : *values) target.choices.push_back({value, value});
  }
  if (titled) {
    for (const auto& item : *titled) {
      if (!item.value || !item.title) return false;
      target.choices.push_back({*item.value, *item.title});
    }
  }
  std::set<std::string_view> seen;
  return !target.choices.empty() &&
         std::ranges::all_of(target.choices, [&](const auto& choice) { return seen.insert(choice.value).second; });
}

template <class T>
bool read_range(std::string_view json, FormRange<T>& range) {
  auto parsed = rpc::read<FormRange<T>>(json);
  if (!parsed || (parsed->minimum && parsed->maximum && *parsed->minimum > *parsed->maximum)) return false;
  range = *parsed;
  return true;
}

template <class T>
std::optional<FormValue> read_answer(std::string_view json) {
  if (auto value = rpc::read<T>(json)) return std::move(*value);
  return {};
}

std::optional<FormField> read_field(const std::string& name, const rpc::Raw& value, bool required) {
  const auto field = rpc::read<form_wire::Field>(value.str);
  if (!field) return {};
  FormField result{name, field->title.value_or(name), field->description.value_or(""), Type::Text, required, {}};
  result.write_only = field->write_only;
  if (field->type == "string") {
    result.format = field->format;
    result.min_count = field->min_length;
    result.max_count = field->max_length;
    if (field->values || field->one_of) {
      result.type = Type::Select;
      if (!choice_values(result, field->values, field->one_of)) return {};
    }
  } else if (field->type == "number") {
    result.type = Type::Number;
    if (!read_range(value.str, result.numbers)) return {};
  } else if (field->type == "integer") {
    result.type = Type::Integer;
    if (!read_range(value.str, result.integers)) return {};
  } else if (field->type == "boolean") {
    result.type = Type::Boolean;
  } else if (field->type == "array" && field->items) {
    result.type = Type::MultiSelect;
    result.min_count = field->min_items;
    result.max_count = field->max_items;
    const auto& items = *field->items;
    if (items.type && *items.type != "string") return {};
    if (items.any_of && items.one_of) return {};
    if (!choice_values(result, items.values, items.any_of ? items.any_of : items.one_of)) return {};
  } else {
    return {};
  }
  if (result.min_count && result.max_count && *result.min_count > *result.max_count) {
    return {};
  }
  if (field->initial) {
    auto initial = read_form_value(result.type, field->initial->str);
    if (initial && valid_form_value(result, *initial)) result.initial = std::move(initial);
  }
  return result;
}

}  // namespace

std::string form_value_label(const FormField& field, const FormValue& value) {
  const auto choice_label = [&](const std::string& item) {
    const auto found = std::ranges::find(field.choices, item, &acp_v1::FormChoice::value);
    return found == field.choices.end() ? item : found->title;
  };
  if (const auto* text = std::get_if<std::string>(&value)) return choice_label(*text);
  if (const auto* integer = std::get_if<std::int64_t>(&value)) return std::to_string(*integer);
  if (const auto* number = std::get_if<double>(&value)) return std::format("{}", *number);
  if (const auto* boolean = std::get_if<bool>(&value)) return *boolean ? "Yes" : "No";
  std::string result;
  for (const auto& choice : std::get<std::vector<std::string>>(value)) {
    if (!result.empty()) result += ", ";
    result += choice_label(choice);
  }
  return result.empty() ? "None" : result;
}

bool sensitive_form_field(const FormField& field) {
  if (field.write_only || field.format == "password" || field.format == "uri" || field.format == "url") return true;
  std::string name = field.name + " " + field.title;
  std::erase_if(name, [](unsigned char c) { return !std::isalnum(c); });
  std::ranges::transform(name, name.begin(), [](unsigned char c) { return std::tolower(c); });
  return name.contains("password") || name.contains("passphrase") || name.contains("secret") ||
         name.contains("token") || name.contains("apikey") || name.contains("privatekey") ||
         name.contains("credential") || name.contains("authorization") || name.contains("verificationcode");
}

std::optional<FormValue> read_form_value(FormField::Type type, std::string_view json) {
  switch (type) {
    case Type::Text:
    case Type::Select:
      return read_answer<std::string>(json);
    case Type::Integer:
      return read_answer<std::int64_t>(json);
    case Type::Number:
      return read_answer<double>(json);
    case Type::Boolean:
      return read_answer<bool>(json);
    case Type::MultiSelect:
      return read_answer<std::vector<std::string>>(json);
  }
  return {};
}

bool valid_form_value(const FormField& field, const FormValue& value) {
  const auto within_count = [&](std::size_t count) {
    return count >= field.min_count.value_or(0) && (!field.max_count || count <= *field.max_count);
  };
  const auto choice_exists = [&](const std::string& item) {
    return std::ranges::contains(field.choices, item, &FormChoice::value);
  };
  switch (field.type) {
    case Type::Text:
    case Type::Select: {
      const auto* text = std::get_if<std::string>(&value);
      if (!text) return false;
      const auto length = std::ranges::count_if(*text, [](unsigned char c) { return (c & 0xc0) != 0x80; });
      return within_count(static_cast<std::size_t>(length)) && matches_format(field.format, *text) &&
             (field.type == Type::Text || choice_exists(*text));
    }
    case Type::Number: {
      const auto* number = std::get_if<double>(&value);
      return number && std::isfinite(*number) && field.numbers.contains(*number);
    }
    case Type::Integer: {
      const auto* integer = std::get_if<std::int64_t>(&value);
      return integer && field.integers.contains(*integer);
    }
    case Type::Boolean:
      return std::holds_alternative<bool>(value);
    case Type::MultiSelect: {
      const auto* choices = std::get_if<std::vector<std::string>>(&value);
      if (!choices || !within_count(choices->size())) return false;
      std::set<std::string_view> seen;
      return std::ranges::all_of(
          *choices, [&](const auto& choice) { return choice_exists(choice) && seen.insert(choice).second; });
    }
  }
  return false;
}

std::expected<std::vector<FormField>, std::string> read_form_schema(std::string_view json) {
  const auto schema = rpc::read<form_wire::Schema>(json);
  if (!schema || schema->type != "object") {
    return std::unexpected("Expected a flat form schema");
  }
  const std::span<const std::string> required =
      schema->required ? std::span{*schema->required} : std::span<const std::string>{};
  for (const auto& name : required) {
    if (!schema->properties.contains(name)) return std::unexpected("Unknown required field");
  }
  std::vector<FormField> result;
  for (const auto& [name, field] : schema->properties) {
    auto parsed = read_field(name, field, std::ranges::contains(required, name));
    if (!parsed) return std::unexpected("Unsupported or invalid form field");
    result.push_back(std::move(*parsed));
  }
  return result;
}

std::expected<void, std::string> validate_form(const ElicitationForm& form, const FormValues& values) {
  for (const auto& field : form.fields) {
    const auto value = values.find(field.name);
    if (value == values.end()) {
      if (field.required) return std::unexpected("Complete the required field " + field.title);
    } else if (!valid_form_value(field, value->second)) {
      return std::unexpected("Check the value for " + field.title);
    }
  }
  for (const auto& [name, value] : values) {
    if (!std::ranges::contains(form.fields, name, &FormField::name)) {
      return std::unexpected("The answer contains an unknown field");
    }
  }
  return {};
}

}  // namespace mitten::acp_v1

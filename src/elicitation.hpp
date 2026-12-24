#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace mitten::acp {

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
  bool write_only = false;
  // Local forms only: the text input accepts newlines. Agent schemas never set it.
  bool multiline = false;
};

struct ElicitationForm {
  std::string message;
  std::vector<FormField> fields;
};

struct UrlElicitation {
  std::string id;
  std::string message;
  std::string url;
  std::string host;
};

struct Elicitation {
  std::uint64_t sequence;
  std::variant<ElicitationForm, UrlElicitation> content;

  const ElicitationForm* form() const { return std::get_if<ElicitationForm>(&content); }
  const UrlElicitation* url() const { return std::get_if<UrlElicitation>(&content); }
};

enum class FormAction { Accept, Decline, Cancel };

std::expected<std::vector<FormField>, std::string> read_form_schema(std::string_view json);
std::optional<FormValue> read_form_value(FormField::Type type, std::string_view json);
bool valid_form_value(const FormField& field, const FormValue& value);
std::expected<void, std::string> validate_form(const ElicitationForm& form, const FormValues& values);
std::string form_value_label(const FormField& field, const FormValue& value);
bool sensitive_form_field(const FormField& field);

}  // namespace mitten::acp

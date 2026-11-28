#include "prompt_snippet.hpp"

#include <algorithm>
#include <fstream>
#include <set>
#include <string_view>

#include "acp_types.hpp"

namespace mitten {
namespace {

// A prompt must fit in the stdio transport's 8 MiB JSON-RPC frame.
constexpr std::size_t MAX_SNIPPET_SIZE = 8 * 1024 * 1024;

template <class Visit>
void visit_placeholders(std::string_view text, Visit visit) {
  std::size_t offset = 0;
  while ((offset = text.find("{{", offset)) != std::string_view::npos) {
    const auto end = text.find_first_of("{}", offset + 2);
    if (end == std::string_view::npos) break;
    if (!text.substr(end).starts_with("}}")) {
      offset = end;
      continue;
    }

    auto name = text.substr(offset + 2, end - offset - 2);
    const auto begin = name.find_first_not_of(" \t");
    if (begin != std::string_view::npos) {
      name = name.substr(begin, name.find_last_not_of(" \t") - begin + 1);
      if (std::ranges::none_of(name, [](unsigned char c) { return c <= ' ' || c == 127; })) {
        visit(offset, end + 2, name);
      }
    }
    offset = end + 2;
  }
}

std::string_view setting_name(std::span<const acp_v1::ConfigOption> settings, std::string_view category) {
  const auto option =
      std::ranges::find_if(settings, [category](const auto& entry) { return entry.category == category; });
  if (option == settings.end()) return {};
  const auto* value = std::get_if<std::string>(&option->current);
  if (!value || value->empty()) return {};
  const auto choice = std::ranges::find(option->choices, option->current, &acp_v1::ConfigChoice::value);
  return choice == option->choices.end() || choice->name.empty() ? *value : choice->name;
}

std::expected<std::string_view, std::string> built_in_value(const PromptSnippetContext& context,
                                                            std::string_view name) {
  const std::pair<std::string_view, std::string_view> values[] = {
      {"_agent_name", context.agent_name},
      {"_model_name", context.model_name},
      {"_thought_level", context.thought_level},
      {"_preset_name", context.preset_name},
      {"_cwd", context.cwd},
  };
  const auto found = std::ranges::find_if(values, [name](const auto& entry) { return entry.first == name; });
  if (found == std::end(values)) return std::unexpected("Unknown built-in placeholder " + std::string(name));
  if (found->second.empty()) return std::unexpected("Built-in placeholder " + std::string(name) + " is unavailable");
  return found->second;
}

std::expected<std::string_view, std::string> placeholder_value(std::string_view name,
                                                               const PromptSnippetContext& context,
                                                               const acp_v1::FormValues& values) {
  if (name.starts_with('_')) return built_in_value(context, name);
  if (const auto found = values.find(name); found != values.end()) {
    if (const auto* value = std::get_if<std::string>(&found->second)) return *value;
  }
  return std::unexpected("Unresolved placeholder " + std::string(name));
}

}  // namespace

std::expected<PromptSnippetFiles, std::string> list_prompt_snippets(const std::filesystem::path& directory) {
  PromptSnippetFiles files;
  std::error_code error;
  auto entry = std::filesystem::directory_iterator(directory, error);
  if (error == std::errc::no_such_file_or_directory) return files;
  for (; !error && entry != std::filesystem::directory_iterator{}; entry.increment(error)) {
    const auto& path = entry->path();
    const auto extension = path.extension();
    if (extension != ".md" && extension != ".txt") continue;

    std::error_code status_error;
    if (!entry->is_regular_file(status_error)) {
      if (status_error && status_error != std::errc::no_such_file_or_directory) {
        return std::unexpected("Could not check " + path.string() + " (" + status_error.message() + ")");
      }
      continue;
    }
    if (extension == ".md") {
      files.insert_or_assign(path.stem().string(), path);
    } else {
      files.try_emplace(path.stem().string(), path);
    }
  }
  if (error) return std::unexpected("Could not list " + directory.string() + " (" + error.message() + ")");
  return files;
}

std::expected<PromptSnippet, std::string> load_prompt_snippet(const std::filesystem::path& path) {
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);
  if (error) return std::unexpected("Could not read " + path.string() + " (" + error.message() + ")");
  if (size > MAX_SNIPPET_SIZE) return std::unexpected("Prompt snippets must be at most 8 MiB.");

  PromptSnippet snippet{
      .text = std::string(static_cast<std::size_t>(size), '\0'),
      .form = {.message = path.stem().string(), .fields = {}},
  };
  std::ifstream input(path, std::ios::binary);
  if (!input.read(snippet.text.data(), static_cast<std::streamsize>(size)) || input.peek() != EOF || input.bad()) {
    return std::unexpected("Could not read the complete snippet at " + path.string());
  }
  if (snippet.text.contains('\0')) return std::unexpected("Prompt snippets must be text files.");

  std::set<std::string_view> seen;
  visit_placeholders(snippet.text, [&](std::size_t, std::size_t, std::string_view name) {
    if (!name.starts_with('_') && seen.insert(name).second) {
      snippet.form.fields.push_back({.name = std::string(name),
                                     .title = std::string(name),
                                     .description = {},
                                     .type = acp_v1::FormField::Type::Text,
                                     .required = true,
                                     .choices = {}});
    }
  });
  return snippet;
}

std::expected<PromptSnippet, std::string> load_named_prompt_snippet(const std::filesystem::path& directory,
                                                                    std::string_view name) {
  const auto files = list_prompt_snippets(directory);
  if (!files) return std::unexpected(files.error());
  const auto found = files->find(name);
  if (found == files->end()) return std::unexpected("Prompt snippet '" + std::string(name) + "' was not found");
  return load_prompt_snippet(found->second);
}

PromptSnippetContext prompt_snippet_context(std::string_view agent_name, std::string_view preset_name,
                                            std::string_view cwd, std::span<const acp_v1::ConfigOption> settings) {
  return {agent_name, setting_name(settings, "model"), setting_name(settings, "thought_level"), preset_name, cwd};
}

std::expected<std::string, std::string> expand_prompt_snippet(const PromptSnippet& snippet,
                                                              const PromptSnippetContext& context,
                                                              const acp_v1::FormValues& values) {
  if (const auto valid = acp_v1::validate_form(snippet.form, values); !valid) {
    return std::unexpected(valid.error());
  }

  std::string result;
  const std::string_view text(snippet.text);
  std::size_t copied = 0;
  bool too_large = false;
  std::optional<std::string> error;
  const auto append = [&](std::string_view piece) {
    if (piece.size() > MAX_SNIPPET_SIZE - result.size()) too_large = true;
    if (!too_large) result.append(piece);
  };
  visit_placeholders(text, [&](std::size_t start, std::size_t end, std::string_view name) {
    if (error || too_large) return;
    const auto value = placeholder_value(name, context, values);
    if (!value) {
      error = value.error();
      return;
    }
    append(text.substr(copied, start - copied));
    append(*value);
    copied = end;
  });
  if (error) return std::unexpected(std::move(*error));
  append(text.substr(copied));
  if (too_large) return std::unexpected("The filled snippet exceeds 8 MiB.");
  return result;
}

}  // namespace mitten

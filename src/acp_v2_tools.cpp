#include "acp_v1.hpp"

namespace mitten::acp_v2::wire {

struct ToolUpdate {
  std::string tool_call_id;
  rpc::Raw title;
  rpc::Raw kind;
  rpc::Raw status;
  rpc::Raw locations;
  rpc::Raw content;
  rpc::Raw raw_input;
  rpc::Raw raw_output;
};

}  // namespace mitten::acp_v2::wire

template <>
struct glz::meta<mitten::acp_v2::wire::ToolUpdate> : glz::camel_case {};

namespace mitten::acp_v1 {
namespace {

template <class T>
void apply_patch(std::optional<T>& field, const rpc::Raw& patch) {
  if (patch.str == "null") {
    field.reset();
  } else if (auto value = rpc::read<T>(patch.str)) {
    field = std::move(*value);
  }
}

}  // namespace

void Client::on_v2_tool_update(std::string_view kind, std::string_view payload) {
  auto update = rpc::read<acp_v2::wire::ToolUpdate>(payload);
  if (!update || update->tool_call_id.empty()) return;

  if (kind == "tool_call_content_chunk") {
    auto content = rpc::read<ToolContent>(update->content.str);
    if (!content || content->type.empty()) return;
    auto& tool = turn_tools_[update->tool_call_id];
    tool.tool_call_id = update->tool_call_id;
    tool.join_content_text = true;
    if (!tool.content) tool.content.emplace();
    tool.content->push_back(*content);
    events_.emplace_back(ToolContentChunk{std::move(update->tool_call_id), std::move(*content)});
    return;
  }

  auto& tool = turn_tools_[update->tool_call_id];
  tool.tool_call_id = std::move(update->tool_call_id);
  tool.join_content_text = true;
  apply_patch(tool.title, update->title);
  apply_patch(tool.kind, update->kind);
  apply_patch(tool.status, update->status);
  apply_patch(tool.locations, update->locations);
  apply_patch(tool.content, update->content);
  apply_patch(tool.raw_input, update->raw_input);
  apply_patch(tool.raw_output, update->raw_output);
  events_.emplace_back(tool);
}

}  // namespace mitten::acp_v1

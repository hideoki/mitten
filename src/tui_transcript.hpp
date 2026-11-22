#pragma once

#include <map>

#include "acp_v1.hpp"
#include "markdown_link.hpp"
#include "tui_view.hpp"

namespace mitten::tui {

void describe_tool(std::vector<Row>& rows, const acp_v1::ToolCall& tool, int width);

struct TranscriptLinks {
  std::vector<MarkdownFileLink> entries;
  std::size_t reply_start = 0;
  std::size_t reply_count = 0;
  int selected = 0;
};

class Transcript {
public:
  void add(acp_v1::Event event);
  void scroll(int lines);
  void follow();
  bool following() const;
  std::vector<const acp_v1::ToolCall*> tools() const;
  TranscriptLinks file_links() const;
  ftxui::Element render(int width, int height);

private:
  void invalidate(std::size_t index);
  void render_message(const acp_v1::Message& message, int width);

  std::vector<acp_v1::Event> entries_;
  std::map<std::string, std::size_t, std::less<>> tools_;
  std::map<std::string, std::size_t, std::less<>> compactions_;
  std::map<std::pair<acp_v1::Message::Role, std::string>, std::size_t> messages_;
  std::vector<Row> rows_;
  std::vector<std::size_t> row_offsets_;
  std::optional<int> top_;
  int width_ = 0;
  int height_ = 0;
};

}  // namespace mitten::tui

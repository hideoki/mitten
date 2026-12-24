#include "markdown_link.hpp"

#include <gtest/gtest.h>

namespace mitten {
namespace {

TEST(MarkdownLink, FindsInlinePathsAndSourceLocations) {
  const std::string_view message =
      "See [CLI [options]](src/main.cpp:26) and [`notes`](<docs/My notes (draft).md#L12-L20> \"Draft\").\n"
      R"([README](README.md) [transport](file:///repo/src/stdio%20transport.cpp#L352) [escape\]](a\(b\).md))";
  const auto links = markdown_links(message);
  ASSERT_EQ(links.size(), 5u);
  EXPECT_EQ(links[0].label, "CLI [options]");
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[0].target).path, "src/main.cpp");
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[0].target).line, 26u);
  EXPECT_EQ(links[0].offset, message.find("[CLI"));
  EXPECT_EQ(message.substr(links[0].offset, links[0].length), "[CLI [options]](src/main.cpp:26)");
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[1].target).path, "docs/My notes (draft).md");
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[1].target).line, 12u);
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[2].target).path, "README.md");
  EXPECT_FALSE(std::get<MarkdownFileTarget>(links[2].target).line);
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[3].target).path, "/repo/src/stdio transport.cpp");
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[3].target).line, 352u);
  EXPECT_EQ(links[4].label, "escape]");
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[4].target).path, "a(b).md");
}

TEST(MarkdownLink, IncludesWebLinksAndImagesAndRejectsUnsupportedTargets) {
  const auto links = markdown_links(R"markdown(
`[code](example.md)` \[escaped](unused.md) ![image](pic.png)
[web](https://example.test/file) [ambiguous](//example.test/file) [remote](file://server/docs.md)
[inject](javascript:alert(1)) [ftp](ftp://example.test/thing) [auth](https://user@example.test/file)
![remote image](HTTPS://example.test/a\(b\).png?x=1&y=2)
[heading](#heading) [invalid](nul%00.md) [bad line](doc.md#L0)
```markdown
[fenced](example.md)
```
    [indented](example.md)
~~~
[tilde fence](example.md)
~~~
[real](file://localhost/repo/guide.md)
)markdown");
  ASSERT_EQ(links.size(), 4u);
  EXPECT_TRUE(links[0].image);
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[0].target).path, "pic.png");
  EXPECT_EQ(std::get<std::string>(links[1].target), "https://example.test/file");
  EXPECT_FALSE(links[1].image);
  EXPECT_EQ(std::get<std::string>(links[2].target), "HTTPS://example.test/a(b).png?x=1&y=2");
  EXPECT_TRUE(links[2].image);
  EXPECT_EQ(links[3].label, "real");
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[3].target).path, "/repo/guide.md");
}

TEST(MarkdownLink, KeepsTargetOffsetsInSourceOrderForClickableImages) {
  const std::string_view text = "[![preview](img.png)](https://example.test/gallery)";
  const auto links = markdown_links(text);
  ASSERT_EQ(links.size(), 2u);
  EXPECT_EQ(links[0].offset, 0u);
  EXPECT_EQ(links[1].offset, text.find('!'));
  EXPECT_EQ(std::get<std::string>(links[0].target), "https://example.test/gallery");
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[1].target).path, "img.png");
}

TEST(MarkdownLink, RecoversFromIncompleteLinksOnFollowingLines) {
  const auto links =
      markdown_links("[missing](src/main.cpp\n[valid](src/ok.cpp#L4)\n[unfinished](src/pending.cpp");
  ASSERT_EQ(links.size(), 1u);
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[0].target).path, "src/ok.cpp");
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[0].target).line, 4u);
}

}  // namespace
}  // namespace mitten

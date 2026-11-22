#include "markdown_link.hpp"

#include <gtest/gtest.h>

namespace mitten {
namespace {

TEST(MarkdownLink, FindsInlinePathsAndSourceLocations) {
  const std::string_view message =
      "See [CLI [options]](src/main.cpp:26) and [`notes`](<docs/My notes (draft).md#L12-L20> \"Draft\").\n"
      R"([README](README.md) [transport](file:///repo/src/stdio%20transport.cpp#L352) [escape\]](a\(b\).md))";
  const auto links = markdown_file_links(message);
  ASSERT_EQ(links.size(), 5u);
  EXPECT_EQ(links[0].label, "CLI [options]");
  EXPECT_EQ(links[0].path, "src/main.cpp");
  EXPECT_EQ(links[0].line, 26u);
  EXPECT_EQ(links[0].offset, message.find("[CLI"));
  EXPECT_EQ(links[1].path, "docs/My notes (draft).md");
  EXPECT_EQ(links[1].line, 12u);
  EXPECT_EQ(links[2].path, "README.md");
  EXPECT_FALSE(links[2].line);
  EXPECT_EQ(links[3].path, "/repo/src/stdio transport.cpp");
  EXPECT_EQ(links[3].line, 352u);
  EXPECT_EQ(links[4].label, "escape]");
  EXPECT_EQ(links[4].path, "a(b).md");
}

TEST(MarkdownLink, SkipsImagesCodeEscapesAndNonFileTargets) {
  const auto links = markdown_file_links(R"markdown(
`[code](example.md)` \[escaped](unused.md) ![image](pic.png)
[web](https://example.test/file) [ambiguous](//example.test/file) [remote](file://server/docs.md)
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
  ASSERT_EQ(links.size(), 1u);
  EXPECT_EQ(links[0].label, "real");
  EXPECT_EQ(links[0].path, "/repo/guide.md");
}

TEST(MarkdownLink, RecoversFromIncompleteLinksOnFollowingLines) {
  const auto links =
      markdown_file_links("[missing](src/main.cpp\n[valid](src/ok.cpp#L4)\n[unfinished](src/pending.cpp");
  ASSERT_EQ(links.size(), 1u);
  EXPECT_EQ(links[0].path, "src/ok.cpp");
  EXPECT_EQ(links[0].line, 4u);
}

}  // namespace
}  // namespace mitten

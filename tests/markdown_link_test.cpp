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
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[1].target).path, "docs/My notes (draft).md");
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[1].target).line, 12u);
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[2].target).path, "README.md");
  EXPECT_FALSE(std::get<MarkdownFileTarget>(links[2].target).line);
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[3].target).path, "/repo/src/stdio transport.cpp");
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[3].target).line, 352u);
  EXPECT_EQ(links[4].label, "escape]");
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[4].target).path, "a(b).md");
}

TEST(MarkdownLink, SkipsImagesCodeEscapesAndUnsupportedTargets) {
  const auto links = markdown_links(R"markdown(
`[code](example.md)` \[escaped](unused.md) ![image](pic.png)
[ambiguous](//example.test/file) [remote](file://server/docs.md)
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
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[0].target).path, "/repo/guide.md");
}

TEST(MarkdownLink, FindsHttpAndHttpsLinksAlongsideFileLinks) {
  const std::string_view message =
      R"markdown([local](src/main.cpp:9) [docs](https://example.test/a\(b\)?q=x%20y&sort=desc#usage "Title")
[server](<HTTP://[::1]:8000/docs?ready=1>) ![image](https://example.test/image)
`[code](https://example.test/code)`)markdown";
  const auto links = markdown_links(message);
  ASSERT_EQ(links.size(), 3u);
  EXPECT_EQ(std::get<MarkdownFileTarget>(links[0].target).path, "src/main.cpp");
  EXPECT_EQ(links[1].label, "docs");
  EXPECT_EQ(links[1].offset, message.find("[docs]"));
  EXPECT_EQ(std::get<std::string>(links[1].target), "https://example.test/a(b)?q=x%20y&sort=desc#usage");
  EXPECT_EQ(std::get<std::string>(links[2].target), "http://[::1]:8000/docs?ready=1");
}

TEST(MarkdownLink, RejectsMalformedWebTargetsAndOtherSchemes) {
  const auto links = markdown_links(
      "[no host](https:///docs) [credentials](https://demo@other.test/path) "
      "[bad port](http://example.test:65536/) [whitespace](<http://example.test/a b>) "
      "[control](<https://example.test/a\x1b" "[31m>) [other](ftp://example.test/docs) "
      "[script](javascript:alert(1))");
  EXPECT_TRUE(links.empty());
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

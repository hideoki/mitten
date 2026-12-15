#include "prompt_attachment.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>

#include "working_directory.hpp"

namespace mitten {
namespace {

class PromptAttachment : public testing::Test {
protected:
  void SetUp() override {
    auto temporary = (std::filesystem::temp_directory_path() / "mitten-attachment.XXXXXX").string();
    ASSERT_NE(mkdtemp(temporary.data()), nullptr);
    directory = temporary;
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(directory, error);
  }

  std::filesystem::path directory;
};

TEST_F(PromptAttachment, CompletesPathsRelativeToTheSessionDirectory) {
  const auto nested = directory / "project notes";
  std::filesystem::create_directory(nested);
  std::ofstream(nested / "meeting notes.md") << "Notes";
  std::ofstream(nested / ".hidden.md") << "Hidden notes";
  std::ofstream(directory / "README.md") << "Read me";

  EXPECT_EQ(complete_path(directory, "", PathKind::Directories), (std::vector<std::string>{"project notes/"}));
  EXPECT_EQ(complete_path(nested, (directory / "pro").string(), PathKind::Directories),
            (std::vector<std::string>{nested.string() + "/"}));
  EXPECT_EQ(complete_path(directory, "", PathKind::FilesAndDirectories),
            (std::vector<std::string>{"README.md", "project notes/"}));
  EXPECT_EQ(complete_path(directory, "project notes/me", PathKind::FilesAndDirectories),
            (std::vector<std::string>{"project notes/meeting notes.md"}));
  EXPECT_EQ(complete_path(directory, "./project notes/.", PathKind::FilesAndDirectories),
            (std::vector<std::string>{"./project notes/.hidden.md"}));
  EXPECT_EQ(complete_path(nested, "../READ", PathKind::FilesAndDirectories),
            (std::vector<std::string>{"../README.md"}));
  EXPECT_TRUE(complete_path(directory, "README.md/", PathKind::FilesAndDirectories).empty());
}

TEST_F(PromptAttachment, KeepsLiteralTildeDirectoryDistinctFromHome) {
  const auto literal = directory / "~";
  std::filesystem::create_directory(literal);
  const auto paths = complete_path(directory, "", PathKind::Directories);
  ASSERT_EQ(paths, (std::vector<std::string>{"./~/"}));
  EXPECT_EQ(resolve_directory(directory.string(), expand_session_path(paths.front())),
            std::filesystem::canonical(literal).string());
  EXPECT_EQ(complete_path(directory, "~", PathKind::Directories), paths);
  EXPECT_EQ(complete_path(directory, "", PathKind::FilesAndDirectories), (std::vector<std::string>{"~/"}));
}

TEST_F(PromptAttachment, EncodesResourceUrisAndPreservesTheUserVisibleName) {
  std::ofstream(directory / "a file#.txt") << "Contents";
  const auto resource = prepare_attachment(directory, "a file#.txt", true);
  ASSERT_TRUE(resource) << resource.error();
  ASSERT_TRUE(resource->uri);
  EXPECT_TRUE(resource->uri->starts_with("file:///"));
  EXPECT_TRUE(resource->uri->ends_with("/a%20file%23.txt"));
  EXPECT_EQ(resource->name, "a file#.txt");
  EXPECT_EQ(resource->type, "resource_link");
  EXPECT_FALSE(resource->data);
  EXPECT_FALSE(prepare_attachment(directory, ".", true));
}

TEST_F(PromptAttachment, EscapesMentionPathsAndResolvesThemAtTheirTextPosition) {
  const std::string name = "a \"quote\"\\.png";
  std::ofstream(directory / name) << "image";
  std::filesystem::create_directory(directory / "sub directory");
  const auto mention = format_file_mention(directory, name);
  ASSERT_TRUE(mention) << mention.error();
  EXPECT_EQ(*mention, R"(@"a \"quote\"\\.png")");
  const auto blocks = prompt_with_file_mentions(directory, "Look at " + *mention + R"( under @"sub directory/" now)");
  ASSERT_EQ(blocks.size(), 5u);
  EXPECT_EQ(blocks[0].text, "Look at " + *mention);
  EXPECT_EQ(blocks[1].type, "resource_link");
  EXPECT_EQ(blocks[1].name, name);
  EXPECT_FALSE(blocks[1].data);
  EXPECT_EQ(blocks[2].text, R"( under @"sub directory/")");
  EXPECT_EQ(blocks[3].type, "resource_link");
  ASSERT_TRUE(blocks[3].uri);
  EXPECT_TRUE(blocks[3].uri->ends_with("/sub%20directory/"));
  EXPECT_EQ(blocks[4].text, " now");
}

TEST_F(PromptAttachment, LeavesLiteralAndUnresolvableMentionsInText) {
  std::ofstream(directory / "file.txt") << "file";
  const std::string text = "user@example.test " R"(@literal prefix@"file.txt" @"deleted.txt" @"unfinished)";
  const auto blocks = prompt_with_file_mentions(directory, text);
  ASSERT_EQ(blocks.size(), 1u);
  EXPECT_EQ(blocks[0].text, text);
}

TEST_F(PromptAttachment, EmbedsAnImageOnlyWhenSupportedAndCapsItsSize) {
  const auto image_path = directory / "image.PNG";
  std::ofstream(image_path, std::ios::binary).write("\xff\x00", 2);
  const auto image = prepare_attachment(directory, image_path, true);
  ASSERT_TRUE(image) << image.error();
  EXPECT_EQ(image->type, "image");
  EXPECT_EQ(image->mime_type, "image/png");
  EXPECT_EQ(image->data, "/wA=");
  EXPECT_EQ(prepare_attachment(directory, image_path, false)->type, "resource_link");
  std::filesystem::resize_file(image_path, 4 * 1024 * 1024 + 1);
  EXPECT_FALSE(prepare_attachment(directory, image_path, true));
}

}  // namespace
}  // namespace mitten

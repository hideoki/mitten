#include "prompt_attachment.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>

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

  EXPECT_EQ(complete_attachment_path(directory, ""), (std::vector<std::string>{"README.md", "project notes/"}));
  EXPECT_EQ(complete_attachment_path(directory, "project notes/me"),
            (std::vector<std::string>{"project notes/meeting notes.md"}));
  EXPECT_EQ(complete_attachment_path(directory, "./project notes/."),
            (std::vector<std::string>{"./project notes/.hidden.md"}));
  EXPECT_EQ(complete_attachment_path(nested, "../READ"), (std::vector<std::string>{"../README.md"}));
  EXPECT_TRUE(complete_attachment_path(directory, "README.md/").empty());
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

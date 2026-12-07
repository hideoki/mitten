#include "prompt_file.hpp"

#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <thread>

namespace mitten {
namespace {

namespace fs = std::filesystem;

class PromptFile : public testing::Test {
protected:
  void SetUp() override {
    auto path = (fs::temp_directory_path() / "mitten-prompt-file.XXXXXX").string();
    ASSERT_NE(mkdtemp(path.data()), nullptr);
    directory = path;
  }

  void TearDown() override {
    std::error_code error;
    fs::remove_all(directory, error);
  }

  fs::path write(std::string_view name, std::string_view contents) {
    const auto path = directory / name;
    std::ofstream file(path, std::ios::binary);
    file << contents;
    return path;
  }

  fs::path directory;
};

TEST_F(PromptFile, ReadsMultilineUtf8TextUnchanged) {
  constexpr std::string_view text = "  Fix issue #91\n\nnaïve 日本語\r\n- item\n\n";
  const auto read = read_prompt_file(write("prompt.txt", text));
  ASSERT_TRUE(read) << read.error();
  EXPECT_EQ(*read, text);
}

TEST_F(PromptFile, ReadsInputLargerThanOneBuffer) {
  const std::string text(200'000, 'x');
  const auto read = read_prompt_file(write("large.txt", text));
  ASSERT_TRUE(read) << read.error();
  EXPECT_EQ(*read, text);
}

TEST_F(PromptFile, ReadsAFifoToEndOfFile) {
  const auto path = directory / "fifo";
  ASSERT_EQ(mkfifo(path.c_str(), 0600), 0);
  std::jthread writer([&] {
    std::ofstream fifo(path, std::ios::binary);
    fifo << "first chunk\n" << std::flush;
    fifo << "second chunk\n";
  });
  const auto read = read_prompt_file(path);
  ASSERT_TRUE(read) << read.error();
  EXPECT_EQ(*read, "first chunk\nsecond chunk\n");
}

TEST_F(PromptFile, ReadsAnInheritedDescriptorPath) {
  int pipe_fds[2];
  ASSERT_EQ(pipe(pipe_fds), 0);
  constexpr std::string_view text = "from process substitution\n";
  ASSERT_EQ(::write(pipe_fds[1], text.data(), text.size()), static_cast<ssize_t>(text.size()));
  close(pipe_fds[1]);
  const fs::path path = "/dev/fd/" + std::to_string(pipe_fds[0]);
  if (!fs::exists(path)) {
    close(pipe_fds[0]);
    GTEST_SKIP() << "No /dev/fd on this system";
  }
  const auto read = read_prompt_file(path);
  close(pipe_fds[0]);
  ASSERT_TRUE(read) << read.error();
  EXPECT_EQ(*read, text);
}

TEST_F(PromptFile, ReportsOpenAndReadFailures) {
  const auto missing = read_prompt_file(directory / "missing.txt");
  ASSERT_FALSE(missing);
  EXPECT_NE(missing.error().find("Could not read the prompt file"), std::string::npos) << missing.error();
  EXPECT_NE(missing.error().find("missing.txt"), std::string::npos) << missing.error();

  const auto folder = read_prompt_file(directory);
  ASSERT_FALSE(folder);
  EXPECT_NE(folder.error().find("Could not read the prompt file"), std::string::npos) << folder.error();
}

TEST_F(PromptFile, TreatsWhitespaceOnlyInputAsBlank) {
  const auto empty = read_prompt_file(write("empty.txt", ""));
  ASSERT_TRUE(empty) << empty.error();
  EXPECT_TRUE(blank_prompt(*empty));
  EXPECT_TRUE(blank_prompt(" \t\r\n\n"));
  EXPECT_FALSE(blank_prompt("\n prompt \n"));
}

}  // namespace
}  // namespace mitten

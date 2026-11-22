#include "working_directory.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <semaphore>

namespace mitten {
namespace {

namespace fs = std::filesystem;

TEST(WorkingDirectory, AbbreviatesOnlyTheHomeDirectoryAndItsChildren) {
  EXPECT_EQ(abbreviate_home("/home/user", "/home/user/"), "~");
  EXPECT_EQ(abbreviate_home("/home/user/my repo/src", "/home/user"), "~/my repo/src");
  EXPECT_EQ(abbreviate_home("/home/username/src", "/home/user"), "/home/username/src");
  EXPECT_EQ(abbreviate_home("/project", "/"), "~/project");
  EXPECT_EQ(abbreviate_home("/project", ""), "/project");
}

class GitBranch : public testing::Test {
protected:
  void SetUp() override {
    auto path = (fs::temp_directory_path() / "mitten-git.XXXXXX").string();
    ASSERT_NE(mkdtemp(path.data()), nullptr);
    directory = path;
  }

  void TearDown() override {
    std::error_code error;
    fs::remove_all(directory, error);
  }

  void write(const fs::path& path, std::string_view contents) {
    fs::create_directories((directory / path).parent_path());
    std::ofstream file(directory / path);
    file << contents;
    ASSERT_TRUE(file);
  }

  fs::path directory;
};

TEST_F(GitBranch, FollowsTheWorktreeHeadFromNestedDirectories) {
  const auto cwd = directory / "project" / "src";
  fs::create_directories(cwd);
  write("project/.git/HEAD", "ref: refs/heads/main\n");
  EXPECT_EQ(git_branch(cwd), "main");
  write("project/.git/HEAD", "ref: refs/heads/feature/sidebar\n");
  EXPECT_EQ(git_branch(cwd), "feature/sidebar");
}

TEST_F(GitBranch, ResolvesGitfilesWithRelativeAndAbsolutePaths) {
  write("metadata/local copy/HEAD", "ref: refs/heads/review\n");
  write("relative/.git", "gitdir: ../metadata/local copy\r\n");
  write("absolute/.git", "gitdir: " + (directory / "metadata" / "local copy").string() + '\n');
  EXPECT_EQ(git_branch(directory / "relative"), "review");
  EXPECT_EQ(git_branch(directory / "absolute"), "review");
}

TEST_F(GitBranch, LeavesDetachedAndNonRepositoryDirectoriesWithoutABranch) {
  EXPECT_TRUE(git_branch(directory).empty());
  EXPECT_TRUE(git_branch(directory / "missing").empty());
  write(".git/HEAD", "ref: refs/heads/outer\n");
  write("project/.git/HEAD", "a1f20bfffae5a4d985b87f4abeffbc8c0e794555\n");
  EXPECT_TRUE(git_branch(directory / "project").empty());
  write("other/.git", "gitdir: \n");
  EXPECT_TRUE(git_branch(directory / "other").empty());
}

TEST_F(GitBranch, ResolvesSymlinkedDirectoriesAndLegacySymbolicHeads) {
  fs::create_directories(directory / "project" / ".git");
  fs::create_directory_symlink(directory / "project", directory / "alias");
  fs::create_symlink("refs/heads/legacy", directory / "project" / ".git" / "HEAD");
  EXPECT_EQ(git_branch(directory / "alias"), "legacy");
}

TEST_F(GitBranch, RefreshesTheCachedBranchAndClearsItOnDirectoryChanges) {
  using namespace std::chrono_literals;
  write("project/.git/HEAD", "ref: refs/heads/main\n");
  fs::create_directories(directory / "plain");
  std::counting_semaphore changed{0};
  GitBranchStatus status([&] { changed.release(); });
  status.set_directory((directory / "project").string());
  ASSERT_TRUE(changed.try_acquire_for(3s));
  EXPECT_EQ(status.branch(), "main");

  write("project/.git/HEAD.new", "ref: refs/heads/updated\n");
  fs::rename(directory / "project/.git/HEAD.new", directory / "project/.git/HEAD");
  ASSERT_TRUE(changed.try_acquire_for(3s));
  EXPECT_EQ(status.branch(), "updated");

  status.set_directory((directory / "plain").string());
  EXPECT_TRUE(status.branch().empty());
}

}  // namespace
}  // namespace mitten

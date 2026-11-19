#include "agent_config.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <fstream>

namespace mitten {
namespace {

class AgentConfig : public testing::Test {
protected:
  void SetUp() override {
    path = (std::filesystem::temp_directory_path() / "mitten-config.XXXXXX").string();
    const int fd = mkstemp(path.data());
    ASSERT_NE(fd, -1);
    close(fd);
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove(path, error);
  }

  void write(std::string_view json) { std::ofstream(path) << json; }

  std::string path;
};

TEST_F(AgentConfig, LoadsCommandArgumentsAndEnvironment) {
  write(
      R"({"agents":{"demo":{"command":"/path with spaces/agent","args":["--stdio","with spaces",""],"env":{"KEY":"a=b"}}}})");
  const auto preset = load_agent_preset(path, "demo");
  ASSERT_TRUE(preset) << preset.error();
  EXPECT_EQ(preset->argv, (std::vector<std::string>{"/path with spaces/agent", "--stdio", "with spaces", ""}));
  EXPECT_EQ(preset->env.at("KEY"), "a=b");
}

TEST_F(AgentConfig, AllowsACommandOnlyAndReportsAnUnknownPreset) {
  write(R"({"agents":{"demo":{"command":"my-agent"}}})");
  const auto preset = load_agent_preset(path, "demo");
  ASSERT_TRUE(preset) << preset.error();
  EXPECT_EQ(preset->argv, (std::vector<std::string>{"my-agent"}));
  EXPECT_TRUE(preset->env.empty());
  const auto missing = load_agent_preset(path, "missing");
  ASSERT_FALSE(missing);
  EXPECT_NE(missing.error().find("Unknown agent preset"), std::string::npos);
}

TEST_F(AgentConfig, RejectsInvalidConfigWithoutIncludingItsContentInErrors) {
  for (const auto json : {
           R"({"agents":{"demo":{"command":""}}})",
           R"({"agents":{"demo":{"command":"agent","args":["arg\u0000end"]}}})",
           R"({"agents":{"demo":{"command":"agent","env":{"INVALID=KEY":"hidden fixture value"}}}})",
           R"({"agents":{"demo":{"command":"agent","env":{"KEY":"hidden fixture value"}}}} false)",
       }) {
    write(json);
    const auto preset = load_agent_preset(path, "demo");
    ASSERT_FALSE(preset);
    EXPECT_EQ(preset.error().find("hidden fixture value"), std::string::npos);
  }
}

}  // namespace
}  // namespace mitten

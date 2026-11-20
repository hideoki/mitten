#include "json_rpc.hpp"

#include <gtest/gtest.h>

namespace mitten {
namespace {

TEST(JsonRpc, ParsesStringAndNumericIdsAndNullResults) {
  auto request = rpc::parse(R"({"jsonrpc":"2.0","id":"opaque","method":"a","params":{"extra":1}})");
  ASSERT_TRUE(request.has_value());
  ASSERT_TRUE(request->id.has_value());
  EXPECT_EQ(*request->id, rpc::Id{std::string("opaque")});
  EXPECT_EQ(request->params.str, R"({"extra":1})");

  auto response = rpc::parse(R"({"jsonrpc":"2.0","id":12,"result":null})");
  ASSERT_TRUE(response.has_value()) << response.error();
  ASSERT_TRUE(response->id.has_value());
  EXPECT_EQ(*response->id, rpc::Id{12});
  EXPECT_EQ(response->result.str, "null");
}

TEST(JsonRpc, RejectsMalformedMessagesAndConflictingResults) {
  EXPECT_FALSE(rpc::parse(R"({"jsonrpc":"1.0","method":"a"})"));
  EXPECT_FALSE(rpc::parse(R"({"jsonrpc":"2.0","id":1,"error":{"code":-1,"message":"failed"},"result":{}})"));
  EXPECT_FALSE(rpc::parse(R"({"jsonrpc":"2.0","id":1,"method":"a","result":{}})"));
  EXPECT_FALSE(rpc::parse(R"({"jsonrpc":"2.0","result":{}})"));
  EXPECT_FALSE(rpc::parse(R"({"jsonrpc":"2.0","id":1,"result":})"));
  EXPECT_FALSE(rpc::parse(R"({"jsonrpc":"2.0","method":"a"} false)"));
}

}  // namespace
}  // namespace mitten

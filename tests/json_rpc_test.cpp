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

TEST(JsonRpc, PreservesRawLexemesAndDistinguishesNullFromOmission) {
  constexpr std::string_view response = R"({"jsonrpc":"2.0","id":1,"result":{"text":"\u0061", "number":1.20e+02}})";
  auto parsed = rpc::parse(response);
  ASSERT_TRUE(parsed.has_value()) << parsed.error();
  EXPECT_EQ(parsed->result.str, R"({"text":"\u0061", "number":1.20e+02})");
  const auto encoded = glz::write_json(rpc::Response<rpc::Raw>{.id = *parsed->id, .result = std::move(parsed->result)});
  ASSERT_TRUE(encoded.has_value());
  EXPECT_EQ(*encoded, response);

  const auto omitted = rpc::parse(R"({"jsonrpc":"2.0","method":"test"})");
  ASSERT_TRUE(omitted.has_value());
  EXPECT_TRUE(omitted->params.str.empty());
  const auto explicit_null = rpc::parse(R"({"jsonrpc":"2.0","method":"test","params":null})");
  ASSERT_TRUE(explicit_null.has_value());
  EXPECT_EQ(explicit_null->params.str, "null");
}

}  // namespace
}  // namespace mitten

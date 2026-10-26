#include <gtest/gtest.h>
#include <limits>
#include "sql/engine/expr/ob_expr_ai/ob_ai_func_utils.h"
using namespace oceanbase::common;
namespace {
class AIProtocolTest : public ::testing::Test {
protected:
  ObArenaAllocator allocator_;
  ObJsonObject *object(const char *text) {
    ObString str(text);
    ObJsonObject *obj = nullptr;
    EXPECT_EQ(OB_SUCCESS, ObAIFuncJsonUtils::get_json_object_form_str(allocator_, str, obj));
    return obj;
  }
};
TEST_F(AIProtocolTest, normalizes_embedding_indices) {
  ObOpenAIUtils::ObOpenAIEmbed provider;
  ObIJsonBase *result = nullptr;
  ASSERT_EQ(OB_SUCCESS, provider.parse_output(allocator_, object(
      "{\"data\":[{\"index\":2,\"embedding\":[20]},{\"index\":0,\"embedding\":[0]},{\"index\":1,\"embedding\":[10]}]}"), result));
  ASSERT_EQ(ObJsonNodeType::J_ARRAY, result->json_type());
  auto *array = static_cast<ObJsonArray *>(result);
  EXPECT_EQ(0, static_cast<ObJsonArray *>(array->get_value(0))->get_value(0)->get_int());
  EXPECT_EQ(10, static_cast<ObJsonArray *>(array->get_value(1))->get_value(0)->get_int());
  EXPECT_EQ(20, static_cast<ObJsonArray *>(array->get_value(2))->get_value(0)->get_int());
}
TEST_F(AIProtocolTest, rejects_invalid_embedding_envelopes) {
  ObOpenAIUtils::ObOpenAIEmbed provider;
  const char *cases[] = {
    "{\"data\":{}}", "{\"data\":[null]}",
    "{\"data\":[{\"embedding\":[1]}]}",
    "{\"data\":[{\"index\":-1,\"embedding\":[1]}]}",
    "{\"data\":[{\"index\":1,\"embedding\":[1]}]}",
    "{\"data\":[{\"index\":0.0,\"embedding\":[1]}]}",
    "{\"data\":[{\"index\":0,\"embedding\":[1]},{\"index\":0,\"embedding\":[2]}]}"
  };
  for (const char *text : cases) {
    ObIJsonBase *result = nullptr;
    EXPECT_NE(OB_SUCCESS, provider.parse_output(allocator_, object(text), result)) << text;
    EXPECT_EQ(nullptr, result);
  }
}
TEST_F(AIProtocolTest, validates_vector_shape_count_and_dimension) {
  const char *bad[] = {"{\"v\":[]}","{\"v\":[[]]}","{\"v\":[{}]}",
    "{\"v\":[[true]]}","{\"v\":[[null]]}","{\"v\":[[\"1\"]]}"};
  for (const char *text : bad) {
    EXPECT_NE(OB_SUCCESS, ObAIFuncUtils::validate_embedding_result(object(text)->get_value("v"), 1, 0));
  }
  auto *good = object("{\"v\":[[1,2],[3.5,4]]}")->get_value("v");
  EXPECT_EQ(OB_SUCCESS, ObAIFuncUtils::validate_embedding_result(good, 2, 0));
  EXPECT_EQ(OB_SUCCESS, ObAIFuncUtils::validate_embedding_result(good, 2, 2));
  EXPECT_NE(OB_SUCCESS, ObAIFuncUtils::validate_embedding_result(good, 2, 3));
  EXPECT_NE(OB_SUCCESS, ObAIFuncUtils::validate_embedding_result(good, 1, 0));
  EXPECT_NE(OB_SUCCESS, ObAIFuncUtils::validate_embedding_result(
      object("{\"v\":[[1],[1,2]]}")->get_value("v"), 2, 0));
  ObJsonDouble infinite(std::numeric_limits<double>::infinity());
  ObJsonArray vector(&allocator_), vectors(&allocator_);
  ASSERT_EQ(OB_SUCCESS, vector.append(&infinite));
  ASSERT_EQ(OB_SUCCESS, vectors.append(&vector));
  EXPECT_NE(OB_SUCCESS, ObAIFuncUtils::validate_embedding_result(&vectors, 1, 1));
  infinite.set_value(std::numeric_limits<double>::quiet_NaN());
  EXPECT_NE(OB_SUCCESS, ObAIFuncUtils::validate_embedding_result(&vectors, 1, 1));
}
TEST_F(AIProtocolTest, rejects_empty_completion_and_enforces_ollama_protocol) {
  ObOpenAIUtils::ObOpenAIComplete openai;
  ObOllamaUtils::ObOllamaComplete ollama;
  for (const char *text : {"{\"choices\":[{\"message\":{\"content\":\"\"}}]}",
                           "{\"choices\":[{\"message\":{\"content\":null}}]}"}) {
    ObIJsonBase *result = nullptr;
    EXPECT_NE(OB_SUCCESS, openai.parse_output(allocator_, object(text), result));
  }
  for (const char *text : {"{\"response\":\"\"}", "{\"response\":null}"}) {
    ObIJsonBase *result = nullptr;
    EXPECT_NE(OB_SUCCESS, ollama.parse_output(allocator_, object(text), result));
  }
  ObString model("model"), prompt, content("hello"), key;
  ObArray<ObString> headers;
  ASSERT_EQ(OB_SUCCESS, ollama.get_header(allocator_, key, headers));
  ASSERT_EQ(1, headers.count());
  EXPECT_EQ(0, headers.at(0).compare("Content-Type: application/json"));
  ObJsonObject *body = nullptr;
  ASSERT_EQ(OB_SUCCESS, ollama.get_body(allocator_, model, prompt, content,
      object("{\"stream\":true,\"model\":\"wrong\",\"prompt\":\"wrong\"}"), body));
  ASSERT_NE(nullptr, body->get_value("stream"));
  EXPECT_FALSE(body->get_value("stream")->get_boolean());
  EXPECT_EQ(0, static_cast<ObJsonString *>(body->get_value("model"))->get_str().compare(model));
  EXPECT_EQ(0, static_cast<ObJsonString *>(body->get_value("prompt"))->get_str().compare(content));
}
} // namespace

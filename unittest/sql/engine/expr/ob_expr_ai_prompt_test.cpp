#include <gtest/gtest.h>
#include "sql/engine/expr/ob_expr_ai/ob_ai_func_utils.h"
using namespace oceanbase::common;
namespace {
class AIPromptRendererTest : public ::testing::Test {
protected:
  ObArenaAllocator allocator_;
  int render(const char *text, ObString &result) {
    ObString input(text);
    ObJsonObject *object = nullptr;
    int ret = ObAIFuncJsonUtils::get_json_object_form_str(allocator_, input, object);
    if (OB_SUCCESS == ret) {
      ret = ObAIFuncPromptObjectUtils::replace_all_str_args_in_template(allocator_, object, result);
    }
    return ret;
  }
};
TEST_F(AIPromptRendererTest, repeats_long_arguments_without_reexpansion) {
  ObString result;
  ASSERT_EQ(OB_SUCCESS, render("{\"template\":\"{0}{0}\",\"args\":[\"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789{}\"]}", result));
  EXPECT_EQ(128, result.length());
  EXPECT_EQ(0, memcmp(result.ptr(), result.ptr() + 64, 64));
  ASSERT_EQ(OB_SUCCESS, render("{\"template\":\"{0}\",\"args\":[\"{99}\"]}", result));
  EXPECT_EQ(0, result.compare("{99}"));
}
TEST_F(AIPromptRendererTest, renders_json_nested_unicode_and_nul) {
  ObString result;
  ASSERT_EQ(OB_SUCCESS, render("{\"template\":\"{0}|{1}|{2}\",\"args\":[{\"x\":1},[1,true],{\"template\":\"你好{0}\",\"args\":[\"\\u0000\"]}]}", result));
  const char expected[] = "{\"x\":1}|[1,true]|你好\0";
  EXPECT_EQ(sizeof(expected)-1, result.length());
  EXPECT_EQ(0, memcmp(expected, result.ptr(), result.length()));
}
TEST_F(AIPromptRendererTest, rejects_overflow_and_out_of_range_indices) {
  ObString result;
  EXPECT_NE(OB_SUCCESS, render("{\"template\":\"{9999999999999999999999999999999999}\",\"args\":[\"a\"]}", result));
  EXPECT_NE(OB_SUCCESS, render("{\"template\":\"{1}\",\"args\":[\"a\"]}", result));
  ASSERT_EQ(OB_SUCCESS, render("{\"template\":\"{literal}{}\",\"args\":[]}", result));
  EXPECT_EQ(0, result.compare("{literal}{}"));
}
TEST_F(AIPromptRendererTest, bounds_recursive_envelopes) {
  ObString text("{0}"), value("leaf");
  ObJsonString *leaf = nullptr;
  ASSERT_EQ(OB_SUCCESS, ObAIFuncJsonUtils::get_json_string(allocator_, value, leaf));
  ObJsonNode *node = leaf;
  for (int i = 0; i < 33; ++i) {
    ObJsonArray *args = nullptr;
    ObJsonObject *object = nullptr;
    ASSERT_EQ(OB_SUCCESS, ObAIFuncJsonUtils::get_json_array(allocator_, args));
    ASSERT_EQ(OB_SUCCESS, args->append(node));
    ASSERT_EQ(OB_SUCCESS, ObAIFuncPromptObjectUtils::construct_prompt_object(allocator_, text, args, object));
    node = object;
  }
  ObString result;
  EXPECT_NE(OB_SUCCESS, ObAIFuncPromptObjectUtils::replace_all_str_args_in_template(
      allocator_, static_cast<ObJsonObject *>(node), result));
}
} // namespace

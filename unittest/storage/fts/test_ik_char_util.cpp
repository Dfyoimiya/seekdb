/*
 * Copyright (c) 2026 OceanBase.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <gtest/gtest.h>

#include "storage/fts/ik/ob_ik_char_util.h"

namespace oceanbase
{
namespace storage
{

using CharType = ObFTCharUtil::CharType;

class TestIKCharUtil : public ::testing::Test
{
protected:
  static void SetUpTestSuite()
  {
    ASSERT_EQ(OB_SUCCESS, ObCharset::init_charset());
  }
};

TEST_F(TestIKCharUtil, utf8mb4_classification_priority_and_categories)
{
  struct Case
  {
    const char *bytes;
    uint8_t len;
    CharType expected;
  };
  const Case cases[] = {
    {"A", 1, CharType::ENGLISH_LETTER},
    {"7", 1, CharType::ARABIC_LETTER},
    {"\xE4\xB8\xAD", 3, CharType::CHINESE},
    {"\xE3\x81\x82", 3, CharType::OTHER_CJK},
    {"\xEF\xBC\xA1", 3, CharType::ENGLISH_LETTER}, // Fullwidth alpha matches alpha before CJK.
    {"\xEF\xBC\x91", 3, CharType::ARABIC_LETTER}, // Fullwidth digit matches Arabic before CJK.
    {"\xF0\x9F\x98\x80", 4, CharType::USELESS},
  };
  for (const auto &test_case : cases) {
    CharType actual = CharType::CHINESE;
    ASSERT_EQ(OB_SUCCESS,
              ObFTCharUtil::classify_first_char(CS_TYPE_UTF8MB4_BIN, test_case.bytes,
                                                test_case.len, actual));
    EXPECT_EQ(test_case.expected, actual);
  }
}

TEST_F(TestIKCharUtil, utf16_and_utf16le_collations_remain_unsupported)
{
  const char ascii_be[] = {0, 'A'};
  const char ascii_le[] = {'A', 0};
  const char han_be[] = {0x4e, 0x2d};
  const char han_le[] = {0x2d, 0x4e};
  const char high_be[] = {static_cast<char>(0xd8), 0x3d};
  const char low_be[] = {static_cast<char>(0xde), 0x00};
  const char high_le[] = {0x3d, static_cast<char>(0xd8)};
  const char low_le[] = {0x00, static_cast<char>(0xde)};
  struct Case
  {
    ObCollationType collation;
    const char *bytes;
    uint8_t len;
  };
  const Case cases[] = {
    {CS_TYPE_UTF16_BIN, ascii_be, 2},
    {CS_TYPE_UTF16_BIN, han_be, 2},
    {CS_TYPE_UTF16_BIN, high_be, 2},
    {CS_TYPE_UTF16_BIN, low_be, 2},
    {CS_TYPE_UTF16_BIN, ascii_be, 1}, // Truncated code unit.
    {CS_TYPE_UTF16LE_BIN, ascii_le, 2},
    {CS_TYPE_UTF16LE_BIN, han_le, 2},
    {CS_TYPE_UTF16LE_BIN, high_le, 2},
    {CS_TYPE_UTF16LE_BIN, low_le, 2},
    {CS_TYPE_UTF16LE_BIN, ascii_le, 1}, // Truncated code unit.
  };
  for (const auto &test_case : cases) {
    CharType actual = CharType::CHINESE;
    ASSERT_EQ(OB_NOT_SUPPORTED, ObFTCharUtil::classify_first_char(
                                  test_case.collation, test_case.bytes, test_case.len, actual));
    EXPECT_EQ(CharType::CHINESE, actual);
  }
  CharType actual = CharType::CHINESE;
  ASSERT_EQ(OB_NOT_SUPPORTED,
            ObFTCharUtil::classify_first_char(CS_TYPE_UTF16_BIN, ascii_be, 0, actual));
  EXPECT_EQ(CharType::CHINESE, actual);
}

TEST_F(TestIKCharUtil, preserves_invalid_input_and_decode_errors)
{
  CharType actual = CharType::ENGLISH_LETTER;
  EXPECT_EQ(OB_INVALID_ARGUMENT,
            ObFTCharUtil::classify_first_char(CS_TYPE_UTF8MB4_BIN, nullptr, 1, actual));
  EXPECT_EQ(CharType::USELESS, actual);

  const char truncated_utf8[] = {static_cast<char>(0xe4), static_cast<char>(0xb8)};
  EXPECT_EQ(OB_UNEXPECT_INTERNAL_ERROR,
            ObFTCharUtil::classify_first_char(CS_TYPE_UTF8MB4_BIN, truncated_utf8, 2, actual));
  EXPECT_EQ(CharType::USELESS, actual);

  const char truncated_utf16[] = {'A'};
  EXPECT_EQ(OB_NOT_SUPPORTED,
            ObFTCharUtil::classify_first_char(CS_TYPE_UTF16_BIN, truncated_utf16, 1, actual));
  EXPECT_EQ(CharType::USELESS, actual);
}

TEST_F(TestIKCharUtil, utf8_decode_errors_and_unsupported_collation)
{
  CharType actual = CharType::CHINESE;
  const char invalid_utf8[] = {static_cast<char>(0xff)};
  EXPECT_EQ(OB_UNEXPECT_INTERNAL_ERROR,
            ObFTCharUtil::classify_first_char(CS_TYPE_UTF8MB4_BIN, invalid_utf8, 1, actual));
  EXPECT_EQ(CharType::USELESS, actual);

  const char ascii[] = {'A'};
  EXPECT_EQ(OB_UNEXPECT_INTERNAL_ERROR,
            ObFTCharUtil::classify_first_char(CS_TYPE_UTF8MB4_BIN, ascii, 0, actual));
  EXPECT_EQ(CharType::USELESS, actual);

  actual = CharType::CHINESE;
  EXPECT_EQ(OB_NOT_SUPPORTED,
            ObFTCharUtil::classify_first_char(CS_TYPE_INVALID, ascii, 1, actual));
  EXPECT_EQ(CharType::CHINESE, actual);

  EXPECT_EQ(OB_NOT_SUPPORTED,
            ObFTCharUtil::classify_first_char(CS_TYPE_INVALID, ascii, 0, actual));
  EXPECT_EQ(CharType::CHINESE, actual);
}

} // namespace storage
} // namespace oceanbase

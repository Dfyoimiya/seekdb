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

#include "storage/fts/ob_fts_stop_word.h"

namespace oceanbase
{
namespace storage
{
namespace
{
ObObjMeta make_varchar_meta(const ObCollationType collation)
{
  ObObjMeta meta;
  meta.set_varchar();
  meta.set_collation_type(collation);
  return meta;
}

class TestFTSStopWord : public ::testing::Test
{
protected:
  static void SetUpTestSuite()
  {
    ASSERT_EQ(OB_SUCCESS, ObCharset::init_charset());
  }

  void SetUp() override { ASSERT_EQ(OB_SUCCESS, checker_.init()); }
  void TearDown() override { checker_.destroy(); }

  ObStopWordChecker checker_;
};

TEST_F(TestFTSStopWord, checks_words_with_stopword_collation)
{
  bool is_stopword = false;
  ObFTWord stopword(3, "the", make_varchar_meta(ObCollationType::CS_TYPE_UTF8MB4_GENERAL_CI));
  ASSERT_EQ(OB_SUCCESS, checker_.check_stopword(stopword, is_stopword));
  EXPECT_TRUE(is_stopword);

  ObFTWord ordinary_word(5, "ocean", make_varchar_meta(ObCollationType::CS_TYPE_UTF8MB4_GENERAL_CI));
  is_stopword = true;
  ASSERT_EQ(OB_SUCCESS, checker_.check_stopword(ordinary_word, is_stopword));
  EXPECT_FALSE(is_stopword);
}

TEST_F(TestFTSStopWord, converts_other_collations_before_lookup)
{
  bool is_stopword = false;
  ObFTWord stopword(3, "the", make_varchar_meta(ObCollationType::CS_TYPE_UTF8MB4_BIN));
  ASSERT_EQ(OB_SUCCESS, checker_.check_stopword(stopword, is_stopword));
  EXPECT_TRUE(is_stopword);
}

TEST_F(TestFTSStopWord, keeps_converted_bytes_alive_during_lookup)
{
  // BINARY -> UTF8MB4 conversion allocates a copy before hash lookup.
  ObFTWord stopword(3, "The", make_varchar_meta(ObCollationType::CS_TYPE_BINARY));
  bool is_stopword = false;
  ASSERT_EQ(OB_SUCCESS, checker_.check_stopword(stopword, is_stopword));
  EXPECT_TRUE(is_stopword);
}

TEST_F(TestFTSStopWord, preserves_output_for_unsupported_source_charset)
{
  const char utf16le_word[] = {'t', '\0', 'h', '\0', 'e', '\0'};
  ObFTWord word(6, utf16le_word,
                make_varchar_meta(ObCollationType::CS_TYPE_UTF16LE_GENERAL_CI));
  bool is_stopword = true;
  EXPECT_EQ(OB_INVALID_ARGUMENT, checker_.check_stopword(word, is_stopword));
  EXPECT_TRUE(is_stopword);
}

TEST_F(TestFTSStopWord, preserves_output_when_source_collation_is_invalid)
{
  ObFTWord word(3, "the", make_varchar_meta(ObCollationType::CS_TYPE_INVALID));
  bool is_stopword = true;
  EXPECT_EQ(OB_INVALID_ARGUMENT, checker_.check_stopword(word, is_stopword));
  EXPECT_TRUE(is_stopword);
}

TEST(TestFTSStopWordWithoutInit, preserves_output_on_errors)
{
  ObStopWordChecker checker;
  bool is_stopword = true;
  ObFTWord word(3, "the", make_varchar_meta(ObCollationType::CS_TYPE_UTF8MB4_GENERAL_CI));
  EXPECT_EQ(OB_NOT_INIT, checker.check_stopword(word, is_stopword));
  EXPECT_TRUE(is_stopword);

  ASSERT_EQ(OB_SUCCESS, checker.init());
  ObFTWord empty_word;
  EXPECT_EQ(OB_INVALID_ARGUMENT, checker.check_stopword(empty_word, is_stopword));
  EXPECT_TRUE(is_stopword);
}

} // namespace
} // namespace storage
} // namespace oceanbase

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

// Focused tests for the competition read options (read_csv / read_json / glob) added on top of
// the reference file scan utilities:
//   * CSV header = false naming (column0..N)
//   * CSV delimiter / quote / escape (RFC4180 doubled quote and backslash style)
//   * CSV nullstr semantics (unquoted empty -> NULL, quoted empty stays "")
//   * CSV all_varchar
//   * duplicate header de-duplication (case insensitive)
//   * sample_size != -1 rejection
//   * JSONL format aliases (newline_delimited / ndjson) and json/array rejection
//   * GLOB canonicalization + glob_files matching, filtering and ordering
//   * options-aware reader open path
//
// The legacy/default-options behavior is covered by test_file_scan_utils.cpp, which must keep
// passing unchanged.

#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "share/ob_errno.h"
#include "sql/engine/basic/ob_file_scan_utils.h"

namespace oceanbase
{
namespace sql
{

class TempFile
{
public:
  explicit TempFile(const char *suffix)
  {
    const int suffix_len = static_cast<int>(strlen(suffix));
    const std::string path_template = std::string("/tmp/seekdb_file_scan_opt_XXXXXX") + suffix;
    std::vector<char> path(path_template.begin(), path_template.end());
    path.push_back('\0');
    const int fd = mkstemps(path.data(), suffix_len);
    EXPECT_GE(fd, 0);
    if (fd >= 0) {
      close(fd);
      path_ = path.data();
    }
  }
  ~TempFile()
  {
    if (!path_.empty()) {
      unlink(path_.c_str());
    }
  }
  void write(const std::string &content, bool append = false)
  {
    std::ofstream output(path_, std::ios::binary | (append ? std::ios::app : std::ios::trunc));
    ASSERT_TRUE(output.is_open());
    output << content;
    output.close();
  }
  const std::string &path() const { return path_; }

private:
  std::string path_;
};

class TempDir
{
public:
  TempDir()
  {
    char path_template[] = "/tmp/seekdb_file_scan_glob_XXXXXX";
    const char *created = mkdtemp(path_template);
    EXPECT_TRUE(nullptr != created);
    if (nullptr != created) {
      path_ = created;
    }
  }
  ~TempDir()
  {
    for (size_t i = 0; i < files_.size(); ++i) {
      unlink(files_[i].c_str());
    }
    for (size_t i = 0; i < sub_dirs_.size(); ++i) {
      rmdir(sub_dirs_[i].c_str());
    }
    if (!path_.empty()) {
      rmdir(path_.c_str());
    }
  }
  std::string file(const char *name, const std::string &content)
  {
    const std::string path = path_ + "/" + name;
    std::ofstream output(path.c_str(), std::ios::binary | std::ios::trunc);
    EXPECT_TRUE(output.is_open());
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
    output.close();
    files_.push_back(path);
    return path;
  }
  void sub_dir(const char *name)
  {
    const std::string path = path_ + "/" + name;
    EXPECT_EQ(0, mkdir(path.c_str(), 0777));
    sub_dirs_.push_back(path);
  }
  const std::string &path() const { return path_; }

private:
  std::string path_;
  std::vector<std::string> files_;
  std::vector<std::string> sub_dirs_;
};

struct InferResult
{
  InferResult()
    : columns_(), row_count_(0), canonical_path_(), actual_format_(ObFileFormat::INVALID),
      device_(0), inode_(0), file_size_(0), modified_time_ns_(0) {}
  std::vector<ObFileColumnSchema> columns_;
  int64_t row_count_;
  std::string canonical_path_;
  ObFileFormat actual_format_;
  uint64_t device_;
  uint64_t inode_;
  int64_t file_size_;
  int64_t modified_time_ns_;
};

int infer_with_options(const std::string &path,
                       const ObFileFormat requested_format,
                       const ObFileScanOptions &options,
                       InferResult &result)
{
  return ObFileScanUtils::infer_schema(path, requested_format, options, result.columns_,
                                       result.row_count_, result.canonical_path_,
                                       result.actual_format_, result.device_, result.inode_,
                                       result.file_size_, result.modified_time_ns_);
}

int read_all_rows(const InferResult &result,
                  const ObFileScanOptions &options,
                  std::vector<std::vector<ObFileCell>> &rows)
{
  int ret = OB_SUCCESS;
  rows.clear();
  ObFileScanReader reader;
  std::vector<int64_t> projections;
  for (size_t i = 0; i < result.columns_.size(); ++i) {
    projections.push_back(static_cast<int64_t>(i));
  }
  if (OB_FAIL(reader.open(result.canonical_path_, result.actual_format_, result.columns_,
                          options, result.device_, result.inode_, result.file_size_,
                          result.modified_time_ns_, projections))) {
  } else {
    while (OB_SUCC(ret)) {
      std::vector<ObFileCell> cells;
      ret = reader.get_next_row(cells);
      if (OB_SUCC(ret)) {
        rows.push_back(cells);
      }
    }
    if (OB_ITER_END == ret) {
      ret = OB_SUCCESS;
    }
    reader.close();
  }
  return ret;
}

// ---------------------------------------------------------------------------
// CSV: header = false naming + delimiter / quote / escape
// ---------------------------------------------------------------------------
TEST(TestFileScanOptions, csv_header_false_delimiter_quote_escape)
{
  TempFile file(".csv");
  file.write("1|'a|b'|x\n"
             "2||y\n"
             "3|'it\\'s'|z\n");
  ObFileScanOptions options;
  options.header_ = false;
  options.delimiter_ = '|';
  options.quote_ = '\'';
  options.escape_ = '\\';
  InferResult result;
  ASSERT_EQ(OB_SUCCESS, infer_with_options(file.path(), ObFileFormat::CSV, options, result));
  ASSERT_EQ(3, result.row_count_);
  ASSERT_EQ(3, result.columns_.size());
  EXPECT_EQ("column0", result.columns_[0].column_name_);
  EXPECT_EQ("column1", result.columns_[1].column_name_);
  EXPECT_EQ("column2", result.columns_[2].column_name_);
  EXPECT_EQ(ObFileColumnType::BIGINT, result.columns_[0].type_);
  EXPECT_EQ(ObFileColumnType::VARCHAR, result.columns_[1].type_);
  EXPECT_EQ(ObFileColumnType::VARCHAR, result.columns_[2].type_);
  EXPECT_EQ("CSV/VARCHAR", result.columns_[1].source_type_name_);

  std::vector<std::vector<ObFileCell>> rows;
  ASSERT_EQ(OB_SUCCESS, read_all_rows(result, options, rows));
  ASSERT_EQ(3u, rows.size());
  EXPECT_EQ("a|b", rows[0][1].string_value_);
  EXPECT_TRUE(rows[1][1].is_null_);      // unquoted empty field with default nullstr
  EXPECT_EQ("it's", rows[2][1].string_value_);

  // RFC4180 doubled quote (escape == quote) still works with a custom quote character
  TempFile doubled(".csv");
  doubled.write("'a''b'\n");
  ObFileScanOptions doubled_options;
  doubled_options.header_ = false;
  doubled_options.quote_ = '\'';
  doubled_options.escape_ = '\'';
  InferResult doubled_result;
  ASSERT_EQ(OB_SUCCESS,
            infer_with_options(doubled.path(), ObFileFormat::CSV, doubled_options,
                               doubled_result));
  std::vector<std::vector<ObFileCell>> doubled_rows;
  ASSERT_EQ(OB_SUCCESS, read_all_rows(doubled_result, doubled_options, doubled_rows));
  ASSERT_EQ(1u, doubled_rows.size());
  ASSERT_EQ(1u, doubled_rows[0].size());
  EXPECT_EQ("a'b", doubled_rows[0][0].string_value_);
}

// ---------------------------------------------------------------------------
// CSV: nullstr semantics (quoted empty string is not NULL)
// ---------------------------------------------------------------------------
TEST(TestFileScanOptions, csv_nullstr_and_quoted_empty)
{
  TempFile file(".csv");
  file.write("a,b,c\n"
             "NULL,NULL,NULL\n"
             "1,\"NULL\",\n");
  ObFileScanOptions options;
  options.null_str_ = ObString::make_string("NULL");
  InferResult result;
  ASSERT_EQ(OB_SUCCESS, infer_with_options(file.path(), ObFileFormat::CSV, options, result));
  ASSERT_EQ(3, result.columns_.size());
  ASSERT_EQ(2, result.row_count_);
  EXPECT_EQ(ObFileColumnType::BIGINT, result.columns_[0].type_);
  EXPECT_EQ(ObFileColumnType::VARCHAR, result.columns_[1].type_);
  EXPECT_EQ(ObFileColumnType::VARCHAR, result.columns_[2].type_);
  EXPECT_TRUE(result.columns_[0].nullable_);
  EXPECT_TRUE(result.columns_[1].nullable_);
  EXPECT_TRUE(result.columns_[2].nullable_);

  std::vector<std::vector<ObFileCell>> rows;
  ASSERT_EQ(OB_SUCCESS, read_all_rows(result, options, rows));
  ASSERT_EQ(2u, rows.size());
  EXPECT_TRUE(rows[0][0].is_null_);
  EXPECT_TRUE(rows[0][1].is_null_);
  EXPECT_TRUE(rows[0][2].is_null_);
  EXPECT_EQ(1, rows[1][0].int_value_);
  EXPECT_FALSE(rows[1][1].is_null_);      // quoted "NULL" is the string NULL, not SQL NULL
  EXPECT_EQ("NULL", rows[1][1].string_value_);
  EXPECT_FALSE(rows[1][2].is_null_);      // with a custom nullstr an empty field is ""
  EXPECT_EQ("", rows[1][2].string_value_);

  // quoted empty field with the default (empty) nullstr is an empty string, not NULL
  TempFile quoted_empty(".csv");
  quoted_empty.write("x,y\n1,\"\"\n");
  ObFileScanOptions default_options;
  InferResult quoted_empty_result;
  ASSERT_EQ(OB_SUCCESS,
            infer_with_options(quoted_empty.path(), ObFileFormat::CSV, default_options,
                               quoted_empty_result));
  std::vector<std::vector<ObFileCell>> quoted_empty_rows;
  ASSERT_EQ(OB_SUCCESS,
            read_all_rows(quoted_empty_result, default_options, quoted_empty_rows));
  ASSERT_EQ(1u, quoted_empty_rows.size());
  EXPECT_FALSE(quoted_empty_rows[0][1].is_null_);
  EXPECT_EQ("", quoted_empty_rows[0][1].string_value_);
}

// ---------------------------------------------------------------------------
// CSV: all_varchar keeps nullability and exposes textual values
// ---------------------------------------------------------------------------
TEST(TestFileScanOptions, csv_all_varchar)
{
  TempFile file(".csv");
  file.write("id,score,day\n"
             "1,2.5,2026-07-31\n"
             "2,,\n");
  ObFileScanOptions options;
  options.all_varchar_ = true;
  InferResult result;
  ASSERT_EQ(OB_SUCCESS, infer_with_options(file.path(), ObFileFormat::CSV, options, result));
  ASSERT_EQ(3, result.columns_.size());
  for (size_t i = 0; i < result.columns_.size(); ++i) {
    EXPECT_EQ(ObFileColumnType::VARCHAR, result.columns_[i].type_);
    EXPECT_EQ("CSV/VARCHAR", result.columns_[i].source_type_name_);
  }
  EXPECT_FALSE(result.columns_[0].nullable_);
  EXPECT_TRUE(result.columns_[1].nullable_);
  EXPECT_TRUE(result.columns_[2].nullable_);
  std::vector<std::vector<ObFileCell>> rows;
  ASSERT_EQ(OB_SUCCESS, read_all_rows(result, options, rows));
  ASSERT_EQ(2u, rows.size());
  EXPECT_EQ("1", rows[0][0].string_value_);
  EXPECT_EQ("2.5", rows[0][1].string_value_);
  EXPECT_EQ("2026-07-31", rows[0][2].string_value_);
  EXPECT_TRUE(rows[1][1].is_null_);
  EXPECT_TRUE(rows[1][2].is_null_);
}

// ---------------------------------------------------------------------------
// CSV: duplicate header de-duplication is case insensitive
// ---------------------------------------------------------------------------
TEST(TestFileScanOptions, csv_duplicate_header)
{
  TempFile file(".csv");
  file.write("id,ID,Id,id\n"
             "1,2,3,4\n");
  ObFileScanOptions options;
  InferResult result;
  ASSERT_EQ(OB_SUCCESS, infer_with_options(file.path(), ObFileFormat::CSV, options, result));
  ASSERT_EQ(4, result.columns_.size());
  EXPECT_EQ("id", result.columns_[0].column_name_);
  EXPECT_EQ("ID__2", result.columns_[1].column_name_);
  EXPECT_EQ("Id__3", result.columns_[2].column_name_);
  EXPECT_EQ("id__4", result.columns_[3].column_name_);
}

// ---------------------------------------------------------------------------
// sample_size contract and JSONL format aliases
// ---------------------------------------------------------------------------
TEST(TestFileScanOptions, sample_size_and_format_names)
{
  TempFile csv(".csv");
  csv.write("a\n1\n");
  ObFileScanOptions options;
  options.sample_size_ = 10;
  InferResult result;
  EXPECT_EQ(OB_NOT_SUPPORTED,
            infer_with_options(csv.path(), ObFileFormat::CSV, options, result));

  ObFileFormat format = ObFileFormat::INVALID;
  EXPECT_EQ(OB_SUCCESS, ObFileScanUtils::parse_format("csv", format));
  EXPECT_EQ(ObFileFormat::CSV, format);
  EXPECT_EQ(OB_SUCCESS, ObFileScanUtils::parse_format("jsonl", format));
  EXPECT_EQ(ObFileFormat::JSONL, format);
  EXPECT_EQ(OB_SUCCESS, ObFileScanUtils::parse_format("NEWLINE_DELIMITED", format));
  EXPECT_EQ(ObFileFormat::JSONL, format);
  EXPECT_EQ(OB_SUCCESS, ObFileScanUtils::parse_format("ndjson", format));
  EXPECT_EQ(ObFileFormat::JSONL, format);
  // a whole-file json array is not supported by the line-delimited reader
  EXPECT_EQ(OB_NOT_SUPPORTED, ObFileScanUtils::parse_format("json", format));
  EXPECT_EQ(ObFileFormat::INVALID, format);
  EXPECT_EQ(OB_NOT_SUPPORTED, ObFileScanUtils::parse_format("array", format));

  // options-aware inference of a JSONL file ignores csv-only options but must work
  TempFile jsonl(".jsonl");
  jsonl.write("{\"id\":1,\"name\":\"alice\"}\n"
              "{\"id\":2,\"extra\":true}\n");
  ObFileScanOptions jsonl_options;
  jsonl_options.header_ = false;  // ignored for jsonl
  InferResult jsonl_result;
  ASSERT_EQ(OB_SUCCESS,
            infer_with_options(jsonl.path(), ObFileFormat::JSONL, jsonl_options,
                               jsonl_result));
  EXPECT_EQ(2, jsonl_result.row_count_);
  EXPECT_EQ(3, jsonl_result.columns_.size());
  EXPECT_EQ(ObFileColumnType::BIGINT, jsonl_result.columns_[0].type_);
}

// ---------------------------------------------------------------------------
// GLOB: canonicalization, matching, filtering and deterministic ordering
// ---------------------------------------------------------------------------
TEST(TestFileScanOptions, glob_canonicalize_and_list)
{
  TempDir dir;
  ASSERT_FALSE(dir.path().empty());
  dir.file("b.csv", "b\n1\n");
  dir.file("a.csv", "a\n1\n");
  dir.file("c.txt", "c\n1\n");
  dir.sub_dir("sub");

  // /tmp may be a symlink on some platforms: compare against the canonicalized directory
  std::string canonical_dir;
  ASSERT_EQ(OB_SUCCESS, ObFileScanUtils::canonicalize_path(dir.path(), canonical_dir));
  std::string canonical_pattern;
  ASSERT_EQ(OB_SUCCESS,
            ObFileScanUtils::canonicalize_glob_pattern(dir.path() + "/*.csv",
                                                       canonical_pattern));
  EXPECT_EQ(canonical_dir + "/*.csv", canonical_pattern);

  std::vector<std::string> files;
  ASSERT_EQ(OB_SUCCESS, ObFileScanUtils::glob_files(canonical_pattern, files));
  ASSERT_EQ(2u, files.size());
  EXPECT_EQ(canonical_dir + "/a.csv", files[0]);
  EXPECT_EQ(canonical_dir + "/b.csv", files[1]);

  // '*' lists regular files only (the sub directory is filtered out), sorted
  ASSERT_EQ(OB_SUCCESS,
            ObFileScanUtils::canonicalize_glob_pattern(dir.path() + "/*", canonical_pattern));
  ASSERT_EQ(OB_SUCCESS, ObFileScanUtils::glob_files(canonical_pattern, files));
  ASSERT_EQ(3u, files.size());
  EXPECT_EQ(canonical_dir + "/a.csv", files[0]);
  EXPECT_EQ(canonical_dir + "/b.csv", files[1]);
  EXPECT_EQ(canonical_dir + "/c.txt", files[2]);

  // '?' and '[]' are fnmatch style
  ASSERT_EQ(OB_SUCCESS,
            ObFileScanUtils::canonicalize_glob_pattern(dir.path() + "/?.csv",
                                                       canonical_pattern));
  ASSERT_EQ(OB_SUCCESS, ObFileScanUtils::glob_files(canonical_pattern, files));
  EXPECT_EQ(2u, files.size());
  ASSERT_EQ(OB_SUCCESS,
            ObFileScanUtils::canonicalize_glob_pattern(dir.path() + "/[ab].csv",
                                                       canonical_pattern));
  ASSERT_EQ(OB_SUCCESS, ObFileScanUtils::glob_files(canonical_pattern, files));
  EXPECT_EQ(2u, files.size());

  // no match is a valid empty result
  ASSERT_EQ(OB_SUCCESS,
            ObFileScanUtils::canonicalize_glob_pattern(dir.path() + "/*.parquet",
                                                       canonical_pattern));
  ASSERT_EQ(OB_SUCCESS, ObFileScanUtils::glob_files(canonical_pattern, files));
  EXPECT_TRUE(files.empty());

  // relative patterns and non-existent directories are rejected deterministically
  EXPECT_NE(OB_SUCCESS, ObFileScanUtils::canonicalize_glob_pattern("relative/*.csv",
                                                                   canonical_pattern));
  EXPECT_NE(OB_SUCCESS, ObFileScanUtils::canonicalize_glob_pattern("/tmp/definitely_missing_dir_fso/*.csv",
                                                                   canonical_pattern));
  EXPECT_NE(OB_SUCCESS, ObFileScanUtils::canonicalize_glob_pattern("", canonical_pattern));
}

// ---------------------------------------------------------------------------
// options-aware reader: same rules as inference, rescan keeps working
// ---------------------------------------------------------------------------
TEST(TestFileScanOptions, options_aware_reader)
{
  TempFile file(".csv");
  file.write("1;alpha;NULL\n"
             "2;beta;x\n");
  ObFileScanOptions options;
  options.header_ = false;
  options.delimiter_ = ';';
  options.null_str_ = ObString::make_string("NULL");
  InferResult result;
  ASSERT_EQ(OB_SUCCESS, infer_with_options(file.path(), ObFileFormat::CSV, options, result));
  ASSERT_EQ(3, result.columns_.size());
  EXPECT_EQ(ObFileColumnType::BIGINT, result.columns_[0].type_);
  EXPECT_EQ(ObFileColumnType::VARCHAR, result.columns_[1].type_);
  EXPECT_EQ(ObFileColumnType::VARCHAR, result.columns_[2].type_);

  std::vector<std::vector<ObFileCell>> rows;
  ASSERT_EQ(OB_SUCCESS, read_all_rows(result, options, rows));
  ASSERT_EQ(2u, rows.size());
  EXPECT_EQ(1, rows[0][0].int_value_);
  EXPECT_EQ("alpha", rows[0][1].string_value_);
  EXPECT_TRUE(rows[0][2].is_null_);
  EXPECT_EQ(2, rows[1][0].int_value_);
  EXPECT_EQ("x", rows[1][2].string_value_);

  // rescan replays the same rows
  ObFileScanReader reader;
  std::vector<int64_t> projections;
  for (size_t i = 0; i < result.columns_.size(); ++i) {
    projections.push_back(static_cast<int64_t>(i));
  }
  ASSERT_EQ(OB_SUCCESS, reader.open(result.canonical_path_, result.actual_format_,
                                    result.columns_, options, result.device_, result.inode_,
                                    result.file_size_, result.modified_time_ns_, projections));
  std::vector<ObFileCell> cells;
  ASSERT_EQ(OB_SUCCESS, reader.get_next_row(cells));
  EXPECT_EQ(1, cells[0].int_value_);
  ASSERT_EQ(OB_SUCCESS, reader.rescan());
  ASSERT_EQ(OB_SUCCESS, reader.get_next_row(cells));
  EXPECT_EQ(1, cells[0].int_value_);
  ASSERT_EQ(OB_SUCCESS, reader.get_next_row(cells));
  EXPECT_EQ(2, cells[0].int_value_);
  EXPECT_EQ(OB_ITER_END, reader.get_next_row(cells));
  reader.close();
}

} // namespace sql
} // namespace oceanbase

int main(int argc, char **argv)
{
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

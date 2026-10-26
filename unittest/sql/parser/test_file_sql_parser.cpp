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

// Syntax coverage for the "file as database" (file SQL) SQL surface:
//   * DuckDB-compatible table functions read_csv / read_json / read_ndjson / read_parquet / glob
//     with named options and optional [AS] aliases,
//   * DESCRIBE SELECT ... (column metadata, distinct from EXPLAIN),
//   * COPY relation|(query) TO 'path' [(...)|WITH (...)] option lists.
//
// This test only exercises the SQL parser (no session/resolver needed). Validation that is
// performed by the resolver (e.g. `read_csv(path, 'xml')` must be accepted by the parser and
// then rejected with mysql error 1064, or `sample_size != -1` -> 1235) is covered by the
// end-to-end mysqltest suite instead.

#include <gtest/gtest.h>

#include "lib/allocator/page_arena.h"
#include "lib/string/ob_string.h"
#include "common/sql_mode/ob_sql_mode.h"
#include "share/ob_errno.h"
#include "sql/parser/ob_parser.h"
#include "sql/parser/parse_node.h"

namespace oceanbase
{
namespace sql
{

namespace
{

// Parse one statement and report the root parse node type when parsing succeeded.
int parse_one_stmt(const char *sql, ObItemType &stmt_type)
{
  ObArenaAllocator allocator;
  ObParser parser(allocator, DEFAULT_MYSQL_MODE);
  ParseResult parse_result;
  int ret = parser.parse(common::ObString::make_string(sql), parse_result);
  stmt_type = T_INVALID;
  if (OB_SUCCESS == ret && NULL != parse_result.result_tree_) {
    if (parse_result.result_tree_->num_child_ >= 1) {
      ParseNode *stmt_node = parse_result.result_tree_->children_[0];
      if (NULL != stmt_node) {
        stmt_type = stmt_node->type_;
      }
    }
  }
  parser.free_result(parse_result);
  return ret;
}

void expect_parse_ok(const char *sql)
{
  ObItemType stmt_type = T_INVALID;
  EXPECT_EQ(OB_SUCCESS, parse_one_stmt(sql, stmt_type)) << "sql: " << sql;
}

void expect_parse_fail(const char *sql)
{
  ObItemType stmt_type = T_INVALID;
  EXPECT_NE(OB_SUCCESS, parse_one_stmt(sql, stmt_type)) << "sql: " << sql;
}

// Parse `sql` and check that the file SQL node of `expected_type` (the only FROM table for
// read_*/glob statements, or the COPY statement itself) is marked non-parameterizable.
bool probe_file_node_not_param(const char *sql, const ObItemType expected_type)
{
  ObArenaAllocator allocator;
  ObParser parser(allocator, DEFAULT_MYSQL_MODE);
  ParseResult parse_result;
  bool bret = false;
  int ret = parser.parse(common::ObString::make_string(sql), parse_result);
  if (OB_SUCCESS == ret && NULL != parse_result.result_tree_
      && parse_result.result_tree_->num_child_ >= 1) {
    ParseNode *stmt = parse_result.result_tree_->children_[0];
    ParseNode *node = NULL;
    if (NULL != stmt) {
      if (T_COPY_STMT == expected_type) {
        node = stmt;
      } else if (T_SELECT == stmt->type_ && stmt->num_child_ > 4
                 && NULL != stmt->children_[4] && stmt->children_[4]->num_child_ > 0) {
        node = stmt->children_[4]->children_[0];
      }
    }
    bret = (NULL != node && expected_type == node->type_ && node->is_tree_not_param_);
  }
  parser.free_result(parse_result);
  return bret;
}

} // anonymous namespace

// 17 positive syntax cases for the new file SQL surface.
TEST(FileSqlParserTest, positive_syntax)
{
  // 1. basic read_csv without alias (public test uses this form)
  expect_parse_ok("select * from read_csv('/p/x.csv')");
  // 2. alias without AS, and qualified column reference
  expect_parse_ok("select f.id from read_csv('/p/x.csv') f");
  // 3. alias with AS
  expect_parse_ok("select * from read_csv('/p/x.csv') as f");
  // 4. named options: header / delimiter
  expect_parse_ok("select * from read_csv('/p/x.csv', header=true, delimiter='|')");
  // 5. named options: quote / escape / nullstr
  expect_parse_ok("select * from read_csv('/p/x.csv', quote='\"', escape='\"', nullstr='NULL')");
  // 6. named option: all_varchar
  expect_parse_ok("select * from read_csv('/p/x.csv', all_varchar=true)");
  // 7. named option: sample_size = -1 (only -1 is accepted by the resolver)
  expect_parse_ok("select * from read_csv('/p/x.csv', sample_size=-1)");
  // 8. read_json with the public test's format value
  expect_parse_ok("select * from read_json('/p/x.jsonl', format='newline_delimited')");
  // 9. read_ndjson, no options
  expect_parse_ok("select * from read_ndjson('/p/x.jsonl')");
  // 10. read_parquet
  expect_parse_ok("select * from read_parquet('/p/x.parquet')");
  // 11. joining two file tables (cross-format, aliases + USING)
  expect_parse_ok("select * from read_csv('/p/a.csv') a "
                  "join read_parquet('/p/b.parquet') b using(id)");
  // 12. glob with alias-free form
  expect_parse_ok("select * from glob('/p/*')");
  // 13. DESCRIBE SELECT
  expect_parse_ok("describe select * from read_csv('/p/x.csv')");
  // 14. EXPLAIN must keep working (it is not rewritten into DESCRIBE)
  expect_parse_ok("explain select * from read_csv('/p/x.csv')");
  // 15. COPY table form with parenthesized options
  expect_parse_ok("copy t to '/p/o.csv' (format csv, header)");
  // 16. COPY table + column list + WITH options
  expect_parse_ok("copy t (id, name) to '/p/o.csv' with (format csv, header)");
  // 17. COPY query form with several options
  expect_parse_ok("copy (select * from read_csv('/p/x.csv')) "
                  "to '/p/o.csv' (format csv, header, nullstr 'NULL')");

  // Additional parse-level properties required by the competition semantics:
  // a positional format argument is accepted syntactically; the resolver turns a bad value into
  // mysql error 1064, so the parser must NOT fail here.
  expect_parse_ok("select * from read_csv('/p/x.csv', 'xml')");
  // the new function keywords stay usable as ordinary identifiers
  expect_parse_ok("select read_csv, read_json, read_ndjson, read_parquet, glob from t");
  // COPY can be used with an empty option list and without a column list
  expect_parse_ok("copy t to '/p/o.csv'");
}

// The statement-level node types are the contract with the resolver: DESCRIBE SELECT must be
// distinguishable from EXPLAIN SELECT, and COPY must produce its own statement node.
TEST(FileSqlParserTest, statement_node_types)
{
  ObItemType stmt_type = T_INVALID;

  ASSERT_EQ(OB_SUCCESS, parse_one_stmt("describe select * from read_csv('/p/x.csv')",
                                       stmt_type));
  EXPECT_EQ(T_DESCRIBE_SELECT, stmt_type);

  ASSERT_EQ(OB_SUCCESS, parse_one_stmt("desc select * from read_csv('/p/x.csv')", stmt_type));
  EXPECT_EQ(T_DESCRIBE_SELECT, stmt_type);

  ASSERT_EQ(OB_SUCCESS, parse_one_stmt("explain select * from read_csv('/p/x.csv')", stmt_type));
  EXPECT_EQ(T_EXPLAIN, stmt_type);

  ASSERT_EQ(OB_SUCCESS, parse_one_stmt("copy t to '/p/o.csv' (format csv, header)", stmt_type));
  EXPECT_EQ(T_COPY_STMT, stmt_type);

  ASSERT_EQ(OB_SUCCESS, parse_one_stmt("copy (select * from read_csv('/p/x.csv')) "
                                       "to '/p/o.csv' (format csv)", stmt_type));
  EXPECT_EQ(T_COPY_STMT, stmt_type);

  ASSERT_EQ(OB_SUCCESS, parse_one_stmt("select * from read_csv('/p/x.csv')", stmt_type));
  EXPECT_EQ(T_SELECT, stmt_type);
}

// File SQL tables are resolved from literal constants (path/format/options), so their parse
// subtrees must be excluded from plan-cache parameterization: is_tree_not_param_ prevents the
// parameterizer from turning the path or option values into '?'.
TEST(FileSqlParserTest, file_nodes_are_not_parameterizable)
{
  EXPECT_TRUE(probe_file_node_not_param(
      "select count(*) from read_csv('/p/x.csv', header=true, sample_size=-1)",
      T_FILE_READ_TABLE));
  EXPECT_TRUE(probe_file_node_not_param(
      "select * from read_json('/p/x.jsonl', format='newline_delimited')",
      T_FILE_READ_TABLE));
  EXPECT_TRUE(probe_file_node_not_param(
      "select substring_index(file, '/', -1) from glob('/p/*')", T_GLOB_TABLE));
  EXPECT_TRUE(probe_file_node_not_param(
      "copy t to '/p/o.csv' (format csv, header, nullstr 'NULL')", T_COPY_STMT));
  EXPECT_TRUE(probe_file_node_not_param(
      "copy (select * from read_csv('/p/x.csv')) to '/p/o.csv' (format csv)",
      T_COPY_STMT));
}

// Negative cases: the old (upstream reference) FILE_* table functions are intentionally not
// part of the competition SQL surface and must fail to parse; a read_* call without the
// mandatory path argument is a syntax error as well.
TEST(FileSqlParserTest, negative_syntax)
{
  expect_parse_fail("select * from read_csv()");
  expect_parse_fail("select * from glob()");
  expect_parse_fail("select * from file_scan('/tmp/orders.csv') as f");
  expect_parse_fail("select * from file_list('/tmp') as files");
  expect_parse_fail("select * from file_schema('/tmp/orders.csv') schema_info");
  expect_parse_fail("select * from read_csv('/p/x.csv', header=true");
}

} // namespace sql
} // namespace oceanbase

int main(int argc, char **argv)
{
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

/*
 * Copyright (c) 2025 OceanBase.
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

#pragma once

#include "lib/string/ob_sql_string.h"
#include "lib/string/ob_string.h"

namespace oceanbase
{
namespace sql
{

// Append an identifier quoted with MySQL backticks, doubling embedded backticks.
inline int ai_column_append_escaped_identifier(common::ObSqlString &sql,
                                               const common::ObString &name)
{
  int ret = sql.append("`");
  for (int64_t i = 0; OB_SUCC(ret) && i < name.length(); ++i) {
    if ('`' == name.ptr()[i]) {
      ret = sql.append("``");
    } else {
      ret = sql.append(name.ptr() + i, 1);
    }
  }
  if (OB_SUCC(ret)) {
    ret = sql.append("`");
  }
  return ret;
}

// Append a scalar SQL expression that reconstructs the exact UTF-8 bytes without
// depending on NO_BACKSLASH_ESCAPES or the current connection's escape rules.
// This expression is safe both as a task-table value and inside a generated predicate.
inline int ai_column_append_sql_string_literal(common::ObSqlString &sql,
                                               const common::ObString &value)
{
  static const char HEX[] = "0123456789ABCDEF";
  int ret = sql.append("CONVERT(X'");
  for (int64_t i = 0; OB_SUCC(ret) && i < value.length(); ++i) {
    const unsigned char c = static_cast<unsigned char>(value.ptr()[i]);
    const char digits[2] = {HEX[c >> 4], HEX[c & 0x0f]};
    ret = sql.append(digits, 2);
  }
  if (OB_SUCC(ret)) {
    ret = sql.append("' USING utf8mb4)");
  }
  return ret;
}

// Append the canonical SQL value used inside an AI rowkey predicate. Binary
// keys use a binary hex literal; character keys use the column-compatible
// UTF-8 conversion. Both forms preserve the original bytes and are mode-safe.
inline int ai_column_append_rowkey_string_value(common::ObSqlString &sql,
                                                const common::ObString &value,
                                                const bool is_binary)
{
  static const char HEX[] = "0123456789ABCDEF";
  int ret = is_binary ? sql.append("X'") : sql.append("CONVERT(X'");
  for (int64_t i = 0; OB_SUCC(ret) && i < value.length(); ++i) {
    const unsigned char c = static_cast<unsigned char>(value.ptr()[i]);
    const char digits[2] = {HEX[c >> 4], HEX[c & 0x0f]};
    ret = sql.append(digits, 2);
  }
  if (OB_SUCC(ret)) {
    ret = is_binary ? sql.append("'") : sql.append("' USING utf8mb4)");
  }
  return ret;
}

} // namespace sql
} // namespace oceanbase

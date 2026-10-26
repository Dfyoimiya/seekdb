/**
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

#include "lib/ob_define.h"
#include "lib/atomic/ob_atomic.h"
#include "lib/time/ob_time_utility.h"
#include "lib/string/ob_string.h"
#include "lib/oblog/ob_log_module.h"
#include "share/schema/ob_table_schema.h"
#include "share/schema/ai_column_schema.h"
#include <cstdio>

namespace oceanbase
{
namespace sql
{

// Persisted values of the AI column hidden state column (__ai_state_<col>).
// Design §4.2 / worker contract: 1=PENDING, 2=READY, 3=FAILED (terminal failure
// keeps the result column NULL). NOTE: this is NOT the task-table state enum.
enum class AiColumnHiddenState : int64_t
{
  PENDING = 1,
  READY = 2,
  FAILED = 3,
};

// Persisted values of __all_ai_column_task.state (task-table state machine):
// 1=PENDING, 2=RUNNING (claimed), 3=RETRY_WAIT. Terminal states delete the row.
enum class AiColumnTaskRowState : int64_t
{
  PENDING = 1,
  RUNNING = 2,
  RETRY_WAIT = 3,
};

// Generate the request id of one row change. All AI columns of the same row
// change share one request id, and every new change gets a larger id so a late
// worker response for an old request can never overwrite a newer result.
// Composed of the current time in microseconds (high bits) plus a process-local
// monotonic counter (low 20 bits), so it stays unique across restarts in
// practice. Thread safe (ATOMIC_BCAS).
inline uint64_t generate_ai_column_request_id()
{
  static uint64_t s_last_request_id = 0;
  const uint64_t now_us = static_cast<uint64_t>(ObTimeUtility::current_time());
  // Hidden request column + task-table request_id are signed BIGINT: keep the
  // generated id in the positive 63-bit range (temporal ordering preserved).
  const uint64_t base = ((now_us - 1700000000000000ULL) << 20) & 0x7FFFFFFFFFFFFFFFULL;
  uint64_t old_id = 0;
  uint64_t new_id = 0;
  do {
    old_id = ATOMIC_LOAD(&s_last_request_id);
    new_id = (old_id < base) ? (base | 1) : (old_id + 1);
  } while (!ATOMIC_BCAS(&s_last_request_id, old_id, new_id));
  return new_id;
}

// Resolve one hidden sibling column id of an AI column.
// The persisted catalog may (in an integration build) carry hidden column ids as
// 0 even though the table schema has the hidden columns; DDL always names them
// deterministically as __ai_state_<column_id>, __ai_request_<column_id>,
// __ai_spec_<column_id>. Prefer the catalog ids when valid, otherwise resolve by
// name and warn (the fallback is defensive, never silent).
inline int resolve_one_ai_hidden_column_id(
    const share::schema::ObTableSchema &table_schema,
    const int64_t ai_column_id,
    const char *name_prefix,
    const char *role_tag,
    const uint64_t provided_id,
    uint64_t &resolved_id)
{
  int ret = OB_SUCCESS;
  resolved_id = provided_id;
  const share::schema::ObColumnSchemaV2 *column_schema = NULL;
  if (0 != provided_id && OB_INVALID_ID != provided_id) {
    column_schema = table_schema.get_column_schema(provided_id);
  }
  if (OB_ISNULL(column_schema)) {
    char column_name[128];
    const int64_t name_len = snprintf(column_name, sizeof(column_name), "%s%ld",
                                      name_prefix, ai_column_id);
    if (OB_UNLIKELY(name_len <= 0 || name_len >= static_cast<int64_t>(sizeof(column_name)))) {
      ret = OB_ERR_UNEXPECTED;
      LOG_WARN("ai column: ai hidden column name too long", K(ai_column_id), K(name_prefix));
    } else if (OB_ISNULL(column_schema = table_schema.get_column_schema(
                             common::ObString(static_cast<int32_t>(name_len), column_name)))) {
      ret = OB_ERR_UNEXPECTED;
      LOG_WARN("ai column: ai hidden column not found", K(ai_column_id), K(name_prefix));
    } else {
      resolved_id = column_schema->get_column_id();
      LOG_WARN("ai column hidden id missing in catalog, resolved by name", K(ai_column_id),
               K(role_tag), K(provided_id), K(resolved_id));
    }
  }
  return ret;
}

// Resolve the three hidden sibling column ids of one AI column definition.
inline int resolve_ai_hidden_column_ids(
    const share::schema::ObTableSchema &table_schema,
    const share::schema::ObAiColumnSchema &ai_column,
    uint64_t &state_column_id,
    uint64_t &request_column_id,
    uint64_t &result_spec_column_id)
{
  int ret = OB_SUCCESS;
  const int64_t ai_column_id = static_cast<int64_t>(ai_column.get_column_id());
  if (OB_FAIL(resolve_one_ai_hidden_column_id(table_schema, ai_column_id, "__ai_state_", "state",
                                              ai_column.get_state_column_id(),
                                              state_column_id))) {
  } else if (OB_FAIL(resolve_one_ai_hidden_column_id(table_schema, ai_column_id, "__ai_request_",
                                                     "request",
                                                     ai_column.get_request_column_id(),
                                                     request_column_id))) {
  } else if (OB_FAIL(resolve_one_ai_hidden_column_id(table_schema, ai_column_id, "__ai_spec_", "spec",
                                                     ai_column.get_result_spec_column_id(),
                                                     result_spec_column_id))) {
  }
  return ret;
}

} // namespace sql
} // namespace oceanbase

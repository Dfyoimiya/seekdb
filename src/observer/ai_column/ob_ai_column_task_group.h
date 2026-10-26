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

#include "lib/allocator/page_arena.h"
#include "lib/container/ob_se_array.h"
#include "lib/string/ob_string.h"
#include "lib/utility/ob_print_utils.h"

namespace oceanbase
{
namespace observer
{

// One task-table row of a claim group: one AI column of one source row.
struct ObAiColumnTaskEntry
{
public:
  ObAiColumnTaskEntry() : column_id_(0), definition_version_(0), retry_count_(0), result_state_(0) {}
  ObAiColumnTaskEntry(const int64_t column_id,
                      const int64_t definition_version,
                      const int64_t retry_count,
                      const int64_t result_state,
                      const common::ObString &result_value)
      : column_id_(column_id),
        definition_version_(definition_version),
        retry_count_(retry_count),
        result_state_(result_state),
        result_value_(result_value)
  {}
  TO_STRING_KV(K_(column_id), K_(definition_version), K_(retry_count), K_(result_state), K_(rowkey_predicate));

  int64_t column_id_;
  int64_t definition_version_;
  int64_t retry_count_;
  int64_t result_state_;
  common::ObString result_value_;
  // SQL text of the PK equality predicate, owned by ObAiColumnTaskGroup::allocator_.
  common::ObString rowkey_predicate_;
};

struct ObAiColumnTaskStage
{
  // ObSEArray needs a default-constructible element type.
  ObAiColumnTaskStage() : column_id_(0), result_state_(0), result_value_() {}
  ObAiColumnTaskStage(const int64_t column_id,
                      const int64_t result_state,
                      const common::ObString &result_value)
      : column_id_(column_id), result_state_(result_state), result_value_(result_value) {}
  int64_t column_id_;
  int64_t result_state_;
  common::ObString result_value_;
};

// One claimable/publication unit: every task row that shares one request_id
// (all AI columns of one source-row change). Owned by the worker poller and the
// executor pool; not copyable (deep-copied strings live in allocator_).
class ObAiColumnTaskGroup
{
public:
  ObAiColumnTaskGroup()
      : allocator_("AiColTaskGrp"),
        table_id_(0),
        request_id_(0),
        claim_token_(0),
        database_name_(),
        rowkey_predicate_(),
        entries_()
  {}
  ~ObAiColumnTaskGroup() = default;

  // NOTE(Lead inline unblock): definitions are inline here because no
  // ob_ai_column_task_group.cpp exists in the current build inventory. Formats are
  // allocator-owned deep copies so the group is safe to hand to the thread pool.
  int init(const int64_t table_id,
           const uint64_t request_id,
           const int64_t claim_token,
           const common::ObString &database_name)
  {
    int ret = common::OB_SUCCESS;
    table_id_ = table_id;
    request_id_ = request_id;
    claim_token_ = claim_token;
    if (OB_FAIL(deep_copy_string(database_name, database_name_))) {
      LOG_WARN("failed to copy ai column group database name", KR(ret));
    }
    return ret;
  }
  int add_entry(const int64_t column_id,
                const int64_t definition_version,
                const int64_t retry_count,
                const int64_t result_state,
                const common::ObString &result_value,
                const common::ObString &rowkey_predicate)
  {
    int ret = common::OB_SUCCESS;
    ObAiColumnTaskEntry entry(column_id, definition_version, retry_count,
                              result_state, result_value);
    if (!result_value.empty()) {
      if (OB_FAIL(deep_copy_string(result_value, entry.result_value_))) {
        LOG_WARN("failed to copy staged ai column result", KR(ret));
      }
    }
    if (rowkey_predicate_.empty()) {
      if (OB_FAIL(deep_copy_string(rowkey_predicate, rowkey_predicate_))) {
        LOG_WARN("failed to copy ai column group rowkey predicate", KR(ret));
      } else {
        entry.rowkey_predicate_ = rowkey_predicate_;
      }
    } else {
      entry.rowkey_predicate_ = rowkey_predicate_;
    }
    if (OB_SUCC(ret) && OB_FAIL(entries_.push_back(entry))) {
      LOG_WARN("failed to add ai column task entry", KR(ret));
    }
    return ret;
  }
  void reuse()
  {
    entries_.reset();
    allocator_.reset();
    table_id_ = 0;
    request_id_ = 0;
    claim_token_ = 0;
    database_name_.reset();
    rowkey_predicate_.reset();
  }
  bool empty() const { return entries_.empty(); }
  // A group constructed without init() is the worker self-test sentinel (request id 0).
  bool is_self_test() const { return 0 == request_id_; }

  int64_t get_table_id() const { return table_id_; }
  uint64_t get_request_id() const { return request_id_; }
  int64_t get_claim_token() const { return claim_token_; }
  const common::ObString &get_database_name() const { return database_name_; }
  const common::ObString &get_rowkey_predicate() const { return rowkey_predicate_; }
  const common::ObSEArray<ObAiColumnTaskEntry, 4> &get_entries() const { return entries_; }
  common::ObSEArray<ObAiColumnTaskEntry, 4> &get_entries() { return entries_; }
  int64_t get_entry_count() const { return entries_.count(); }

  TO_STRING_KV(K_(table_id), K_(request_id), K_(claim_token), K_(database_name), K_(entries));

private:
  common::ObArenaAllocator allocator_;
  int64_t table_id_;
  uint64_t request_id_;
  int64_t claim_token_;
  common::ObString database_name_;
  common::ObString rowkey_predicate_;
  common::ObSEArray<ObAiColumnTaskEntry, 4> entries_;

  int deep_copy_string(const common::ObString &src, common::ObString &dst)
  {
    int ret = common::OB_SUCCESS;
    if (src.empty()) {
      dst.reset();
    } else {
      char *buf = static_cast<char *>(allocator_.alloc(src.length()));
      if (OB_ISNULL(buf)) {
        ret = common::OB_ALLOCATE_MEMORY_FAILED;
      } else {
        MEMCPY(buf, src.ptr(), src.length());
        dst.assign_ptr(buf, src.length());
      }
    }
    return ret;
  }
  DISALLOW_COPY_AND_ASSIGN(ObAiColumnTaskGroup);
};

}  // namespace observer
}  // namespace oceanbase

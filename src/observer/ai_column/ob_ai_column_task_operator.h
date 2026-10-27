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

#include "common/mysqlclient/ob_mysql_proxy.h"
#include "common/mysqlclient/ob_mysql_transaction.h"
#include "lib/string/ob_sql_string.h"
#include "observer/ai_column/ob_ai_column_task_group.h"

namespace oceanbase
{
namespace observer
{

// SQL layer over oceanbase.__all_ai_column_task (schema: task-1, design §4.4).
//
// Task state machine: 1=PENDING, 2=RUNNING (claimed), 3=RETRY_WAIT. Terminal
// task results are staged on each row and published only as a complete group.
// `eligible_ts` is the lease deadline while RUNNING and the retry eligibility
// time while PENDING/RETRY_WAIT. `claim_token` fences expired owners.
class ObAiColumnTaskOperator
{
public:
  static const int64_t TASK_STATE_PENDING = 1;
  static const int64_t TASK_STATE_RUNNING = 2;
  static const int64_t TASK_STATE_RETRY_WAIT = 3;
  static const int64_t RESULT_STATE_UNRESOLVED = 0;
  static const int64_t RESULT_STATE_SUCCESS = 1;
  static const int64_t RESULT_STATE_FAILED = 2;
  static const int64_t RESULT_STATE_SQL_NULL = 3;
  static const int64_t DEFAULT_CLAIM_ROW_LIMIT = 128;
  static const int64_t DEFAULT_LEASE_US = 30 * 1000 * 1000L;   // 30s
  // Lead decision: 1s minimum retry wait so the official test (100ms poll) can
  // reliably observe the committed transient state=3 with retry_count=1.
  static const int64_t DEFAULT_RETRY_BACKOFF_US = 1000 * 1000L; // 1s
  // A hard local failure (publish transaction error, ...) releases the claim
  // back to PENDING; the same 1s backoff prevents a hot reclaim/model-call loop
  // when the error is deterministic.
  static const int64_t DEFAULT_RELEASE_BACKOFF_US = 1000 * 1000L; // 1s
  static const char *const TASK_TABLE_NAME;

  ObAiColumnTaskOperator();
  ~ObAiColumnTaskOperator() = default;

  int init(common::ObMySQLProxy *sql_proxy);

  // Scans claimable task rows, groups them by (table_id, request_id), atomically
  // claims each complete group and returns it in `groups` (caller owns/deletes).
  // Rows that lost a claim race are skipped (reported through `skipped_groups`).
  int claim_groups(const int64_t max_row_limit,
                   common::ObIArray<ObAiColumnTaskGroup *> &groups,
                   int64_t &skipped_groups);

  // Releases a claimed group back to PENDING without counting an attempt
  // (infrastructure error: schema guard failed, publish txn failed, ...).
  int release_group(const ObAiColumnTaskGroup &group);

  // Atomically persist terminal per-column results while retaining group visibility.
  int stage_results(const ObAiColumnTaskGroup &group,
                    const common::ObIArray<ObAiColumnTaskStage> &stages);

  // Move the whole group to one retry time, incrementing attempts only for failed
  // unresolved columns. Already-staged siblings remain cached and are not retried.
  int retry_group(const ObAiColumnTaskGroup &group,
                  const common::ObIArray<int64_t> &retry_column_ids,
                  const int64_t backoff_us,
                  const common::ObString &last_error);

  // Deletes terminal (success / finally failed) task rows inside the caller's
  // publish transaction.
  int delete_group(common::ObISQLClient &trans,
                   const ObAiColumnTaskGroup &group,
                   const int64_t expected_count,
                   const bool allow_missing);

  // Startup recovery for a single-instance server: every RUNNING row is stale
  // after a process restart, so reset them to PENDING.
  int recover_stale_claims();

  // SQL literal helpers shared with the publish layer.
  static int append_string_literal(common::ObSqlString &sql, const common::ObString &value);
  static int append_usec_timestamp(common::ObSqlString &sql, const int64_t timestamp_us);
  static int64_t get_current_time_us();

private:
  int claim_group(const int64_t table_id,
                  const uint64_t request_id,
                  const int64_t expected_task_cnt,
                  const int64_t claim_token);
  int release_claim(const int64_t table_id,
                    const uint64_t request_id,
                    const int64_t claim_token,
                    const int64_t expected_task_cnt);
  static int64_t generate_claim_token();
  bool is_inited() const { return OB_NOT_NULL(sql_proxy_); }

private:
  common::ObMySQLProxy *sql_proxy_;
  DISALLOW_COPY_AND_ASSIGN(ObAiColumnTaskOperator);
};

}  // namespace observer
}  // namespace oceanbase

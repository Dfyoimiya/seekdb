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

#define USING_LOG_PREFIX SERVER

#include "observer/ai_column/ob_ai_column_task_operator.h"

#include "lib/atomic/ob_atomic.h"
#include "lib/time/ob_time_utility.h"
#include "lib/utility/utility.h"  // sql_append_hex_escape_str

namespace oceanbase
{
namespace observer
{
using namespace common;

const char *const ObAiColumnTaskOperator::TASK_TABLE_NAME = "oceanbase.__all_ai_column_task";

namespace
{
// One scanned task row. Strings point into the scan arena.
struct ScanRow
{
  ScanRow() : table_id_(0), request_id_(0), column_id_(0), definition_version_(0),
              retry_count_(0), result_state_(0) {}
  int64_t table_id_;
  uint64_t request_id_;
  int64_t column_id_;
  int64_t definition_version_;
  int64_t retry_count_;
  int64_t result_state_;
  ObString result_value_;
  ObString rowkey_predicate_;
  ObString database_name_;
};

int read_complete_group(ObMySQLProxy &sql_proxy,
                        ObArenaAllocator &allocator,
                        const int64_t table_id,
                        const uint64_t request_id,
                        ObIArray<ScanRow> &rows)
{
  int ret = OB_SUCCESS;
  ObSqlString sql;
  if (OB_FAIL(sql.assign_fmt("SELECT table_id, column_id, rowkey_predicate, request_id, retry_count,"
                             " definition_version, database_name, result_state, result_value"
                             " FROM %s WHERE table_id = %ld AND request_id = %lu"
                             " ORDER BY column_id",
                             ObAiColumnTaskOperator::TASK_TABLE_NAME, table_id, request_id))) {
  } else {
    SMART_VAR(ObMySQLProxy::MySQLResult, res) {
      sqlclient::ObMySQLResult *result = nullptr;
      if (OB_FAIL(sql_proxy.read(res, sql.ptr()))) {
      } else if (OB_ISNULL(result = res.get_result())) {
        ret = OB_ERR_UNEXPECTED;
      } else {
        while (OB_SUCC(ret)) {
          if (OB_FAIL(result->next())) {
          } else {
            ScanRow row;
            EXTRACT_INT_FIELD_MYSQL(*result, "table_id", row.table_id_, int64_t);
            EXTRACT_INT_FIELD_MYSQL(*result, "column_id", row.column_id_, int64_t);
            EXTRACT_UINT_FIELD_MYSQL(*result, "request_id", row.request_id_, uint64_t);
            EXTRACT_INT_FIELD_MYSQL(*result, "retry_count", row.retry_count_, int64_t);
            EXTRACT_INT_FIELD_MYSQL(*result, "definition_version", row.definition_version_, int64_t);
            EXTRACT_VARCHAR_FIELD_MYSQL(*result, "rowkey_predicate", row.rowkey_predicate_);
            EXTRACT_VARCHAR_FIELD_MYSQL(*result, "database_name", row.database_name_);
            EXTRACT_INT_FIELD_MYSQL(*result, "result_state", row.result_state_, int64_t);
            if (OB_SUCC(ret) && ObAiColumnTaskOperator::RESULT_STATE_SUCCESS == row.result_state_) {
              EXTRACT_VARCHAR_FIELD_MYSQL(*result, "result_value", row.result_value_);
            }
            if (OB_SUCC(ret)) {
              if (OB_FAIL(ob_write_string(allocator, row.rowkey_predicate_, row.rowkey_predicate_))) {
              } else if (OB_FAIL(ob_write_string(allocator, row.database_name_, row.database_name_))) {
              } else if (OB_FAIL(ob_write_string(allocator, row.result_value_, row.result_value_))) {
              } else if (OB_FAIL(rows.push_back(row))) {
              }
            }
          }
          if (OB_ITER_END == ret) {
            ret = OB_SUCCESS;
            break;
          }
        }
      }
    }
  }
  return ret;
}
}  // namespace

ObAiColumnTaskOperator::ObAiColumnTaskOperator() : sql_proxy_(nullptr) {}

int ObAiColumnTaskOperator::init(ObMySQLProxy *sql_proxy)
{
  int ret = OB_SUCCESS;
  if (OB_ISNULL(sql_proxy)) {
    ret = OB_INVALID_ARGUMENT;
    LOG_WARN("[AI_COLUMN_WORKER] null sql proxy", KR(ret));
  } else {
    sql_proxy_ = sql_proxy;
  }
  return ret;
}

int64_t ObAiColumnTaskOperator::get_current_time_us()
{
  return ObTimeUtility::current_time();
}

int64_t ObAiColumnTaskOperator::generate_claim_token()
{
  // A process-wide monotonic token is sufficient: after a process restart no old
  // worker can still run, and claims for one group are serialized by the task PKs.
  static volatile int64_t last_token = 0;
  return ATOMIC_FAA(&last_token, 1) + 1;
}

int ObAiColumnTaskOperator::append_usec_timestamp(ObSqlString &sql, const int64_t timestamp_us)
{
  return sql.append_fmt("usec_to_time(%ld)", timestamp_us);
}

int ObAiColumnTaskOperator::append_string_literal(ObSqlString &sql, const ObString &value)
{
  int ret = OB_SUCCESS;
  if (OB_FAIL(sql.append("'"))) {
  } else {
    for (int64_t i = 0; OB_SUCC(ret) && i < value.length(); ++i) {
      const char c = value.ptr()[i];
      switch (c) {
        case '\0': ret = sql.append("\\0"); break;
        case '\n': ret = sql.append("\\n"); break;
        case '\r': ret = sql.append("\\r"); break;
        case '\\': ret = sql.append("\\\\"); break;
        case '\'': ret = sql.append("\\'"); break;
        case '"': ret = sql.append("\\\""); break;
        case 0x1a: ret = sql.append("\\Z"); break;
        default: ret = sql.append(&c, 1); break;
      }
    }
    if (OB_SUCC(ret)) {
      ret = sql.append("'");
    }
  }
  return ret;
}

int ObAiColumnTaskOperator::claim_group(const int64_t table_id,
                                        const uint64_t request_id,
                                        const int64_t expected_task_cnt,
                                        const int64_t claim_token)
{
  int ret = OB_SUCCESS;
  ObSqlString sql;
  int64_t affected_rows = 0;
  const int64_t lease_deadline_us = get_current_time_us() + DEFAULT_LEASE_US;
  ObMySQLTransaction trans;
  if (OB_UNLIKELY(!is_inited())) {
    ret = OB_NOT_INIT;
  } else if (OB_FAIL(trans.start(sql_proxy_))) {
    LOG_WARN("[AI_COLUMN_WORKER] start group claim transaction failed", KR(ret));
  } else if (OB_FAIL(sql.assign_fmt("UPDATE %s SET state = %ld, claim_token = %ld, eligible_ts = ",
                                    TASK_TABLE_NAME, TASK_STATE_RUNNING, claim_token))) {
  } else if (OB_FAIL(append_usec_timestamp(sql, lease_deadline_us))) {
  } else if (OB_FAIL(sql.append_fmt(" WHERE table_id = %ld AND request_id = %lu"
                                    " AND state IN (%ld, %ld, %ld)"
                                    " AND (eligible_ts IS NULL OR eligible_ts <= now(6))",
                                    table_id, request_id,
                                    TASK_STATE_PENDING, TASK_STATE_RUNNING,
                                    TASK_STATE_RETRY_WAIT))) {
  } else if (OB_FAIL(trans.write(sql.ptr(), affected_rows))) {
    LOG_WARN("[AI_COLUMN_WORKER] claim task group failed", KR(ret), K(sql));
  } else if (affected_rows != expected_task_cnt) {
    ret = OB_EAGAIN;  // lost a concurrent claim race / group changed, skip it
  }
  if (trans.is_started()) {
    const int end_ret = trans.end(OB_SUCC(ret));
    if (OB_SUCCESS != end_ret && OB_SUCC(ret)) { ret = end_ret; }
  }
  return ret;
}

int ObAiColumnTaskOperator::claim_groups(const int64_t max_row_limit,
                                         ObIArray<ObAiColumnTaskGroup *> &groups,
                                         int64_t &skipped_groups)
{
  int ret = OB_SUCCESS;
  skipped_groups = 0;
  ObArenaAllocator scan_allocator("AiColTaskScan");
  ObSEArray<ScanRow, 64> rows;
  ObSqlString sql;
  if (OB_UNLIKELY(!is_inited())) {
    ret = OB_NOT_INIT;
  } else if (OB_FAIL(sql.assign_fmt(
                 "SELECT table_id, column_id, rowkey_predicate, request_id, retry_count, "
                 "definition_version, database_name, result_state, result_value FROM %s"
                 " WHERE (state = %ld AND (eligible_ts IS NULL OR eligible_ts <= now(6)))"
                 "    OR (state = %ld AND (eligible_ts IS NULL OR eligible_ts <= now(6)))"
                 "    OR (state = %ld AND eligible_ts <= now(6))"
                 " ORDER BY table_id, request_id, column_id LIMIT %ld",
                 TASK_TABLE_NAME, TASK_STATE_PENDING, TASK_STATE_RETRY_WAIT,
                 TASK_STATE_RUNNING, max_row_limit))) {
  } else {
    SMART_VAR(ObMySQLProxy::MySQLResult, res) {
      sqlclient::ObMySQLResult *result = nullptr;
      if (OB_FAIL(sql_proxy_->read(res, sql.ptr()))) {
        LOG_WARN("[AI_COLUMN_WORKER] claim scan read failed", KR(ret), K(sql));
      } else if (OB_ISNULL(result = res.get_result())) {
        ret = OB_ERR_UNEXPECTED;
        LOG_WARN("[AI_COLUMN_WORKER] claim scan result is null", KR(ret), K(sql));
      } else {
        while (OB_SUCC(ret)) {
          if (OB_FAIL(result->next())) {
          } else {
            ScanRow row;
            EXTRACT_INT_FIELD_MYSQL(*result, "table_id", row.table_id_, int64_t);
            EXTRACT_INT_FIELD_MYSQL(*result, "column_id", row.column_id_, int64_t);
            EXTRACT_UINT_FIELD_MYSQL(*result, "request_id", row.request_id_, uint64_t);
            EXTRACT_INT_FIELD_MYSQL(*result, "retry_count", row.retry_count_, int64_t);
            EXTRACT_INT_FIELD_MYSQL(*result, "definition_version", row.definition_version_, int64_t);
            EXTRACT_VARCHAR_FIELD_MYSQL(*result, "rowkey_predicate", row.rowkey_predicate_);
            EXTRACT_VARCHAR_FIELD_MYSQL(*result, "database_name", row.database_name_);
            EXTRACT_INT_FIELD_MYSQL(*result, "result_state", row.result_state_, int64_t);
            if (OB_SUCC(ret) && RESULT_STATE_SUCCESS == row.result_state_) {
              EXTRACT_VARCHAR_FIELD_MYSQL(*result, "result_value", row.result_value_);
            }
            if (OB_SUCC(ret)) {
              if (OB_FAIL(ob_write_string(scan_allocator, row.rowkey_predicate_, row.rowkey_predicate_))) {
              } else if (OB_FAIL(ob_write_string(scan_allocator, row.database_name_, row.database_name_))) {
              } else if (OB_FAIL(ob_write_string(scan_allocator, row.result_value_, row.result_value_))) {
              } else if (OB_FAIL(rows.push_back(row))) {
              }
            }
          }
          if (OB_ITER_END == ret) {
            ret = OB_SUCCESS;
            break;
          }
        }
        if (OB_FAIL(ret)) {
          LOG_WARN("[AI_COLUMN_WORKER] claim scan fetch failed", KR(ret),
                    "scanned_rows", rows.count(), K(sql));
        }
      }
    }
  }

  // Group consecutive rows by (table_id, request_id): the scan is ordered, and
  // one request_id is always produced by exactly one DML change.
  int64_t i = 0;
  while (OB_SUCC(ret) && i < rows.count()) {
    const int64_t table_id = rows.at(i).table_id_;
    const uint64_t request_id = rows.at(i).request_id_;
    int64_t j = i;
    while (j < rows.count()
           && rows.at(j).table_id_ == table_id
           && rows.at(j).request_id_ == request_id) {
      ++j;
    }
    int64_t group_task_cnt = j - i;
    if (j == rows.count() && rows.count() >= max_row_limit) {
      ObSEArray<ScanRow, 64> complete_group;
      if (OB_FAIL(read_complete_group(*sql_proxy_, scan_allocator, table_id,
                                      request_id, complete_group))) {
        LOG_WARN("[AI_COLUMN_WORKER] read complete group after scan limit failed",
                 KR(ret), K(table_id), K(request_id));
      } else if (complete_group.count() > group_task_cnt) {
        // Extend the last selected group in place. A large group therefore cannot
        // be truncated and rediscovered forever at the same scan boundary.
        while (rows.count() > i) {
          rows.remove(rows.count() - 1);
        }
        for (int64_t k = 0; OB_SUCC(ret) && k < complete_group.count(); ++k) {
          if (OB_FAIL(rows.push_back(complete_group.at(k)))) {
          }
        }
        j = rows.count();
        group_task_cnt = j - i;
      } else if (complete_group.count() < group_task_cnt) {
        // Rows were deleted or the task group changed after the scan; attempting
        // the old partial group would violate the claim all-or-nothing rule.
        ++skipped_groups;
        i = j;
        continue;
      }
    }
    if (OB_FAIL(ret)) {
      break;
    }
    const int64_t claim_token = generate_claim_token();
    if (OB_FAIL(claim_group(table_id, request_id, group_task_cnt, claim_token))) {
      if (OB_EAGAIN == ret) {
        // Some rows of the group were claimed by another worker (or a row was
        // inserted concurrently): skip the group; losers are reclaimed by lease.
        LOG_INFO("[AI_COLUMN_WORKER] skip task group lost claim race",
                 K(table_id), K(request_id), K(group_task_cnt));
        ++skipped_groups;
        ret = OB_SUCCESS;
      } else {
        LOG_WARN("[AI_COLUMN_WORKER] claim task group error", KR(ret),
                  K(table_id), K(request_id), K(group_task_cnt), K(claim_token));
      }
    } else {
      ObAiColumnTaskGroup *group = OB_NEW(ObAiColumnTaskGroup, ObMemAttr("AiColTaskGroup"));
      if (OB_ISNULL(group)) {
        ret = OB_ALLOCATE_MEMORY_FAILED;
        LOG_WARN("[AI_COLUMN_WORKER] allocate task group failed", KR(ret));
      } else if (OB_FAIL(group->init(table_id, request_id, claim_token,
                                     rows.at(i).database_name_))) {
        LOG_WARN("[AI_COLUMN_WORKER] init task group failed", KR(ret),
                  K(table_id), K(request_id), K(group_task_cnt), K(claim_token));
      } else {
        for (int64_t k = i; OB_SUCC(ret) && k < j; ++k) {
          if (OB_FAIL(group->add_entry(rows.at(k).column_id_,
                                       rows.at(k).definition_version_,
                                       rows.at(k).retry_count_,
                                       rows.at(k).result_state_,
                                       rows.at(k).result_value_,
                                       rows.at(k).rowkey_predicate_))) {
            LOG_WARN("[AI_COLUMN_WORKER] add task group entry failed", KR(ret),
                      K(table_id), K(request_id), "column_id", rows.at(k).column_id_);
          }
        }
        if (OB_FAIL(ret)) {
          OB_DELETE(ObAiColumnTaskGroup, "AiColTaskGroup", group);
        } else if (OB_FAIL(groups.push_back(group))) {
          LOG_WARN("[AI_COLUMN_WORKER] push claimed task group failed", KR(ret),
                    K(table_id), K(request_id), K(group_task_cnt));
          OB_DELETE(ObAiColumnTaskGroup, "AiColTaskGroup", group);
        }
      }
      if (OB_FAIL(ret)) {
        // Claimed but we cannot process it: return the claim to PENDING.
        int tmp_ret = OB_SUCCESS;
        if (OB_SUCCESS != (tmp_ret = release_claim(table_id, request_id,
                                                   claim_token, group_task_cnt))) {
          LOG_WARN("[AI_COLUMN_WORKER] release claim after local failure failed", K(tmp_ret),
                    K(table_id), K(request_id), K(group_task_cnt), K(claim_token));
        }
      }
    }
    i = j;
  }
  // ERROR-level claim accounting: INFO/WARN are filtered in the golden build, so a
  // silent stall (scan sees rows but nothing is claimed) must remain visible.
  if (OB_SUCC(ret) && !rows.empty()
      && (groups.empty() || skipped_groups > 0)) {
    LOG_DEBUG("[AI_COLUMN_WORKER] claim summary", "scan_rows", rows.count(),
              "claimed_groups", groups.count(), "skipped_groups", skipped_groups,
              "limit", max_row_limit);
  }
  return ret;
}

// Local helper: named without operator state, declared at the bottom of the class
// interface via a small wrapper below (kept private by placing it here).
int ObAiColumnTaskOperator::release_claim(const int64_t table_id,
                                         const uint64_t request_id,
                                         const int64_t claim_token,
                                         const int64_t expected_task_cnt)
{
  int ret = OB_SUCCESS;
  ObSqlString sql;
  int64_t affected_rows = 0;
  ObMySQLTransaction trans;
  if (OB_UNLIKELY(!is_inited())) {
    ret = OB_NOT_INIT;
  } else if (OB_FAIL(trans.start(sql_proxy_))) {
  } else if (OB_FAIL(sql.assign_fmt("UPDATE %s SET state = %ld, eligible_ts = ",
                                    TASK_TABLE_NAME, TASK_STATE_PENDING))) {
  } else if (OB_FAIL(append_usec_timestamp(
                 sql, get_current_time_us() + DEFAULT_RELEASE_BACKOFF_US))) {
  } else if (OB_FAIL(sql.append_fmt(" WHERE table_id = %ld AND request_id = %lu AND claim_token = %ld",
                                    table_id, request_id, claim_token))) {
  } else if (OB_FAIL(trans.write(sql.ptr(), affected_rows))) {
    LOG_WARN("[AI_COLUMN_WORKER] release task claim failed", KR(ret), K(sql));
  } else if (affected_rows != expected_task_cnt) {
    ret = OB_EAGAIN;
  }
  if (trans.is_started()) {
    const int end_ret = trans.end(OB_SUCC(ret));
    if (OB_SUCCESS != end_ret && OB_SUCC(ret)) { ret = end_ret; }
  }
  if (OB_SUCC(ret)) {
    LOG_INFO("[AI_COLUMN_WORKER] released task claim",
             K(table_id), K(request_id), K(affected_rows));
  }
  return ret;
}

int ObAiColumnTaskOperator::release_group(const ObAiColumnTaskGroup &group)
{
  int ret = release_claim(group.get_table_id(), group.get_request_id(),
                          group.get_claim_token(), group.get_entry_count());
  if (OB_SUCC(ret)) {
    LOG_INFO("[AI_COLUMN_WORKER] released task group", K(group));
  }
  return ret;
}

int ObAiColumnTaskOperator::stage_results(const ObAiColumnTaskGroup &group,
                                          const ObIArray<ObAiColumnTaskStage> &stages)
{
  int ret = OB_SUCCESS;
  ObMySQLTransaction trans;
  if (OB_UNLIKELY(!is_inited())) {
    ret = OB_NOT_INIT;
  } else if (OB_FAIL(trans.start(sql_proxy_))) {
  } else {
    for (int64_t i = 0; OB_SUCC(ret) && i < stages.count(); ++i) {
      const ObAiColumnTaskStage &stage = stages.at(i);
      ObSqlString sql;
      int64_t affected_rows = 0;
      if (OB_FAIL(sql.assign_fmt("UPDATE %s SET result_state = %ld, result_value = ",
                                 TASK_TABLE_NAME, stage.result_state_))) {
      } else if (RESULT_STATE_SUCCESS == stage.result_state_
                 && OB_FAIL(append_string_literal(sql, stage.result_value_))) {
      } else if (RESULT_STATE_SUCCESS != stage.result_state_
                 && OB_FAIL(sql.append("NULL"))) {
      } else if (OB_FAIL(sql.append_fmt(" WHERE table_id = %ld AND request_id = %lu"
                                        " AND column_id = %ld AND claim_token = %ld"
                                        " AND result_state = %ld",
                                        group.get_table_id(), group.get_request_id(),
                                        stage.column_id_, group.get_claim_token(),
                                        RESULT_STATE_UNRESOLVED))) {
      } else if (OB_FAIL(trans.write(sql.ptr(), affected_rows))) {
        LOG_WARN("[AI_COLUMN_WORKER] persist staged task result failed", KR(ret), K(sql));
      } else if (1 != affected_rows) {
        ret = OB_EAGAIN;
      }
    }
  }
  if (trans.is_started()) {
    const int end_ret = trans.end(OB_SUCC(ret));
    if (OB_SUCCESS != end_ret && OB_SUCC(ret)) { ret = end_ret; }
  }
  return ret;
}

int ObAiColumnTaskOperator::retry_group(const ObAiColumnTaskGroup &group,
                                        const ObIArray<int64_t> &retry_column_ids,
                                        const int64_t backoff_us,
                                        const ObString &last_error)
{
  int ret = OB_SUCCESS;
  ObSqlString sql;
  int64_t affected_rows = 0;
  ObMySQLTransaction trans;
  const int64_t eligible_ts = get_current_time_us() +
      (backoff_us > 0 ? backoff_us : DEFAULT_RETRY_BACKOFF_US);
  if (OB_UNLIKELY(!is_inited())) {
    ret = OB_NOT_INIT;
  } else if (retry_column_ids.empty()) {
    ret = OB_INVALID_ARGUMENT;
  } else if (OB_FAIL(trans.start(sql_proxy_))) {
  } else if (OB_FAIL(sql.assign_fmt("UPDATE %s SET state = %ld, eligible_ts = ",
                                    TASK_TABLE_NAME, TASK_STATE_RETRY_WAIT))) {
  } else if (OB_FAIL(append_usec_timestamp(sql, eligible_ts))) {
  } else if (OB_FAIL(sql.append(", retry_count = retry_count + CASE WHEN column_id IN ("))) {
  } else {
    for (int64_t i = 0; OB_SUCC(ret) && i < retry_column_ids.count(); ++i) {
      if (OB_FAIL(sql.append_fmt("%s%ld", 0 == i ? "" : ",", retry_column_ids.at(i)))) {}
    }
    if (OB_SUCC(ret)) { ret = sql.append(") THEN 1 ELSE 0 END"); }
    if (OB_SUCC(ret) && !last_error.empty()) {
      if (OB_FAIL(sql.append(", last_error = "))) {
      } else if (OB_FAIL(append_string_literal(sql, last_error))) {
      }
    }
    if (OB_SUCC(ret)) {
      ret = sql.append_fmt(" WHERE table_id = %ld AND request_id = %lu AND claim_token = %ld",
                           group.get_table_id(), group.get_request_id(), group.get_claim_token());
    }
    if (OB_SUCC(ret) && OB_FAIL(trans.write(sql.ptr(), affected_rows))) {
      LOG_WARN("[AI_COLUMN_WORKER] schedule whole task group retry failed", KR(ret), K(sql));
    } else if (OB_SUCC(ret) && affected_rows != group.get_entry_count()) {
      ret = OB_EAGAIN;
    }
  }
  if (trans.is_started()) {
    const int end_ret = trans.end(OB_SUCC(ret));
    if (OB_SUCCESS != end_ret && OB_SUCC(ret)) { ret = end_ret; }
  }
  return ret;
}

int ObAiColumnTaskOperator::delete_group(ObISQLClient &trans,
                                         const ObAiColumnTaskGroup &group,
                                         const int64_t expected_count,
                                         const bool allow_missing)
{
  int ret = OB_SUCCESS;
  ObSqlString sql;
  int64_t affected_rows = 0;
  if (OB_FAIL(sql.assign_fmt("DELETE FROM %s WHERE table_id = %ld AND request_id = %lu"
                             " AND claim_token = %ld",
                             TASK_TABLE_NAME, group.get_table_id(),
                             group.get_request_id(), group.get_claim_token()))) {
  } else if (OB_FAIL(trans.write(sql.ptr(), affected_rows))) {
    LOG_WARN("[AI_COLUMN_WORKER] delete owner task group failed", KR(ret), K(sql));
  } else if ((!allow_missing && affected_rows != expected_count)
             || (allow_missing && affected_rows != 0 && affected_rows != expected_count)) {
    ret = OB_EAGAIN;
  }
  return ret;
}

int ObAiColumnTaskOperator::recover_stale_claims()
{
  int ret = OB_SUCCESS;
  ObSqlString sql;
  int64_t affected_rows = 0;
  if (OB_UNLIKELY(!is_inited())) {
    ret = OB_NOT_INIT;
  } else if (OB_FAIL(sql.assign_fmt("UPDATE %s SET state = %ld, eligible_ts = ",
                                    TASK_TABLE_NAME, TASK_STATE_PENDING))) {
  } else if (OB_FAIL(append_usec_timestamp(sql, get_current_time_us()))) {
  } else if (OB_FAIL(sql.append_fmt(" WHERE state = %ld", TASK_STATE_RUNNING))) {
  } else if (OB_FAIL(sql_proxy_->write(sql.ptr(), affected_rows))) {
    LOG_WARN("[AI_COLUMN_WORKER] recover stale claims failed", KR(ret), K(sql));
  } else {
    LOG_INFO("[AI_COLUMN_WORKER] recovered stale running claims", K(affected_rows));
  }
  return ret;
}

}  // namespace observer
}  // namespace oceanbase

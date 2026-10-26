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
#include "observer/ai_column/ob_ai_column_task_group.h"
#include "observer/ai_column/ob_ai_column_task_operator.h"

namespace oceanbase
{
namespace observer
{

// Executes one claimed AI-column task group end-to-end off the poller thread:
//   1. resolve current AI-column schema (definition_version guard),
//   2. evaluate each AI column's content expression through inner SQL,
//   3. call the model through the shared C++ AI layer (no SQL session),
//   4. convert the raw model output to the declared target type,
//   5. publish all terminal columns of the group in ONE transaction
//      (UPDATE user row + DELETE task rows) and schedule failed attempts for retry.
class ObAiColumnWorkerProcessor
{
public:
  static const int64_t HIDDEN_STATE_READY = 2;   // __ai_state_<col> value, design §7.5
  static const int64_t HIDDEN_STATE_FAILED = 3;  // final failure: result stays NULL

  ObAiColumnWorkerProcessor();
  ~ObAiColumnWorkerProcessor() = default;

  int init(common::ObMySQLProxy *sql_proxy, ObAiColumnTaskOperator *task_operator);
  int process_group(ObAiColumnTaskGroup &group);

private:
  bool is_inited() const { return OB_NOT_NULL(sql_proxy_) && OB_NOT_NULL(task_operator_); }

  common::ObMySQLProxy *sql_proxy_;
  ObAiColumnTaskOperator *task_operator_;
  DISALLOW_COPY_AND_ASSIGN(ObAiColumnWorkerProcessor);
};

}  // namespace observer
}  // namespace oceanbase

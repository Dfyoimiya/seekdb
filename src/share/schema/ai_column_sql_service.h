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
#include "lib/string/ob_string.h"

namespace oceanbase
{

namespace common
{
class ObISQLClient;
}

namespace share
{
class ObDMLSqlSplicer;

namespace schema
{

class ObAiColumnSchema;

// Persistence of the async AI COLUMN catalog (oceanbase.__all_ai_column).
//
// All methods are called from the DDL path with the very same ObISQLClient /
// ObDDLSQLTransaction that writes __all_table / __all_column, so the catalog row is
// committed or rolled back together with the table schema:
//   - CREATE TABLE  : ObDDLOperator::create_table()  (after hidden columns are generated)
//   - ALTER ADD/MODIFY COLUMN : ObDDLOperator::insert_single_column()/modify path
//   - DROP COLUMN/TABLE : delete_ai_column()/delete_ai_columns_by_table()
// The table is read back with plain SQL (SHOW AI COLUMNS, worker) from the system table.
class ObAiColumnSqlService
{
public:
  // Inserts one catalog row. `database_name` is persisted for the worker/SHOW so that
  // inner SQL can be composed without an extra schema lookup. `schema_version` is the
  // __all_table schema version this definition belongs to (0 means unknown/legacy).
  static int insert_ai_column(common::ObISQLClient &sql_client,
                              const ObAiColumnSchema &ai_column,
                              const common::ObString &database_name,
                              const int64_t schema_version);
  // Updates the mutable part of an existing catalog row (upsert is done by delete+insert by
  // the caller for MODIFY; this helper is kept for worker/metadata touch-ups).
  static int update_ai_column(common::ObISQLClient &sql_client,
                              const ObAiColumnSchema &ai_column,
                              const common::ObString &database_name,
                              const int64_t schema_version);
  // Reads the identity/version part of an existing catalog row. Used by ALTER TABLE ...
  // MODIFY COLUMN when the origin table schema in RS does not carry the AI definition
  // (hidden sibling ids and definition_version must be preserved across MODIFY).
  static int get_ai_column_hidden_meta(common::ObISQLClient &sql_client,
                                       const uint64_t table_id,
                                       const uint64_t column_id,
                                       bool &found,
                                       uint64_t &state_column_id,
                                       uint64_t &request_column_id,
                                       uint64_t &result_spec_column_id,
                                       int64_t &definition_version);
  // Deletes the catalog row of one AI result column.
  static int delete_ai_column(common::ObISQLClient &sql_client,
                              const uint64_t table_id,
                              const uint64_t column_id);
  // Deletes every catalog row of a table (DROP TABLE / DROP DATABASE / TRUNCATE helpers).
  static int delete_ai_columns_by_table(common::ObISQLClient &sql_client,
                                        const uint64_t table_id);

private:
  static int gen_ai_column_dml(const ObAiColumnSchema &ai_column,
                               const common::ObString &database_name,
                               const int64_t schema_version,
                               ObDMLSqlSplicer &dml);
  DISALLOW_COPY_AND_ASSIGN(ObAiColumnSqlService);
};

} // namespace schema
} // namespace share
} // namespace oceanbase

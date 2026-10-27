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

#define USING_LOG_PREFIX SHARE_SCHEMA

#include "share/schema/ai_column_sql_service.h"

#include "lib/string/ob_sql_string.h"
#include "common/mysqlclient/ob_isql_client.h"
#include "common/mysqlclient/ob_mysql_proxy.h"
#include "common/mysqlclient/ob_mysql_result.h"
#include "share/ob_dml_sql_splicer.h"
#include "share/inner_table/ob_inner_table_schema.h"
#include "share/schema/ai_column_schema.h"
#include "share/schema/ob_schema_utils.h"

namespace oceanbase
{
namespace share
{
namespace schema
{
using namespace oceanbase::common;

namespace
{

int dependency_ids_to_string(const ObAiColumnSchema &ai_column, ObSqlString &str)
{
  int ret = OB_SUCCESS;
  const ObSEArray<uint64_t, 4> &ids = ai_column.get_dependency_column_ids();
  for (int64_t i = 0; OB_SUCC(ret) && i < ids.count(); ++i) {
    if (OB_FAIL(str.append_fmt("%s%lu", 0 == i ? "" : ",", ids.at(i)))) {
      LOG_WARN("failed to append dependency column id", KR(ret), K(i));
    }
  }
  return ret;
}

} // anonymous namespace

int ObAiColumnSqlService::gen_ai_column_dml(const ObAiColumnSchema &ai_column,
                                            const ObString &database_name,
                                            const int64_t schema_version,
                                            ObDMLSqlSplicer &dml)
{
  int ret = OB_SUCCESS;
  ObSqlString dependency_ids;
  if (!ai_column.is_valid()) {
    ret = OB_INVALID_ARGUMENT;
    LOG_WARN("invalid ai column schema", KR(ret), K(ai_column));
  } else if (OB_FAIL(dependency_ids_to_string(ai_column, dependency_ids))) {
    LOG_WARN("failed to serialize dependency column ids", KR(ret));
  } else if (OB_FAIL(dml.add_pk_column("table_id",
               ObSchemaUtils::get_extract_schema_id(ai_column.get_table_id())))) {
  } else if (OB_FAIL(dml.add_pk_column("column_id", ai_column.get_column_id()))) {
  } else if (OB_FAIL(dml.add_column("column_name",
               ObHexEscapeSqlStr(ai_column.get_column_name())))) {
  } else if (OB_FAIL(dml.add_column("ai_func_type", ai_column.get_ai_func_type_int()))) {
  } else if (OB_FAIL(dml.add_column("model_name",
               ObHexEscapeSqlStr(ai_column.get_model_name())))) {
  } else if (OB_FAIL(dml.add_column("normalized_expr",
               ObHexEscapeSqlStr(ai_column.get_normalized_expr())))) {
  } else if (OB_FAIL(dml.add_column("content_expr_sql",
               ObHexEscapeSqlStr(ai_column.get_content_expr_sql())))) {
  } else if (OB_FAIL(dml.add_column("config_json",
               ObHexEscapeSqlStr(ai_column.get_config_json())))) {
  } else if (OB_FAIL(dml.add_column("sync_mode", ai_column.get_sync_mode_int()))) {
  } else if (OB_FAIL(dml.add_column("max_retries", ai_column.get_max_retries()))) {
  } else if (OB_FAIL(dml.add_column("target_type", ai_column.get_target_type_int()))) {
  } else if (OB_FAIL(dml.add_column("target_dim", ai_column.get_target_dim()))) {
  } else if (OB_FAIL(dml.add_column("type_prompt",
               ObHexEscapeSqlStr(ai_column.get_type_prompt())))) {
  } else if (OB_FAIL(dml.add_column("state_column_id", ai_column.get_state_column_id()))) {
  } else if (OB_FAIL(dml.add_column("request_column_id", ai_column.get_request_column_id()))) {
  } else if (OB_FAIL(dml.add_column("result_spec_column_id",
               ai_column.get_result_spec_column_id()))) {
  } else if (OB_FAIL(dml.add_column("definition_version",
               ai_column.get_definition_version()))) {
  } else if (OB_FAIL(dml.add_column("schema_version", schema_version))) {
  } else if (OB_FAIL(dml.add_column("dependency_column_ids",
               ObHexEscapeSqlStr(dependency_ids.string())))) {
  } else if (OB_FAIL(dml.add_column("database_name",
               ObHexEscapeSqlStr(database_name)))) {
  } else if (OB_FAIL(dml.add_gmt_create())) {
  } else if (OB_FAIL(dml.add_gmt_modified())) {
  }
  return ret;
}

int ObAiColumnSqlService::insert_ai_column(common::ObISQLClient &sql_client,
                                           const ObAiColumnSchema &ai_column,
                                           const common::ObString &database_name,
                                           const int64_t schema_version)
{
  int ret = OB_SUCCESS;
  ObDMLSqlSplicer dml;
  ObSqlString sql;
  int64_t affected_rows = 0;
  if (OB_FAIL(gen_ai_column_dml(ai_column, database_name, schema_version, dml))) {
  } else if (OB_FAIL(dml.splice_insert_sql(OB_ALL_AI_COLUMN_TNAME, sql))) {
  } else if (OB_FAIL(sql_client.write(sql.ptr(), affected_rows))) {
  } else if (!is_single_row(affected_rows)) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("unexpected affected rows for ai column catalog insert",
             KR(ret), K(affected_rows), K(ai_column));
  }
  return ret;
}

int ObAiColumnSqlService::update_ai_column(common::ObISQLClient &sql_client,
                                           const ObAiColumnSchema &ai_column,
                                           const common::ObString &database_name,
                                           const int64_t schema_version)
{
  int ret = OB_SUCCESS;
  ObDMLSqlSplicer dml;
  ObSqlString sql;
  int64_t affected_rows = 0;
  if (OB_FAIL(gen_ai_column_dml(ai_column, database_name, schema_version, dml))) {
  } else if (OB_FAIL(dml.splice_update_sql(OB_ALL_AI_COLUMN_TNAME, sql))) {
  } else if (OB_FAIL(sql_client.write(sql.ptr(), affected_rows))) {
  } else if (!is_single_row(affected_rows)) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("unexpected affected rows for ai column catalog update",
             KR(ret), K(affected_rows), K(ai_column));
  }
  return ret;
}

int ObAiColumnSqlService::get_ai_column_hidden_meta(
    common::ObISQLClient &sql_client,
    const uint64_t table_id,
    const uint64_t column_id,
    bool &found,
    uint64_t &state_column_id,
    uint64_t &request_column_id,
    uint64_t &result_spec_column_id,
    int64_t &definition_version)
{
  int ret = OB_SUCCESS;
  ObSqlString sql;
  found = false;
  state_column_id = OB_INVALID_ID;
  request_column_id = OB_INVALID_ID;
  result_spec_column_id = OB_INVALID_ID;
  definition_version = 0;
  if (OB_UNLIKELY(OB_INVALID_ID == table_id || OB_INVALID_ID == column_id)) {
    ret = OB_INVALID_ARGUMENT;
  } else if (OB_FAIL(sql.assign_fmt(
               "SELECT state_column_id, request_column_id, result_spec_column_id, "
               "definition_version FROM %s WHERE table_id = %lu AND column_id = %lu",
               OB_ALL_AI_COLUMN_TNAME,
               ObSchemaUtils::get_extract_schema_id(table_id), column_id))) {
  } else {
    HEAP_VAR(ObMySQLProxy::ReadResult, res) {
      common::sqlclient::ObMySQLResult *result = NULL;
      if (OB_FAIL(sql_client.read(res, sql.ptr()))) {
      } else if (OB_ISNULL(result = res.get_result())) {
        ret = OB_ERR_UNEXPECTED;
      } else if (OB_FAIL(result->next())) {
        if (OB_ITER_END == ret) {
          ret = OB_SUCCESS;  // not found
        }
      } else {
        int64_t state_id = 0;
        int64_t request_id = 0;
        int64_t spec_id = 0;
        if (OB_FAIL(result->get_int("state_column_id", state_id))) {
        } else if (OB_FAIL(result->get_int("request_column_id", request_id))) {
        } else if (OB_FAIL(result->get_int("result_spec_column_id", spec_id))) {
        } else if (OB_FAIL(result->get_int("definition_version", definition_version))) {
        } else {
          state_column_id = static_cast<uint64_t>(state_id);
          request_column_id = static_cast<uint64_t>(request_id);
          result_spec_column_id = static_cast<uint64_t>(spec_id);
          found = true;
        }
      }
    }
  }
  return ret;
}

int ObAiColumnSqlService::delete_ai_column(common::ObISQLClient &sql_client,
                                           const uint64_t table_id,
                                           const uint64_t column_id)
{
  int ret = OB_SUCCESS;
  ObDMLSqlSplicer dml;
  ObSqlString sql;
  int64_t affected_rows = 0;
  if (OB_INVALID_ID == table_id || OB_INVALID_ID == column_id) {
    ret = OB_INVALID_ARGUMENT;
    LOG_WARN("invalid ai column id to delete", KR(ret), K(table_id), K(column_id));
  } else if (OB_FAIL(dml.add_pk_column("table_id",
               ObSchemaUtils::get_extract_schema_id(table_id)))) {
  } else if (OB_FAIL(dml.add_pk_column("column_id", column_id))) {
  } else if (OB_FAIL(dml.splice_delete_sql(OB_ALL_AI_COLUMN_TNAME, sql))) {
  } else if (OB_FAIL(sql_client.write(sql.ptr(), affected_rows))) {
  } else if (affected_rows > 1) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("unexpected affected rows for ai column catalog delete",
             KR(ret), K(affected_rows), K(table_id), K(column_id));
  }
  return ret;
}

int ObAiColumnSqlService::delete_ai_columns_by_table(common::ObISQLClient &sql_client,
                                                     const uint64_t table_id)
{
  int ret = OB_SUCCESS;
  // The system table uses (table_id, column_id) as rowkey; a table-wide delete is a range
  // scan on the prefix, expressed as a plain (non splicer) DELETE statement.
  ObSqlString sql;
  int64_t affected_rows = 0;
  if (OB_INVALID_ID == table_id) {
    ret = OB_INVALID_ARGUMENT;
    LOG_WARN("invalid table id to delete ai columns", KR(ret), K(table_id));
  } else if (OB_FAIL(sql.assign_fmt("DELETE FROM %s WHERE table_id = %lu",
                                    OB_ALL_AI_COLUMN_TNAME,
                                    ObSchemaUtils::get_extract_schema_id(table_id)))) {
  } else if (OB_FAIL(sql_client.write(sql.ptr(), affected_rows))) {
  } else {
    LOG_INFO("deleted ai column catalog rows by table", K(table_id), K(affected_rows));
  }
  return ret;
}

} // namespace schema
} // namespace share
} // namespace oceanbase

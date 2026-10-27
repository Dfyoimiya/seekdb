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

#include "observer/ai_column/ob_ai_column_worker_processor.h"

#include "common/mysqlclient/ob_mysql_transaction.h"
#include "common/object/ob_obj_type.h"
#include "lib/string/ob_sql_string.h"
#include "lib/time/ob_time_utility.h"
#include "lib/utility/utility.h"  // ob_atoll
#include "query/api/query/ai/ob_ai_endpoint_resolver.h"
#include "share/ai_service/ob_ai_service_struct.h"
#include "share/json/ob_json_helper.h"
#include "share/rc/ob_server_runtime.h"
#include "share/schema/ai_column_schema.h"
#include "share/schema/ob_multi_version_schema_service.h"
#include "share/schema/ob_schema_getter_guard.h"
#include "share/schema/ob_table_schema.h"
#include "sql/engine/ob_ai_column_sql_utils.h"
#include "sql/engine/expr/ob_expr_ai/ob_ai_func_utils.h"

namespace oceanbase
{
namespace observer
{
using namespace common;
using namespace share;
using namespace share::schema;

namespace
{

// Bounded per-attempt upstream HTTP limits. The total timeout must tolerate
// realistically slow providers (the interrupt-recovery / slow-upstream tests use
// up to ~3s server-side latency) while still letting an unreachable or
// accept-but-never-answer endpoint reach terminal FAILED + delete its task rows
// well inside the official 10s cleanup window (observed ~5-6s worst case).
const int64_t WORKER_ATTEMPT_TOTAL_TIMEOUT_SEC = 5;
const int64_t WORKER_ATTEMPT_CONNECT_TIMEOUT_MS = 1000;

// One AI column definition consumed by the processor. It is filled from the
// table schema (primary path) or, as a fallback while the runtime schema loader
// is still catching up, from oceanbase.__all_ai_column (catalog path).
struct AiColumnDefView
{
  AiColumnDefView()
      : column_id_(0), ai_func_type_(0), max_retries_(0), target_type_(ObMaxType),
        target_dim_(0), definition_version_(0), state_column_id_(0),
        request_column_id_(0), result_spec_column_id_(0)
  {}
  uint64_t get_column_id() const { return static_cast<uint64_t>(column_id_); }
  AiColumnFuncType get_ai_func_type() const { return static_cast<AiColumnFuncType>(ai_func_type_); }
  const ObString &get_model_name() const { return model_name_; }
  const ObString &get_content_expr_sql() const { return content_expr_sql_; }
  const ObString &get_config_json() const { return config_json_; }
  const ObString &get_type_prompt() const { return type_prompt_; }
  int64_t get_max_retries() const { return max_retries_; }
  ObObjType get_target_type() const { return static_cast<ObObjType>(target_type_); }
  int64_t get_target_dim() const { return target_dim_; }
  uint64_t get_state_column_id() const { return state_column_id_; }
  uint64_t get_request_column_id() const { return request_column_id_; }
  uint64_t get_result_spec_column_id() const { return result_spec_column_id_; }
  int64_t get_definition_version() const { return definition_version_; }
  TO_STRING_KV(K_(column_id), K_(ai_func_type), K_(model_name), K_(max_retries),
               K_(target_type), K_(target_dim), K_(definition_version));
  int64_t column_id_;
  int64_t ai_func_type_;
  ObString model_name_;
  ObString content_expr_sql_;
  ObString config_json_;
  ObString type_prompt_;
  int64_t max_retries_;
  int64_t target_type_;
  int64_t target_dim_;
  int64_t definition_version_;
  uint64_t state_column_id_;
  uint64_t request_column_id_;
  uint64_t result_spec_column_id_;
};

int fill_def_from_schema(const ObAiColumnSchema &schema, AiColumnDefView &def)
{
  int ret = OB_SUCCESS;
  def.column_id_ = static_cast<int64_t>(schema.get_column_id());
  def.ai_func_type_ = schema.get_ai_func_type_int();
  def.model_name_ = schema.get_model_name();
  def.content_expr_sql_ = schema.get_content_expr_sql();
  def.config_json_ = schema.get_config_json();
  def.type_prompt_ = schema.get_type_prompt();
  def.max_retries_ = schema.get_max_retries();
  def.target_type_ = schema.get_target_type_int();
  def.target_dim_ = schema.get_target_dim();
  def.definition_version_ = schema.get_definition_version();
  def.state_column_id_ = schema.get_state_column_id();
  def.request_column_id_ = schema.get_request_column_id();
  def.result_spec_column_id_ = schema.get_result_spec_column_id();
  return ret;
}

int fill_def_from_catalog_row(sqlclient::ObMySQLResult &result,
                              ObArenaAllocator &allocator,
                              AiColumnDefView &def)
{
  int ret = OB_SUCCESS;
  int64_t int_value = 0;
  ObString str_value;
  EXTRACT_INT_FIELD_MYSQL(result, "column_id", def.column_id_, int64_t);
  EXTRACT_INT_FIELD_MYSQL(result, "ai_func_type", def.ai_func_type_, int64_t);
  EXTRACT_INT_FIELD_MYSQL(result, "max_retries", def.max_retries_, int64_t);
  EXTRACT_INT_FIELD_MYSQL(result, "target_type", def.target_type_, int64_t);
  EXTRACT_INT_FIELD_MYSQL(result, "target_dim", def.target_dim_, int64_t);
  EXTRACT_INT_FIELD_MYSQL(result, "definition_version", def.definition_version_, int64_t);
  EXTRACT_INT_FIELD_MYSQL(result, "state_column_id", int_value, int64_t);
  if (OB_SUCC(ret)) { def.state_column_id_ = static_cast<uint64_t>(int_value); }
  EXTRACT_INT_FIELD_MYSQL(result, "request_column_id", int_value, int64_t);
  if (OB_SUCC(ret)) { def.request_column_id_ = static_cast<uint64_t>(int_value); }
  EXTRACT_INT_FIELD_MYSQL(result, "result_spec_column_id", int_value, int64_t);
  if (OB_SUCC(ret)) { def.result_spec_column_id_ = static_cast<uint64_t>(int_value); }
  EXTRACT_VARCHAR_FIELD_MYSQL(result, "model_name", str_value);
  if (OB_SUCC(ret)) { ret = ob_write_string(allocator, str_value, def.model_name_); }
  EXTRACT_VARCHAR_FIELD_MYSQL(result, "content_expr_sql", str_value);
  if (OB_SUCC(ret)) { ret = ob_write_string(allocator, str_value, def.content_expr_sql_); }
  EXTRACT_VARCHAR_FIELD_MYSQL(result, "config_json", str_value);
  if (OB_SUCC(ret)) { ret = ob_write_string(allocator, str_value, def.config_json_); }
  EXTRACT_VARCHAR_FIELD_MYSQL(result, "type_prompt", str_value);
  if (OB_SUCC(ret)) { ret = ob_write_string(allocator, str_value, def.type_prompt_); }
  return ret;
}

// Catalog fallback: load AI-column definitions from oceanbase.__all_ai_column for
// the given (task column ids) of one table. Used when the runtime table schema has
// no ai_columns_ entry yet (schema-loader lag); the primary schema path stays first.
int fetch_catalog_defs(ObMySQLProxy &sql_proxy,
                       ObArenaAllocator &allocator,
                       const int64_t table_id,
                       const ObIArray<int64_t> &column_ids,
                       ObIArray<AiColumnDefView> &defs)
{
  int ret = OB_SUCCESS;
  ObSqlString sql;
  if (column_ids.empty()) {
  } else if (OB_FAIL(sql.assign_fmt(
                 "SELECT column_id, ai_func_type, model_name, content_expr_sql, config_json,"
                 " type_prompt, max_retries, target_type, target_dim, definition_version,"
                 " state_column_id, request_column_id, result_spec_column_id"
                 " FROM oceanbase.__all_ai_column WHERE table_id = %ld AND column_id IN (",
                 table_id))) {
  } else {
    for (int64_t i = 0; OB_SUCC(ret) && i < column_ids.count(); ++i) {
      if (OB_FAIL(sql.append_fmt("%s%ld", 0 == i ? "" : ",", column_ids.at(i)))) {
      }
    }
    if (OB_SUCC(ret)) {
      ret = sql.append(")");
    }
  }
  if (OB_SUCC(ret)) {
    SMART_VAR(ObMySQLProxy::MySQLResult, res) {
      sqlclient::ObMySQLResult *result = nullptr;
      if (OB_FAIL(sql_proxy.read(res, sql.ptr()))) {
        LOG_WARN("[AI_COLUMN_WORKER] fallback catalog read failed", KR(ret), K(sql));
      } else if (OB_ISNULL(result = res.get_result())) {
        ret = OB_ERR_UNEXPECTED;
      } else {
        while (OB_SUCC(ret)) {
          if (OB_FAIL(result->next())) {
          } else {
            AiColumnDefView def;
            if (OB_FAIL(fill_def_from_catalog_row(*result, allocator, def))) {
            } else if (OB_FAIL(defs.push_back(def))) {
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

// One AI column of a claimed group, resolved against the current schema.
struct ColumnPlan
{
  enum Outcome
  {
    OUTCOME_SUCCESS = 0,
    OUTCOME_RETRY = 1,
    OUTCOME_FAILED = 2,
  };
  ColumnPlan()
      : entry_(nullptr),
        def_(nullptr),
        result_column_(nullptr),
        state_column_(nullptr),
        request_column_(nullptr),
        spec_column_(nullptr),
        outcome_(OUTCOME_RETRY),
        max_retries_(0),
        is_sql_null_(false)
  {}
  const ObAiColumnTaskEntry *entry_;
  const AiColumnDefView *def_;
  const ObColumnSchemaV2 *result_column_;
  const ObColumnSchemaV2 *state_column_;
  const ObColumnSchemaV2 *request_column_;
  const ObColumnSchemaV2 *spec_column_;
  ObString input_;
  ObString converted_value_;  // raw converted text, quoted at publish time if needed
  Outcome outcome_;
  int64_t max_retries_;
  bool is_sql_null_;
  ObString error_message_;
};

int64_t get_column_id_of(const ObColumnSchemaV2 *column)
{
  return OB_ISNULL(column) ? OB_INVALID_ID : static_cast<int64_t>(column->get_column_id());
}

}  // namespace

ObAiColumnWorkerProcessor::ObAiColumnWorkerProcessor()
    : sql_proxy_(nullptr), task_operator_(nullptr)
{}

int ObAiColumnWorkerProcessor::init(ObMySQLProxy *sql_proxy,
                                    ObAiColumnTaskOperator *task_operator)
{
  int ret = OB_SUCCESS;
  if (OB_ISNULL(sql_proxy) || OB_ISNULL(task_operator)) {
    ret = OB_INVALID_ARGUMENT;
    LOG_WARN("[AI_COLUMN_WORKER] invalid processor init args", KR(ret));
  } else {
    sql_proxy_ = sql_proxy;
    task_operator_ = task_operator;
  }
  return ret;
}

namespace
{

int append_qualified_table(ObSqlString &sql, const ObString &database_name,
                           const ObString &table_name);
int append_identifier(ObSqlString &sql, const ObString &name);

// Reads `SELECT <expr` FROM db.table WHERE <rowkey_predicate>` and copies the
// first column of the first row into `input`.
int eval_group_inputs(ObMySQLProxy &sql_proxy,
                      ObArenaAllocator &allocator,
                      const ObAiColumnTaskGroup &group,
                      const ObString &table_name,
                      ObIArray<ColumnPlan> &plans,
                      bool &row_exists,
                      bool &request_matches,
                      bool &stamp_null)
{
  int ret = OB_SUCCESS;
  row_exists = false;
  request_matches = true;
  stamp_null = false;
  ObSqlString sql;
  if (OB_FAIL(sql.append("SELECT "))) {
  }
  int64_t expr_count = 0;
  for (int64_t i = 0; OB_SUCC(ret) && i < plans.count(); ++i) {
    const ColumnPlan &plan = plans.at(i);
    if (expr_count > 0 && OB_FAIL(sql.append(", "))) {
    } else if (OB_FAIL(append_identifier(sql, plan.request_column_->get_column_name_str()))
               || OB_FAIL(sql.append(", "))
               || OB_FAIL(append_identifier(sql, plan.spec_column_->get_column_name_str()))) {
    } else {
      ++expr_count;
    }
    if (OB_SUCC(ret) && ColumnPlan::OUTCOME_RETRY == plan.outcome_) {
      if (OB_FAIL(sql.append_fmt(", (%.*s)",
                                 plan.def_->get_content_expr_sql().length(),
                                 plan.def_->get_content_expr_sql().ptr()))) {
      }
    }
  }
  if (OB_SUCC(ret)) {
    ret = sql.append(" FROM ");
  }
  if (OB_SUCC(ret)) {
    ret = append_qualified_table(sql, group.get_database_name(), table_name);
  }
  if (OB_SUCC(ret)) {
    ret = sql.append_fmt(" WHERE %.*s", group.get_rowkey_predicate().length(),
                         group.get_rowkey_predicate().ptr());
  }
  if (OB_SUCC(ret)) {
    SMART_VAR(ObMySQLProxy::MySQLResult, res) {
      sqlclient::ObMySQLResult *result = nullptr;
      if (OB_FAIL(sql_proxy.read(res, sql.ptr()))) {
        LOG_WARN("[AI_COLUMN_WORKER] evaluate content expression failed", KR(ret), K(sql));
      } else if (OB_ISNULL(result = res.get_result())) {
        ret = OB_ERR_UNEXPECTED;
      } else if (OB_FAIL(result->next())) {
        if (OB_ITER_END == ret) {
          ret = OB_SUCCESS;  // source row vanished: nothing to publish
        }
      } else {
        row_exists = true;
        int64_t column_pos = 0;
        for (int64_t i = 0; OB_SUCC(ret) && i < plans.count(); ++i) {
          ColumnPlan &plan = plans.at(i);
          ObObj request_obj;
          ObObj spec_obj;
          // NULL request/spec stamp = row was never claimed for this task (e.g. a
          // backfill crash window between task INSERT and row UPDATE). Treat it as
          // an obsolete group instead of failing the whole process_group: the
          // existing !request_matches path deletes the group's task rows.
          if (OB_FAIL(result->get_obj(column_pos++, request_obj))) {
          } else if (OB_FAIL(result->get_obj(column_pos++, spec_obj))) {
          } else if (request_obj.is_null() || spec_obj.is_null()) {
            // Backfill writes the task rows first and stamps the user-row hidden
            // request/spec columns right afterwards; a worker with a 10ms-100ms
            // poll can claim the task inside that window. Treat NULL stamps as
            // "not stamped yet" (retried with backoff below) instead of obsolete.
            request_matches = false;
            stamp_null = true;
          } else {
            uint64_t current_request_id = 0;
            int64_t current_spec = 0;
            if (OB_FAIL(request_obj.get_uint64(current_request_id))) {
            } else if (OB_FAIL(spec_obj.get_int(current_spec))) {
            } else if (current_request_id != group.get_request_id()
                       || current_spec != plan.entry_->definition_version_) {
              request_matches = false;
            }
          }
          if (OB_SUCC(ret) && ColumnPlan::OUTCOME_RETRY == plan.outcome_) {
            ObObj input_obj;
            if (OB_FAIL(result->get_obj(column_pos, input_obj))) {
            } else if (input_obj.is_null()) {
              // SQL NULL propagates as a completed NULL result, without a model call.
              plan.is_sql_null_ = true;
              plan.outcome_ = ColumnPlan::OUTCOME_SUCCESS;
            } else {
              ObString value;
              if (OB_FAIL(result->get_varchar(column_pos, value))) {
              } else if (OB_FAIL(ob_write_string(allocator, value, plan.input_))) {
              }
            }
            ++column_pos;
          }
        }
      }
    }
  }
  return ret;
}

// Converts the raw model output (JSON text in most cases) to the declared target
// type and produces the value text that the publish UPDATE will assign.
int convert_model_output(ObArenaAllocator &allocator,
                         const AiColumnDefView &ai_column,
                         const ObString &model_output,
                         ObString &converted,
                         bool &need_quote)
{
  int ret = OB_SUCCESS;
  const ObObjType target_type = ai_column.get_target_type();
  ObIJsonBase *json_base = nullptr;
  const bool parse_ok = (OB_SUCCESS == ObJsonBaseFactory::get_json_base(
                                        &allocator, model_output,
                                        ObJsonInType::JSON_TREE, ObJsonInType::JSON_TREE,
                                        json_base));
  if (ob_is_json(target_type)) {
    // The model returns the JSON document as a JSON string content (the
    // OpenAI-compatible `content` field), so unwrap the string node and keep
    // the inner text as the JSON document to store.
    if (!parse_ok || OB_ISNULL(json_base)) {
      ret = OB_INVALID_DATA;
      LOG_WARN("[AI_COLUMN_WORKER] json target got invalid json", KR(ret), K(model_output));
    } else if (ObJsonNodeType::J_STRING == json_base->json_type()) {
      const ObString &inner_json =
          static_cast<ObJsonString *>(json_base)->get_str();
      ObIJsonBase *check_base = nullptr;
      if (OB_SUCCESS != ObJsonBaseFactory::get_json_base(
              &allocator, inner_json, ObJsonInType::JSON_TREE,
              ObJsonInType::JSON_TREE, check_base)) {
        ret = OB_INVALID_DATA;
        LOG_WARN("[AI_COLUMN_WORKER] json target content is not valid json",
                 KR(ret), K(inner_json));
      } else if (OB_FAIL(ob_write_string(allocator, inner_json, converted))) {
      } else {
        need_quote = true;
      }
    } else if (OB_FAIL(ob_write_string(allocator, model_output, converted))) {
    } else {
      need_quote = true;
    }
  } else if (ob_is_integer_type(target_type) || ob_is_real_type(target_type)
             || ob_is_number_tc(target_type) || ObDecimalIntType == target_type) {
    bool got_number = false;
    char number_buf[64] = {0};
    if (parse_ok && OB_NOT_NULL(json_base)) {
      if (ObJsonNodeType::J_INT == json_base->json_type()) {
        snprintf(number_buf, sizeof(number_buf), "%ld", static_cast<ObJsonInt *>(json_base)->value());
        got_number = true;
      } else if (ObJsonNodeType::J_UINT == json_base->json_type()) {
        snprintf(number_buf, sizeof(number_buf), "%lu", static_cast<ObJsonUint *>(json_base)->value());
        got_number = true;
      } else if (ObJsonNodeType::J_DOUBLE == json_base->json_type()) {
        snprintf(number_buf, sizeof(number_buf), "%.17g", static_cast<ObJsonDouble *>(json_base)->value());
        got_number = true;
      } else if (ObJsonNodeType::J_STRING == json_base->json_type()) {
        const ObString &text = static_cast<ObJsonString *>(json_base)->get_str();
        int64_t int_value = 0;
        if (OB_SUCCESS == ob_atoll(text.ptr(), int_value) && strlen(text.ptr()) == static_cast<size_t>(text.length())) {
          snprintf(number_buf, sizeof(number_buf), "%ld", int_value);
          got_number = true;
        }
      }
    }
    if (!got_number && !parse_ok) {
      int64_t int_value = 0;
      if (OB_SUCCESS == ob_atoll(model_output.ptr(), int_value)
          && strlen(model_output.ptr()) == static_cast<size_t>(model_output.length())) {
        snprintf(number_buf, sizeof(number_buf), "%ld", int_value);
        got_number = true;
      }
    }
    if (!got_number) {
      ret = OB_INVALID_DATA;
      LOG_WARN("[AI_COLUMN_WORKER] numeric target got non-numeric output", KR(ret), K(model_output));
    } else {
      converted = ObString(static_cast<int32_t>(strlen(number_buf)), number_buf);
      if (OB_FAIL(ob_write_string(allocator, converted, converted))) {
      } else {
        need_quote = false;
      }
    }
  } else if (ob_is_string_type(target_type)) {
    if (parse_ok && OB_NOT_NULL(json_base) && ObJsonNodeType::J_STRING == json_base->json_type()) {
      if (OB_FAIL(ob_write_string(allocator,
                                  static_cast<ObJsonString *>(json_base)->get_str(),
                                  converted))) {
      }
    } else if (OB_FAIL(ob_write_string(allocator, model_output, converted))) {
    }
    need_quote = true;
  } else if (ObCollectionSQLType == target_type) {  // vector(N): stored as a UDT collection
    if (!parse_ok || OB_ISNULL(json_base) || ObJsonNodeType::J_ARRAY != json_base->json_type()) {
      ret = OB_INVALID_DATA;
      LOG_WARN("[AI_COLUMN_WORKER] vector target got invalid array", KR(ret), K(model_output));
    } else if (static_cast<ObJsonArray *>(json_base)->element_count() != ai_column.get_target_dim()) {
      ret = OB_ERR_INVALID_VECTOR_DIM;
      LOG_WARN("[AI_COLUMN_WORKER] vector dimension mismatch", KR(ret),
               "expected", ai_column.get_target_dim(),
               "actual", static_cast<ObJsonArray *>(json_base)->element_count());
    } else if (OB_FAIL(ob_write_string(allocator, model_output, converted))) {
    } else {
      need_quote = true;
    }
  } else {
    ret = OB_NOT_SUPPORTED;
    LOG_WARN("[AI_COLUMN_WORKER] unsupported ai column target type", KR(ret), "type", target_type);
  }
  return ret;
}

// Calls the upstream model for one plan (direct C++ path: no SQL session).
int call_model(ObArenaAllocator &allocator,
               ObSchemaGetterGuard &schema_guard,
               const AiColumnDefView &ai_column,
               const ObString &input,
               ObString &model_output)
{
  int ret = OB_SUCCESS;
  ObAIFuncExprInfo *info = nullptr;
  share::ObAiModelEndpointInfo endpoint_info;
  query::ObIAiEndpointResolver *endpoint_resolver = nullptr;
  ObJsonObject *config = nullptr;
  const ObString &model_name = ai_column.get_model_name();
  if (OB_FAIL(ObAIFuncUtils::get_ai_func_info(allocator, model_name, schema_guard, info))) {
    LOG_WARN("[AI_COLUMN_WORKER] resolve ai func info failed", KR(ret), K(model_name));
  } else if (OB_ISNULL(endpoint_resolver =
                 share::server_service<query::ObIAiEndpointResolver>())) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("[AI_COLUMN_WORKER] ai endpoint resolver not ready", KR(ret));
  } else if (OB_FAIL(endpoint_resolver->resolve_by_model_name(
                 model_name, allocator, endpoint_info))) {
    LOG_WARN("[AI_COLUMN_WORKER] resolve ai model endpoint failed", KR(ret), K(model_name));
  } else if (!ai_column.get_config_json().empty()) {
    ObString config_str = ai_column.get_config_json();
    if (OB_FAIL(ObAIFuncJsonUtils::get_json_object_form_str(allocator, config_str, config))) {
      LOG_WARN("[AI_COLUMN_WORKER] parse ai column config json failed", KR(ret));
    }
  }
  if (OB_SUCC(ret)) {
    ObAIFuncModel model(allocator, *info, endpoint_info);
    // The worker owns the retry policy (task.retry_count), never the HTTP client.
    model.set_client_max_retry_times(0);
    // Bound one upstream attempt so a black-holed endpoint cannot block the worker
    // for curl's default 60s, while slow-but-alive providers still get to answer.
    model.set_client_timeout_sec(WORKER_ATTEMPT_TOTAL_TIMEOUT_SEC);
    model.set_client_connect_timeout_ms(WORKER_ATTEMPT_CONNECT_TIMEOUT_MS);
    if (AiColumnFuncType::EMBED == ai_column.get_ai_func_type()) {
      ObString embedding_input = input;
      if (OB_FAIL(model.call_dense_embedding(embedding_input, config, model_output))) {
        LOG_WARN("[AI_COLUMN_WORKER] embedding model call failed", KR(ret));
      }
    } else {
      ObString type_prompt = ai_column.get_type_prompt();
      ObString content = input;
      if (OB_FAIL(model.call_completion_with_system(type_prompt, content, config,
                                                     model_output))) {
        LOG_WARN("[AI_COLUMN_WORKER] completion model call failed", KR(ret));
      }
    }
  }
  return ret;
}

// Appends `db`.`table` to the SQL text (identifier quoting, no backtick escape:
// table names created through the AI-column DDL path do not contain backticks).
int append_qualified_table(ObSqlString &sql, const ObString &database_name,
                           const ObString &table_name)
{
  int ret = sql::ai_column_append_escaped_identifier(sql, database_name);
  if (OB_SUCC(ret)) {
    ret = sql.append(".");
  }
  if (OB_SUCC(ret)) {
    ret = sql::ai_column_append_escaped_identifier(sql, table_name);
  }
  return ret;
}

int append_identifier(ObSqlString &sql, const ObString &name)
{
  return sql::ai_column_append_escaped_identifier(sql, name);
}

// Appends the value of one terminal column to the publish UPDATE SET list.
int append_publish_assignment(ObSqlString &sql,
                              bool &first,
                              const ColumnPlan &plan,
                              const ObAiColumnTaskGroup &group,
                              const int64_t request_id)
{
  int ret = OB_SUCCESS;
  // Assignments are comma-separated: a FAILED column has no result value, so the
  // comma before its hidden-state assignment must depend on whether a previous
  // assignment (this column's value or any earlier column) was already emitted.
  if (ColumnPlan::OUTCOME_SUCCESS == plan.outcome_) {
    if (!first && OB_FAIL(sql.append(", "))) {
    } else if (OB_SUCC(ret) && OB_FAIL(append_identifier(
                 sql, plan.result_column_->get_column_name_str()))) {
    } else if (OB_SUCC(ret) && OB_FAIL(sql.append(" = "))) {
    } else if (OB_SUCC(ret) && plan.is_sql_null_) {
      if (OB_FAIL(sql.append("NULL"))) {
      }
    } else if (OB_SUCC(ret)
               && (ObCollectionSQLType == plan.def_->get_target_type()
                   || ob_is_string_type(plan.def_->get_target_type())
                   || ob_is_json(plan.def_->get_target_type()))) {
      if (OB_FAIL(ObAiColumnTaskOperator::append_string_literal(sql, plan.converted_value_))) {
      }
    } else if (OB_SUCC(ret) && OB_FAIL(sql.append(plan.converted_value_))) {
    }
    if (OB_SUCC(ret)) {
      first = false;
    }
  }
  if (OB_SUCC(ret)) {
    if (!first && OB_FAIL(sql.append(", "))) {
    } else if (OB_SUCC(ret) && OB_FAIL(append_identifier(
                 sql, plan.state_column_->get_column_name_str()))) {
    } else if (OB_SUCC(ret) && OB_FAIL(sql.append_fmt(" = %ld",
                 ColumnPlan::OUTCOME_SUCCESS == plan.outcome_
                     ? ObAiColumnWorkerProcessor::HIDDEN_STATE_READY
                     : ObAiColumnWorkerProcessor::HIDDEN_STATE_FAILED))) {
    }
    if (OB_SUCC(ret)) {
      first = false;
    }
  }
  UNUSEDx(group, request_id);
  return ret;
}

int publish_terminal_columns(ObMySQLProxy &sql_proxy,
                             ObAiColumnTaskOperator &task_operator,
                             ObAiColumnTaskGroup &group,
                             const ObString &table_name,
                             ObIArray<ColumnPlan> &plans)
{
  int ret = OB_SUCCESS;
  ObSqlString sql;
  ObMySQLTransaction trans;
  int64_t affected_rows = 0;
  if (plans.empty()) {
  } else if (OB_FAIL(sql.append("UPDATE "))) {
  } else if (OB_FAIL(append_qualified_table(sql, group.get_database_name(),
                                            table_name))) {
  } else if (OB_FAIL(sql.append(" SET "))) {
  } else if (OB_FAIL(trans.start(&sql_proxy))) {
    LOG_WARN("[AI_COLUMN_WORKER] start publish transaction failed", KR(ret),
              K(group));
  } else {
    bool first = true;
    for (int64_t i = 0; OB_SUCC(ret) && i < plans.count(); ++i) {
      ColumnPlan &plan = plans.at(i);
      if (OB_FAIL(append_publish_assignment(sql, first, plan, group,
                                            static_cast<int64_t>(group.get_request_id())))) {
      }
    }
  }
  if (OB_SUCC(ret)) {
    ret = sql.append_fmt(" WHERE %.*s", group.get_rowkey_predicate().length(),
                         group.get_rowkey_predicate().ptr());
  }
  // Guard request and definition/spec; owner-fenced task deletion below runs in
  // this same transaction, so any task mismatch rolls back the user-row update.
  for (int64_t i = 0; OB_SUCC(ret) && i < plans.count(); ++i) {
    const ColumnPlan &plan = plans.at(i);
    if (OB_FAIL(sql.append(" AND "))) {
    } else if (OB_FAIL(append_identifier(sql, plan.request_column_->get_column_name_str()))) {
    } else if (OB_FAIL(sql.append_fmt(" = %lu AND ", group.get_request_id()))) {
    } else if (OB_FAIL(append_identifier(sql, plan.spec_column_->get_column_name_str()))) {
    } else if (OB_FAIL(sql.append_fmt(" = %ld", plan.entry_->definition_version_))) {
    }
  }
  if (OB_SUCC(ret)) {
    if (OB_FAIL(trans.write(sql.ptr(), affected_rows))) {
      LOG_WARN("[AI_COLUMN_WORKER] publish user row failed", KR(ret), K(sql),
                K(group));
    } else if (0 == affected_rows) {
      // Row deleted / request or spec superseded: discard only this owner's tasks.
      LOG_INFO("[AI_COLUMN_WORKER] publish matched no row, dropping terminal tasks",
               K(group), K(affected_rows));
      if (OB_FAIL(task_operator.delete_group(trans, group,
                                            group.get_entry_count(), true))) {
        LOG_WARN("[AI_COLUMN_WORKER] stale task group cleanup failed", KR(ret),
                  K(group));
      }
    } else if (OB_FAIL(task_operator.delete_group(trans, group,
                                                 group.get_entry_count(), false))) {
      // A changed owner fences this user-row mutation by rolling back the transaction.
      LOG_WARN("[AI_COLUMN_WORKER] owner-fenced task deletion failed", KR(ret),
                K(group));
    }
  }
  if (trans.is_started()) {
    int tmp_ret = OB_SUCCESS;
    if (OB_SUCCESS != (tmp_ret = trans.end(OB_SUCC(ret)))) {
      LOG_WARN("[AI_COLUMN_WORKER] end publish transaction failed", KR(ret),
                K(tmp_ret), K(group));
      ret = OB_SUCC(ret) ? tmp_ret : ret;
    }
  }
  return ret;
}

}  // namespace

int ObAiColumnWorkerProcessor::process_group(ObAiColumnTaskGroup &group)
{
  int ret = OB_SUCCESS;
  ObArenaAllocator allocator("AiColProc");
  ObSchemaGetterGuard schema_guard;
  const ObTableSchema *table_schema = nullptr;
  ObSEArray<ColumnPlan, 4> plans;
  ObSEArray<int64_t, 4> unresolved_column_ids;
  bool row_exists = true;
  if (!is_inited()) {
    ret = OB_NOT_INIT;
  } else if (OB_ISNULL(GCTX.schema_service_)) {
    ret = OB_ERR_UNEXPECTED;
  } else if (OB_FAIL(GCTX.schema_service_->get_runtime_schema_guard(schema_guard))) {
  } else if (OB_FAIL(schema_guard.get_table_schema(
                 static_cast<uint64_t>(group.get_table_id()), table_schema))) {
  } else if (OB_ISNULL(table_schema)) {
    ret = OB_TABLE_NOT_EXIST;
    LOG_WARN("[AI_COLUMN_WORKER] ai column table not exist, drop tasks", KR(ret), K(group));
  }
  if (OB_TABLE_NOT_EXIST == ret) {
    // The owning table was dropped while this task was queued. Remove only this
    // lease owner's task rows; a newer claimant must remain untouched.
    ret = OB_SUCCESS;
    ObMySQLTransaction trans;
    if (OB_FAIL(trans.start(sql_proxy_))) {
    } else if (OB_FAIL(task_operator_->delete_group(trans, group,
                                                    group.get_entry_count(), true))) {
    }
    if (trans.is_started()) {
      const int tmp_ret = trans.end(OB_SUCC(ret));
      if (OB_SUCCESS != tmp_ret && OB_SUCC(ret)) { ret = tmp_ret; }
    }
    return ret;
  }
  // Phase 1: resolve each task row against the current table schema (primary path).
  ObSEArray<AiColumnDefView, 4> schema_defs;
  ObSEArray<int64_t, 4> schema_def_idx;   // entry index -> schema_defs index, -1 if missing
  ObSEArray<int64_t, 4> missing_column_ids;
  for (int64_t i = 0; OB_SUCC(ret) && i < group.get_entries().count(); ++i) {
    const ObAiColumnTaskEntry &entry = group.get_entries().at(i);
    const ObAiColumnSchema *ai_column =
        table_schema->get_ai_column_by_column_id(static_cast<uint64_t>(entry.column_id_));
    if (OB_ISNULL(ai_column)) {
      ret = schema_def_idx.push_back(-1);
      if (OB_SUCC(ret)) {
        ret = missing_column_ids.push_back(entry.column_id_);
      }
    } else if (entry.definition_version_ != ai_column->get_definition_version()) {
      LOG_INFO("[AI_COLUMN_WORKER] stale definition version, drop task",
               K(entry), "current", ai_column->get_definition_version());
      ret = schema_def_idx.push_back(-1);
      if (OB_SUCC(ret)) {
        ret = unresolved_column_ids.push_back(entry.column_id_);
      }
    } else {
      AiColumnDefView def;
      if (OB_FAIL(fill_def_from_schema(*ai_column, def))) {
      } else if (OB_FAIL(schema_defs.push_back(def))) {
      } else {
        ret = schema_def_idx.push_back(schema_defs.count() - 1);
      }
    }
  }
  // Phase 2 (fallback): definitions not present in the runtime table schema (the
  // schema loader may lag right after ADD/MODIFY AI COLUMN) are read from the
  // __all_ai_column catalog. This path is loud on purpose and never replaces the
  // primary schema path when the schema already carries the definition.
  ObSEArray<AiColumnDefView, 4> catalog_defs;
  ObSEArray<int64_t, 4> catalog_def_idx;  // entry index -> catalog_defs index, -1 if missing
  if (OB_SUCC(ret) && !missing_column_ids.empty()) {
    int tmp_ret = fetch_catalog_defs(*sql_proxy_, allocator,
                                     group.get_table_id(), missing_column_ids,
                                     catalog_defs);
    if (OB_SUCCESS != tmp_ret) {
      LOG_WARN("[AI_COLUMN_WORKER] FALLBACK catalog ai column fetch failed", K(tmp_ret),
               "table_id", group.get_table_id(),
               "missing_columns", missing_column_ids.count());
      ret = OB_SUCC(ret) ? tmp_ret : ret;
    } else {
      LOG_INFO("[AI_COLUMN_WORKER] FALLBACK using catalog ai column definitions",
               "table_id", group.get_table_id(),
               "missing_columns", missing_column_ids.count(),
               "fetched_defs", catalog_defs.count());
    }
  }
  // Phase 3: build plans. Views live in the two arrays above (stable now), so
  // plan.def_ pointers stay valid for the rest of process_group.
  for (int64_t i = 0; OB_SUCC(ret) && i < group.get_entries().count(); ++i) {
    const ObAiColumnTaskEntry &entry = group.get_entries().at(i);
    const AiColumnDefView *def_view = nullptr;
    if (schema_def_idx.at(i) >= 0) {
      def_view = &schema_defs.at(schema_def_idx.at(i));
    } else if (!catalog_defs.empty()) {
      for (int64_t k = 0; OB_SUCC(ret) && k < catalog_defs.count(); ++k) {
        if (catalog_defs.at(k).get_column_id() == static_cast<uint64_t>(entry.column_id_)) {
          def_view = &catalog_defs.at(k);
          break;
        }
      }
    }
    if (OB_FAIL(ret)) {
    } else if (OB_ISNULL(def_view)) {
      if (schema_def_idx.at(i) < 0) {
        // Not in schema and not in catalog: column really dropped.
        LOG_INFO("[AI_COLUMN_WORKER] ai column dropped, drop task", K(entry));
        ret = unresolved_column_ids.push_back(entry.column_id_);
      }
    } else if (entry.definition_version_ != def_view->get_definition_version()) {
      LOG_INFO("[AI_COLUMN_WORKER] stale definition version, drop task",
               K(entry), "current", def_view->get_definition_version());
      ret = unresolved_column_ids.push_back(entry.column_id_);
    } else {
      ColumnPlan plan;
      plan.entry_ = &entry;
      plan.def_ = def_view;
      plan.max_retries_ = def_view->get_max_retries();
      plan.result_column_ = table_schema->get_column_schema(def_view->get_column_id());
      plan.state_column_ = table_schema->get_column_schema(def_view->get_state_column_id());
      plan.request_column_ = table_schema->get_column_schema(def_view->get_request_column_id());
      plan.spec_column_ = table_schema->get_column_schema(def_view->get_result_spec_column_id());
      if (OB_ISNULL(plan.result_column_) || OB_ISNULL(plan.state_column_)
          || OB_ISNULL(plan.request_column_) || OB_ISNULL(plan.spec_column_)) {
        LOG_WARN("[AI_COLUMN_WORKER] hidden ai column missing, drop task", K(entry));
        ret = unresolved_column_ids.push_back(entry.column_id_);
      } else {
        if (ObAiColumnTaskOperator::RESULT_STATE_SUCCESS == entry.result_state_) {
          plan.outcome_ = ColumnPlan::OUTCOME_SUCCESS;
          plan.converted_value_ = entry.result_value_;
        } else if (ObAiColumnTaskOperator::RESULT_STATE_SQL_NULL == entry.result_state_) {
          plan.outcome_ = ColumnPlan::OUTCOME_SUCCESS;
          plan.is_sql_null_ = true;
        } else if (ObAiColumnTaskOperator::RESULT_STATE_FAILED == entry.result_state_) {
          plan.outcome_ = ColumnPlan::OUTCOME_FAILED;
        } else if (ObAiColumnTaskOperator::RESULT_STATE_UNRESOLVED != entry.result_state_) {
          ret = OB_INVALID_DATA;
        }
        if (OB_SUCC(ret)) { ret = plans.push_back(plan); }
      }
    }
  }
  // A group containing a dropped column or a stale definition is obsolete as a
  // whole. Never publish its remaining siblings under the old request/spec.
  if (OB_SUCC(ret) && !unresolved_column_ids.empty()) {
    ObMySQLTransaction trans;
    if (OB_FAIL(trans.start(sql_proxy_))) {
    } else if (OB_FAIL(task_operator_->delete_group(trans, group,
                                                    group.get_entry_count(), true))) {
    }
    if (trans.is_started()) {
      int tmp_ret = OB_SUCCESS;
      if (OB_SUCCESS != (tmp_ret = trans.end(OB_SUCC(ret)))) {
        ret = OB_SUCC(ret) ? tmp_ret : ret;
      }
    }
    if (OB_FAIL(ret)) {
      LOG_WARN("[AI_COLUMN_WORKER] drop stale task group failed", KR(ret), K(group));
    } else {
      return OB_SUCCESS;
    }
  }
  // Verify the source request/spec and materialize only unresolved inputs in one
  // consistent read before any upstream call. Cached terminal siblings skip SQL
  // expression evaluation as well as model inference.
  bool request_matches = true;
  bool stamp_null = false;
  bool has_unresolved = false;
  for (int64_t i = 0; i < plans.count(); ++i) {
    has_unresolved = has_unresolved || ColumnPlan::OUTCOME_RETRY == plans.at(i).outcome_;
  }
  if (OB_SUCC(ret) && !plans.empty() && has_unresolved) {
    if (OB_FAIL(eval_group_inputs(*sql_proxy_, allocator, group,
                                  table_schema->get_table_name_str(), plans,
                                  row_exists, request_matches, stamp_null))) {
      LOG_WARN("[AI_COLUMN_WORKER] verify request/spec and evaluate inputs failed", KR(ret), K(group));
    }
  }
  if (OB_SUCC(ret) && row_exists && !request_matches && stamp_null) {
    // Give the (idempotent) DDL backfill stamping a few seconds to land before
    // declaring the group obsolete; drop it only after repeated stamp-less claims.
    bool all_young = true;
    for (int64_t i = 0; i < group.get_entries().count(); ++i) {
      if (group.get_entries().at(i).retry_count_ >= 3) {
        all_young = false;
        break;
      }
    }
    if (all_young) {
      ObSEArray<int64_t, 4> all_column_ids;
      for (int64_t i = 0; OB_SUCC(ret) && i < group.get_entries().count(); ++i) {
        ret = all_column_ids.push_back(group.get_entries().at(i).column_id_);
      }
      if (OB_SUCC(ret)) {
        int tmp_ret = task_operator_->retry_group(
            group, all_column_ids, ObAiColumnTaskOperator::DEFAULT_RETRY_BACKOFF_US,
            ObString());
        if (OB_SUCCESS != tmp_ret) {
          LOG_WARN("[AI_COLUMN_WORKER] retry stamp-less task group failed", K(tmp_ret),
                   K(group));
        } else {
          LOG_INFO("[AI_COLUMN_WORKER] hidden request/spec stamp not ready, retry group",
                   K(group));
          return OB_SUCCESS;
        }
      }
    }
  }
  if (OB_SUCC(ret) && row_exists && !request_matches) {
    LOG_INFO("[AI_COLUMN_WORKER] source request/spec changed before model call; drop stale group",
             K(group));
    ObMySQLTransaction trans;
    if (OB_FAIL(trans.start(sql_proxy_))) {
    } else if (OB_FAIL(task_operator_->delete_group(trans, group,
                                                    group.get_entry_count(), true))) {
    }
    if (trans.is_started()) {
      const int tmp_ret = trans.end(OB_SUCC(ret));
      if (OB_SUCCESS != tmp_ret && OB_SUCC(ret)) { ret = tmp_ret; }
    }
    if (OB_SUCC(ret)) { return OB_SUCCESS; }
  }
  // Model calls + target-type conversion, off the poller thread.
  if (OB_SUCC(ret) && row_exists && !plans.empty()) {
    for (int64_t i = 0; OB_SUCC(ret) && i < plans.count(); ++i) {
      ColumnPlan &plan = plans.at(i);
      if (ColumnPlan::OUTCOME_RETRY != plan.outcome_ || plan.is_sql_null_) {
        continue;
      }
      ObString model_output;
      bool need_quote = false;
      int tmp_ret = call_model(allocator, schema_guard, *plan.def_,
                               plan.input_, model_output);
      if (OB_SUCCESS == tmp_ret) {
        tmp_ret = convert_model_output(allocator, *plan.def_, model_output,
                                       plan.converted_value_, need_quote);
      }
      if (OB_SUCCESS == tmp_ret) {
        plan.outcome_ = ColumnPlan::OUTCOME_SUCCESS;
      } else {
        const int64_t next_retry = plan.entry_->retry_count_ + 1;
        plan.outcome_ = next_retry <= plan.max_retries_ ? ColumnPlan::OUTCOME_RETRY
                                                        : ColumnPlan::OUTCOME_FAILED;
        plan.error_message_ = ObString();
        LOG_INFO("[AI_COLUMN_WORKER] ai column attempt failed",
                 "table_id", group.get_table_id(),
                 "request_id", group.get_request_id(),
                 "column_id", plan.entry_->column_id_,
                 "retry_count", plan.entry_->retry_count_,
                 "max_retries", plan.max_retries_,
                 "outcome", static_cast<int64_t>(plan.outcome_),
                 "err", tmp_ret);
      }
    }
  }
  // Persist every newly terminal result before deciding whether this group can
  // be published. This makes successful siblings reusable across retries and
  // process restarts, while keeping them invisible until the full group is done.
  if (OB_SUCC(ret) && row_exists && !plans.empty()) {
    ObSEArray<int64_t, 4> retry_column_ids;
    ObSEArray<ObAiColumnTaskStage, 4> stages;
    for (int64_t i = 0; OB_SUCC(ret) && i < plans.count(); ++i) {
      ColumnPlan &plan = plans.at(i);
      if (ColumnPlan::OUTCOME_RETRY == plan.outcome_) {
        if (OB_FAIL(retry_column_ids.push_back(plan.entry_->column_id_))) {
        }
      } else if (ObAiColumnTaskOperator::RESULT_STATE_UNRESOLVED == plan.entry_->result_state_) {
        const int64_t result_state = plan.is_sql_null_
            ? ObAiColumnTaskOperator::RESULT_STATE_SQL_NULL
            : ColumnPlan::OUTCOME_SUCCESS == plan.outcome_
                ? ObAiColumnTaskOperator::RESULT_STATE_SUCCESS
                : ObAiColumnTaskOperator::RESULT_STATE_FAILED;
        const ObString result_value = ObAiColumnTaskOperator::RESULT_STATE_SUCCESS == result_state
            ? plan.converted_value_ : ObString();
        if (OB_FAIL(stages.push_back(ObAiColumnTaskStage(plan.entry_->column_id_,
                                                        result_state, result_value)))) {
        }
      }
    }
    if (OB_SUCC(ret) && !stages.empty()
        && OB_FAIL(task_operator_->stage_results(group, stages))) {
      LOG_WARN("[AI_COLUMN_WORKER] stage terminal task results failed", KR(ret), K(group));
    }
    if (OB_SUCC(ret) && !retry_column_ids.empty()) {
      if (OB_FAIL(task_operator_->retry_group(group, retry_column_ids,
                                              ObAiColumnTaskOperator::DEFAULT_RETRY_BACKOFF_US,
                                              ObString()))) {
        LOG_WARN("[AI_COLUMN_WORKER] schedule whole group retry failed", KR(ret), K(group));
      }
    } else if (OB_SUCC(ret)) {
      if (OB_FAIL(publish_terminal_columns(*sql_proxy_, *task_operator_, group,
                                           table_schema->get_table_name_str(), plans))) {
        LOG_WARN("[AI_COLUMN_WORKER] publish terminal group failed", KR(ret), K(group));
      }
    }
  } else if (OB_SUCC(ret) && !row_exists) {
    // Source row deleted or changed: drop all task rows of the group.
    LOG_INFO("[AI_COLUMN_WORKER] source row vanished, drop task group", K(group));
    if (OB_SUCC(ret)) {
      ObMySQLTransaction trans;
      if (OB_FAIL(trans.start(sql_proxy_))) {
      } else if (OB_FAIL(task_operator_->delete_group(trans, group,
                                                     group.get_entry_count(), true))) {
      }
      if (trans.is_started()) {
        int tmp_ret = OB_SUCCESS;
        if (OB_SUCCESS != (tmp_ret = trans.end(OB_SUCC(ret)))) {
          ret = OB_SUCC(ret) ? tmp_ret : ret;
        }
      }
    }
  }
  if (OB_FAIL(ret)) {
    // A hard local failure never loses the task: return the claim to PENDING.
    LOG_WARN("[AI_COLUMN_WORKER] process group hard failure, releasing claim",
              KR(ret), K(group));
    int tmp_ret = OB_SUCCESS;
    if (OB_SUCCESS != (tmp_ret = task_operator_->release_group(group))) {
      LOG_WARN("[AI_COLUMN_WORKER] release group after failure failed", K(tmp_ret),
                K(group));
    }
  }
  return ret;
}

}  // namespace observer
}  // namespace oceanbase

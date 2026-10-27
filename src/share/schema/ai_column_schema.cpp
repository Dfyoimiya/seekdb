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
#include <cctype>
#include <cstdint>
#include <cstdio>
#include "share/schema/ai_column_schema.h"
#include "share/schema/ob_table_schema.h"
#include "share/schema/ob_column_schema.h"
#include "share/schema/ob_schema_struct.h"
#include "lib/utility/ob_print_utils.h"

namespace oceanbase
{
namespace share
{
namespace schema
{
using namespace oceanbase::common;

ObAiColumnSchema::ObAiColumnSchema()
{
  reset();
}

void ObAiColumnSchema::reset()
{
  table_id_ = OB_INVALID_ID;
  column_id_ = OB_INVALID_ID;
  column_name_.reset();
  ai_func_type_ = static_cast<int64_t>(AiColumnFuncType::COMPLETE);
  model_name_.reset();
  normalized_expr_.reset();
  content_expr_sql_.reset();
  config_json_.reset();
  sync_mode_ = static_cast<int64_t>(AiColumnSyncMode::ASYNC);
  max_retries_ = 0;
  target_type_ = static_cast<int64_t>(ObMaxType);
  target_dim_ = 0;
  type_prompt_.reset();
  state_column_id_ = OB_INVALID_ID;
  request_column_id_ = OB_INVALID_ID;
  result_spec_column_id_ = OB_INVALID_ID;
  definition_version_ = 0;
  dependency_column_ids_.reset();
}

int ObAiColumnSchema::assign(const ObAiColumnSchema &other)
{
  int ret = OB_SUCCESS;
  if (this != &other) {
    reset();
    table_id_ = other.table_id_;
    column_id_ = other.column_id_;
    column_name_ = other.column_name_; // shallow
    ai_func_type_ = other.ai_func_type_;
    model_name_ = other.model_name_; // shallow
    normalized_expr_ = other.normalized_expr_; // shallow
    content_expr_sql_ = other.content_expr_sql_; // shallow
    config_json_ = other.config_json_; // shallow
    sync_mode_ = other.sync_mode_;
    max_retries_ = other.max_retries_;
    target_type_ = other.target_type_;
    target_dim_ = other.target_dim_;
    type_prompt_ = other.type_prompt_; // shallow
    state_column_id_ = other.state_column_id_;
    request_column_id_ = other.request_column_id_;
    result_spec_column_id_ = other.result_spec_column_id_;
    definition_version_ = other.definition_version_;
    if (OB_FAIL(dependency_column_ids_.assign(other.dependency_column_ids_))) {
      LOG_WARN("failed to assign dependency column ids", KR(ret));
    }
  }
  return ret;
}

int ObAiColumnSchema::assign(ObIAllocator &allocator, const ObAiColumnSchema &other)
{
  int ret = OB_SUCCESS;
  reset();
  table_id_ = other.table_id_;
  column_id_ = other.column_id_;
  ai_func_type_ = other.ai_func_type_;
  sync_mode_ = other.sync_mode_;
  max_retries_ = other.max_retries_;
  target_type_ = other.target_type_;
  target_dim_ = other.target_dim_;
  state_column_id_ = other.state_column_id_;
  request_column_id_ = other.request_column_id_;
  result_spec_column_id_ = other.result_spec_column_id_;
  definition_version_ = other.definition_version_;
  if (OB_FAIL(ob_write_string(allocator, other.column_name_, column_name_))) {
    LOG_WARN("failed to copy column name", KR(ret));
  } else if (OB_FAIL(ob_write_string(allocator, other.model_name_, model_name_))) {
    LOG_WARN("failed to copy model name", KR(ret));
  } else if (OB_FAIL(ob_write_string(allocator, other.normalized_expr_, normalized_expr_))) {
    LOG_WARN("failed to copy normalized expr", KR(ret));
  } else if (OB_FAIL(ob_write_string(allocator, other.content_expr_sql_, content_expr_sql_))) {
    LOG_WARN("failed to copy content expr sql", KR(ret));
  } else if (OB_FAIL(ob_write_string(allocator, other.config_json_, config_json_))) {
    LOG_WARN("failed to copy config json", KR(ret));
  } else if (OB_FAIL(ob_write_string(allocator, other.type_prompt_, type_prompt_))) {
    LOG_WARN("failed to copy type prompt", KR(ret));
  } else if (OB_FAIL(dependency_column_ids_.assign(other.dependency_column_ids_))) {
    LOG_WARN("failed to assign dependency column ids", KR(ret));
  }
  return ret;
}

int ObAiColumnSchema::check_valid() const
{
  int ret = OB_SUCCESS;
  const int64_t ai_func_type = static_cast<int64_t>(ai_func_type_);
  if (OB_INVALID_ID == table_id_ || OB_INVALID_ID == column_id_) {
    ret = OB_INVALID_ERROR;
    LOG_WARN("ai column schema has invalid table/column id", KR(ret), K_(table_id), K_(column_id));
  } else if (column_name_.empty()) {
    ret = OB_INVALID_ERROR;
    LOG_WARN("ai column schema has empty column name", KR(ret), K_(column_id));
  } else if (ai_func_type < static_cast<int64_t>(AiColumnFuncType::COMPLETE)
             || ai_func_type > static_cast<int64_t>(AiColumnFuncType::EMBED)) {
    ret = OB_INVALID_ERROR;
    LOG_WARN("ai column schema has invalid ai function type", KR(ret), K_(ai_func_type));
  } else if (model_name_.empty()) {
    ret = OB_INVALID_ERROR;
    LOG_WARN("ai column schema has empty model name", KR(ret), K_(column_id));
  } else if (normalized_expr_.empty()) {
    ret = OB_INVALID_ERROR;
    LOG_WARN("ai column schema has empty normalized expr", KR(ret), K_(column_id));
  } else if (static_cast<int64_t>(sync_mode_) != static_cast<int64_t>(AiColumnSyncMode::ASYNC)) {
    ret = OB_NOT_SUPPORTED;
    LOG_WARN("only async sync mode is supported for ai column", KR(ret), K_(sync_mode));
  } else if (max_retries_ < 0 || max_retries_ > MAX_RETRIES_LIMIT) {
    ret = OB_INVALID_ERROR;
    LOG_WARN("ai column schema has invalid max retries", KR(ret), K_(max_retries));
  } else if (target_type_ < 0 || target_type_ > static_cast<int64_t>(ObMaxType)
             || (target_type_ == static_cast<int64_t>(ObMaxType)
                 && static_cast<AiColumnFuncType>(ai_func_type_) != AiColumnFuncType::EMBED)) {
    // ObMaxType is tolerated only for EMBED columns, whose vector collection type may be
    // described by target_dim alone at DDL time.
    ret = OB_INVALID_ERROR;
    LOG_WARN("ai column schema has invalid target type", KR(ret), K_(target_type));
  } else if (target_dim_ < 0) {
    ret = OB_INVALID_ERROR;
    LOG_WARN("ai column schema has invalid target dim", KR(ret), K_(target_dim));
  } else if (static_cast<AiColumnFuncType>(ai_func_type_) == AiColumnFuncType::EMBED
             && target_dim_ <= 0) {
    ret = OB_INVALID_ERROR;
    LOG_WARN("ai embed column requires a positive target dim", KR(ret), K_(target_dim));
  }
  return ret;
}

int64_t ObAiColumnSchema::get_convert_size() const
{
  int64_t convert_size = sizeof(*this);
  convert_size += column_name_.length();
  convert_size += model_name_.length();
  convert_size += normalized_expr_.length();
  convert_size += content_expr_sql_.length();
  convert_size += config_json_.length();
  convert_size += type_prompt_.length();
  convert_size += dependency_column_ids_.get_data_size();
  return convert_size;
}

int ObAiColumnSchema::remap_column_ids(
    const common::hash::ObHashMap<uint64_t, uint64_t> &column_id_map)
{
  int ret = OB_SUCCESS;
  uint64_t new_column_id = OB_INVALID_ID;
  if (OB_FAIL(remap_one_column_id(column_id_map, column_id_, new_column_id))) {
  } else if (FALSE_IT(column_id_ = new_column_id)) {
  } else if (OB_FAIL(remap_one_column_id(column_id_map, state_column_id_, new_column_id))) {
  } else if (FALSE_IT(state_column_id_ = new_column_id)) {
  } else if (OB_FAIL(remap_one_column_id(column_id_map, request_column_id_, new_column_id))) {
  } else if (FALSE_IT(request_column_id_ = new_column_id)) {
  } else if (OB_FAIL(remap_one_column_id(column_id_map, result_spec_column_id_, new_column_id))) {
  } else if (FALSE_IT(result_spec_column_id_ = new_column_id)) {
  }
  for (int64_t i = 0; OB_SUCC(ret) && i < dependency_column_ids_.count(); ++i) {
    if (OB_FAIL(remap_one_column_id(column_id_map, dependency_column_ids_.at(i), new_column_id))) {
    } else {
      dependency_column_ids_.at(i) = new_column_id;
    }
  }
  return ret;
}

int ObAiColumnSchema::remap_one_column_id(
    const common::hash::ObHashMap<uint64_t, uint64_t> &column_id_map,
    const uint64_t old_column_id,
    uint64_t &new_column_id)
{
  int ret = OB_SUCCESS;
  new_column_id = old_column_id;
  if (OB_INVALID_ID != old_column_id) {
    if (OB_FAIL(column_id_map.get_refactored(old_column_id, new_column_id))) {
      if (OB_HASH_NOT_EXIST == ret) {
        // Not part of this redistribution round: keep the original id.
        ret = OB_SUCCESS;
        new_column_id = old_column_id;
      } else {
        LOG_WARN("failed to find remapped column id", KR(ret), K(old_column_id));
      }
    }
  }
  return ret;
}

OB_DEF_SERIALIZE(ObAiColumnSchema)
{
  int ret = OB_SUCCESS;
  LST_DO_CODE(OB_UNIS_ENCODE,
              table_id_,
              column_id_,
              column_name_,
              ai_func_type_,
              model_name_,
              normalized_expr_,
              content_expr_sql_,
              config_json_,
              sync_mode_,
              max_retries_,
              target_type_,
              target_dim_,
              type_prompt_,
              state_column_id_,
              request_column_id_,
              result_spec_column_id_,
              definition_version_,
              dependency_column_ids_);
  return ret;
}

OB_DEF_DESERIALIZE(ObAiColumnSchema)
{
  int ret = OB_SUCCESS;
  LST_DO_CODE(OB_UNIS_DECODE,
              table_id_,
              column_id_,
              column_name_,
              ai_func_type_,
              model_name_,
              normalized_expr_,
              content_expr_sql_,
              config_json_,
              sync_mode_,
              max_retries_,
              target_type_,
              target_dim_,
              type_prompt_,
              state_column_id_,
              request_column_id_,
              result_spec_column_id_,
              definition_version_,
              dependency_column_ids_);
  return ret;
}

OB_DEF_SERIALIZE_SIZE(ObAiColumnSchema)
{
  int64_t len = 0;
  LST_DO_CODE(OB_UNIS_ADD_LEN,
              table_id_,
              column_id_,
              column_name_,
              ai_func_type_,
              model_name_,
              normalized_expr_,
              content_expr_sql_,
              config_json_,
              sync_mode_,
              max_retries_,
              target_type_,
              target_dim_,
              type_prompt_,
              state_column_id_,
              request_column_id_,
              result_spec_column_id_,
              definition_version_,
              dependency_column_ids_);
  return len;
}

namespace
{
int add_hidden_column(ObTableSchema &table_schema,
                      const uint64_t column_id,
                      const char *name_prefix,
                      const uint64_t result_column_id,
                      const uint64_t column_flag,
                      const ObObjType data_type)
{
  int ret = OB_SUCCESS;
  char col_name_buf[OB_MAX_COLUMN_NAME_BUF_LENGTH] = {'\0'};
  int64_t name_pos = 0;
  ObColumnSchemaV2 column_schema;
  if (OB_FAIL(databuff_printf(col_name_buf, sizeof(col_name_buf), name_pos,
                              "%s%lu", name_prefix, result_column_id))) {
    LOG_WARN("failed to build hidden ai column name", KR(ret), K(result_column_id));
  } else {
    column_schema.set_table_id(table_schema.get_table_id());
    column_schema.set_column_id(column_id);
    column_schema.set_rowkey_position(0);
    column_schema.set_index_position(0);
    column_schema.set_tbl_part_key_pos(0);
    column_schema.add_column_flag(column_flag);
    column_schema.set_is_hidden(true);
    column_schema.set_nullable(true);
    column_schema.set_data_type(data_type);
    column_schema.set_data_length(0);
    column_schema.set_collation_type(CS_TYPE_BINARY);
    column_schema.set_prev_column_id(UINT64_MAX);
    column_schema.set_next_column_id(UINT64_MAX);
    if (OB_FAIL(column_schema.set_column_name(col_name_buf))) {
      LOG_WARN("failed to set hidden ai column name", KR(ret), KCSTRING(col_name_buf));
    } else if (OB_FAIL(table_schema.add_column(column_schema))) {
      LOG_WARN("failed to add hidden ai column", KR(ret), KCSTRING(col_name_buf));
    }
  }
  return ret;
}
} // anonymous namespace

int parse_dependency_column_ids(const common::ObString &str,
                                common::ObSEArray<uint64_t, 4> &column_ids)
{
  int ret = OB_SUCCESS;
  column_ids.reset();
  const char *ptr = str.ptr();
  const int64_t len = str.length();
  int64_t pos = 0;
  if (OB_NOT_NULL(ptr) && len > 0) {
    while (OB_SUCC(ret) && pos < len) {
      // Skip separators / JSON brackets / whitespace.
      while (pos < len && !isdigit(static_cast<unsigned char>(ptr[pos]))) {
        ++pos;
      }
      if (pos >= len) {
        break;
      }
      uint64_t value = 0;
      bool overflow = false;
      while (pos < len && isdigit(static_cast<unsigned char>(ptr[pos]))) {
        const uint64_t digit = static_cast<uint64_t>(ptr[pos] - '0');
        if (value > (UINT64_MAX - digit) / 10) {
          overflow = true;
          break;
        }
        value = value * 10 + digit;
        ++pos;
      }
      if (OB_UNLIKELY(overflow)) {
        ret = OB_INVALID_ARGUMENT;
        LOG_WARN("dependency column id overflow", KR(ret), K(str));
      } else if (OB_FAIL(column_ids.push_back(value))) {
        LOG_WARN("failed to push dependency column id", KR(ret), K(value));
      }
    }
    // Skip the remainder of a malformed token so the outer loop can continue.
    while (pos < len && !isdigit(static_cast<unsigned char>(ptr[pos]))) {
      ++pos;
    }
  }
  return ret;
}

int format_dependency_column_ids(ObIAllocator &allocator,
                                 const common::ObIArray<uint64_t> &column_ids,
                                 common::ObString &str)
{
  int ret = OB_SUCCESS;
  str.reset();
  int64_t buf_len = 2; // '[' + ']'
  for (int64_t i = 0; i < column_ids.count(); ++i) {
    buf_len += 20 + (i > 0 ? 1 : 0); // max uint64 digits + comma
  }
  char *buf = static_cast<char *>(allocator.alloc(buf_len));
  if (OB_ISNULL(buf)) {
    ret = OB_ALLOCATE_MEMORY_FAILED;
    LOG_WARN("failed to allocate dependency column id buffer", KR(ret), K(buf_len));
  } else {
    int64_t pos = 0;
    buf[pos++] = '[';
    for (int64_t i = 0; OB_SUCC(ret) && i < column_ids.count(); ++i) {
      if (i > 0) {
        buf[pos++] = ',';
      }
      const int64_t written = snprintf(buf + pos, buf_len - pos, "%lu", column_ids.at(i));
      if (written < 0 || written >= buf_len - pos) {
        ret = OB_ERR_UNEXPECTED;
        LOG_WARN("failed to format dependency column id", KR(ret), K(written));
      } else {
        pos += written;
      }
    }
    if (OB_SUCC(ret)) {
      buf[pos++] = ']';
      str.assign_ptr(buf, pos);
    }
  }
  return ret;
}

int generate_ai_column_hidden_columns(ObTableSchema &table_schema,
                                      ObAiColumnSchema &ai_column)
{
  int ret = OB_SUCCESS;
  const uint64_t result_column_id = ai_column.get_column_id();
  if (!table_schema.is_valid() || !ai_column.is_valid() || OB_INVALID_ID == result_column_id) {
    ret = OB_INVALID_ARGUMENT;
    LOG_WARN("invalid argument to generate ai column hidden columns", KR(ret),
             K(table_schema.get_table_id()), K(result_column_id));
  } else if (OB_INVALID_ID != ai_column.get_state_column_id()
             || OB_INVALID_ID != ai_column.get_request_column_id()
             || OB_INVALID_ID != ai_column.get_result_spec_column_id()) {
    // Already generated; keep the helper idempotent for ALTER/MODIFY paths.
  } else if (OB_ISNULL(table_schema.get_column_schema(result_column_id))) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("ai result column does not exist in table schema", KR(ret),
             K(result_column_id), K(table_schema.get_table_id()));
  } else {
    const uint64_t state_column_id = table_schema.get_max_used_column_id() + 1;
    const uint64_t request_column_id = state_column_id + 1;
    const uint64_t result_spec_column_id = request_column_id + 1;
    if (OB_FAIL(add_hidden_column(table_schema, state_column_id, "__ai_state_",
                                  result_column_id, AI_COLUMN_STATE_COLUMN_FLAG,
                                  ObTinyIntType))) {
    } else if (OB_FAIL(add_hidden_column(table_schema, request_column_id, "__ai_request_",
                                         result_column_id, AI_COLUMN_REQUEST_COLUMN_FLAG,
                                         ObUInt64Type))) {
    } else if (OB_FAIL(add_hidden_column(table_schema, result_spec_column_id, "__ai_spec_",
                                         result_column_id, AI_COLUMN_SPEC_COLUMN_FLAG,
                                         ObIntType))) {
    } else {
      ObColumnSchemaV2 *result_column = table_schema.get_column_schema(result_column_id);
      ai_column.set_state_column_id(state_column_id);
      ai_column.set_request_column_id(request_column_id);
      ai_column.set_result_spec_column_id(result_spec_column_id);
      table_schema.set_max_used_column_id(result_spec_column_id);
      if (OB_ISNULL(result_column)) {
        ret = OB_ERR_UNEXPECTED;
        LOG_WARN("ai result column disappeared from table schema", KR(ret), K(result_column_id));
      } else {
        result_column->add_column_flag(AI_COLUMN_RESULT_COLUMN_FLAG);
      }
    }
  }
  return ret;
}

} // namespace schema
} // namespace share
} // namespace oceanbase

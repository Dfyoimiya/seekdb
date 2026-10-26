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
#include "lib/allocator/ob_allocator.h"
#include "lib/container/ob_se_array.h"
#include "lib/hash/ob_hashmap.h"
#include "lib/string/ob_string.h"
#include "lib/utility/ob_unify_serialize.h"
#include "lib/utility/ob_macro_utils.h"
#include "lib/utility/ob_print_utils.h"
#include "common/object/ob_obj_type.h"

namespace oceanbase
{
namespace share
{
namespace schema
{

class ObTableSchema;

// AI function kind declared by an AI COLUMN.
enum class AiColumnFuncType : int64_t
{
  COMPLETE = 0,
  EMBED = 1,
};

// Only async mode is supported for now; kept as a persisted enum for forward compatibility.
enum class AiColumnSyncMode : int64_t
{
  ASYNC = 0,
};

// Persisted definition of one AI COLUMN, stored as part of ObTableSchema.
//
// NOTE: ObString members are shallow by default (same convention as other schema
// classes). Use assign(ObIAllocator&, const ObAiColumnSchema&) for a deep copy, and
// ObTableSchema::add_ai_column() which deep-copies into the table schema allocator.
class ObAiColumnSchema
{
  OB_UNIS_VERSION(1);
public:
  static constexpr int64_t MAX_RETRIES_LIMIT = 1024;

  ObAiColumnSchema();
  ~ObAiColumnSchema() = default;

  void reset();
  // Shallow copy of all fields (strings/array point to the source memory).
  int assign(const ObAiColumnSchema &other);
  // Deep copy; all strings and the dependency array are copied into allocator.
  int assign(common::ObIAllocator &allocator, const ObAiColumnSchema &other);

  bool is_valid() const { return OB_SUCCESS == check_valid(); }
  int check_valid() const;
  int64_t get_convert_size() const;

  // Column id remap (used by ObTableSchema when column ids are redistributed).
  int remap_column_ids(const common::hash::ObHashMap<uint64_t, uint64_t> &column_id_map);

  uint64_t get_table_id() const { return table_id_; }
  void set_table_id(const uint64_t table_id) { table_id_ = table_id; }
  uint64_t get_column_id() const { return column_id_; }
  void set_column_id(const uint64_t column_id) { column_id_ = column_id; }
  const common::ObString &get_column_name() const { return column_name_; }
  void set_column_name(const common::ObString &column_name) { column_name_ = column_name; }
  AiColumnFuncType get_ai_func_type() const { return static_cast<AiColumnFuncType>(ai_func_type_); }
  int64_t get_ai_func_type_int() const { return ai_func_type_; }
  void set_ai_func_type(const AiColumnFuncType ai_func_type) { ai_func_type_ = static_cast<int64_t>(ai_func_type); }
  void set_ai_func_type_int(const int64_t ai_func_type) { ai_func_type_ = ai_func_type; }
  const common::ObString &get_model_name() const { return model_name_; }
  void set_model_name(const common::ObString &model_name) { model_name_ = model_name; }
  const common::ObString &get_normalized_expr() const { return normalized_expr_; }
  void set_normalized_expr(const common::ObString &normalized_expr) { normalized_expr_ = normalized_expr; }
  const common::ObString &get_content_expr_sql() const { return content_expr_sql_; }
  void set_content_expr_sql(const common::ObString &content_expr_sql) { content_expr_sql_ = content_expr_sql; }
  const common::ObString &get_config_json() const { return config_json_; }
  void set_config_json(const common::ObString &config_json) { config_json_ = config_json; }
  AiColumnSyncMode get_sync_mode() const { return static_cast<AiColumnSyncMode>(sync_mode_); }
  int64_t get_sync_mode_int() const { return sync_mode_; }
  void set_sync_mode(const AiColumnSyncMode sync_mode) { sync_mode_ = static_cast<int64_t>(sync_mode); }
  void set_sync_mode_int(const int64_t sync_mode) { sync_mode_ = sync_mode; }
  int64_t get_max_retries() const { return max_retries_; }
  void set_max_retries(const int64_t max_retries) { max_retries_ = max_retries; }
  common::ObObjType get_target_type() const { return static_cast<common::ObObjType>(target_type_); }
  void set_target_type(const common::ObObjType target_type) { target_type_ = static_cast<int64_t>(target_type); }
  int64_t get_target_type_int() const { return target_type_; }
  void set_target_type_int(const int64_t target_type) { target_type_ = target_type; }
  int64_t get_target_dim() const { return target_dim_; }
  void set_target_dim(const int64_t target_dim) { target_dim_ = target_dim; }
  const common::ObString &get_type_prompt() const { return type_prompt_; }
  void set_type_prompt(const common::ObString &type_prompt) { type_prompt_ = type_prompt; }
  uint64_t get_state_column_id() const { return state_column_id_; }
  void set_state_column_id(const uint64_t column_id) { state_column_id_ = column_id; }
  uint64_t get_request_column_id() const { return request_column_id_; }
  void set_request_column_id(const uint64_t column_id) { request_column_id_ = column_id; }
  uint64_t get_result_spec_column_id() const { return result_spec_column_id_; }
  void set_result_spec_column_id(const uint64_t column_id) { result_spec_column_id_ = column_id; }
  int64_t get_definition_version() const { return definition_version_; }
  void set_definition_version(const int64_t definition_version) { definition_version_ = definition_version; }
  const common::ObSEArray<uint64_t, 4> &get_dependency_column_ids() const { return dependency_column_ids_; }
  int set_dependency_column_ids(const common::ObIArray<uint64_t> &dependency_column_ids) { return dependency_column_ids_.assign(dependency_column_ids); }
  int add_dependency_column_id(const uint64_t column_id) { return dependency_column_ids_.push_back(column_id); }

  TO_STRING_KV(K_(table_id), K_(column_id), K_(column_name), K_(ai_func_type),
               K_(model_name), K_(normalized_expr), K_(content_expr_sql), K_(config_json),
               K_(sync_mode), K_(max_retries), K_(target_type), K_(target_dim),
               K_(type_prompt), K_(state_column_id), K_(request_column_id),
               K_(result_spec_column_id), K_(definition_version), K_(dependency_column_ids));

private:
  static int remap_one_column_id(
      const common::hash::ObHashMap<uint64_t, uint64_t> &column_id_map,
      const uint64_t old_column_id,
      uint64_t &new_column_id);

  uint64_t table_id_;
  uint64_t column_id_;
  common::ObString column_name_;
  int64_t ai_func_type_;     // AiColumnFuncType
  common::ObString model_name_;
  common::ObString normalized_expr_;
  common::ObString content_expr_sql_;
  common::ObString config_json_;
  int64_t sync_mode_;        // AiColumnSyncMode
  int64_t max_retries_;
  int64_t target_type_;      // common::ObObjType
  int64_t target_dim_;       // >0 for VECTOR(n), otherwise 0
  common::ObString type_prompt_;
  uint64_t state_column_id_;
  uint64_t request_column_id_;
  uint64_t result_spec_column_id_;
  int64_t definition_version_;
  common::ObSEArray<uint64_t, 4> dependency_column_ids_;
};

// Generates the 3 stored nullable hidden sibling columns of one AI COLUMN:
//   __ai_state_<result_column_id>   (tinyint)          state enum of the row
//   __ai_request_<result_column_id> (bigint unsigned)  per-row request id (staleness guard)
//   __ai_spec_<result_column_id>    (bigint)           definition version / result spec
// Column ids are allocated from table_schema.get_max_used_column_id()+1, the generated
// ids are written back into ai_column and max_used_column_id is advanced accordingly.
// Also tags the user-visible result column with AI_COLUMN_RESULT_COLUMN_FLAG.
// Idempotent: returns success without changes if the hidden ids are already set.
int generate_ai_column_hidden_columns(ObTableSchema &table_schema,
                                      ObAiColumnSchema &ai_column);

// Parses the catalog text form of dependency column ids. Accepts both the canonical
// JSON-array form "[1,2,3]" and comma-separated "1,2,3" (NULL/empty -> no ids).
int parse_dependency_column_ids(const common::ObString &str,
                                common::ObSEArray<uint64_t, 4> &column_ids);

// Formats dependency column ids as the canonical catalog text form "[1,2,3]".
int format_dependency_column_ids(common::ObIAllocator &allocator,
                                 const common::ObIArray<uint64_t> &column_ids,
                                 common::ObString &str);

} // namespace schema
} // namespace share
} // namespace oceanbase

/*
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

#ifndef OCEANBASE_SHARE_SCHEMA_OB_AI_COLUMN_SCHEMA_H_
#define OCEANBASE_SHARE_SCHEMA_OB_AI_COLUMN_SCHEMA_H_

#include <stdlib.h>
#include <string.h>
#include "lib/string/ob_string.h"
#include "lib/allocator/ob_allocator.h"
#include "lib/utility/ob_print_utils.h"
#include "share/ob_define.h"

namespace oceanbase
{
namespace share
{
namespace schema
{

// Metadata of one AI column. It is stored (serialized) in the extended_type_info
// of the AI result column in __all_column, so that it is replicated together with
// the table schema. The layout is length-prefixed to avoid escaping issues:
//   AI_COL_V1|max_retries|sync_async|state_id|request_id|result_spec_id|expr:<len>:<sql>|hint:<len>:<hint>
struct ObAiColumnInfo
{
  static const char *MAGIC() { return "AI_COL_V1"; }
  // must contain "Return exactly one valid JSON value"
  static const char *JSON_TYPE_HINT() { return "Return exactly one valid JSON value and nothing else."; }
  // must contain "base-10 integer"
  static const char *INTEGER_TYPE_HINT() { return "Return exactly one base-10 integer value and nothing else."; }
  static const char *VARCHAR_TYPE_HINT() { return ""; }
  // The metadata is carried in the column comment of the AI result column:
  //   <user comment>/*AI_COLUMN_INFO*/AI=<serialized info>
  static const char *COMMENT_TAG() { return "/*AI_COLUMN_INFO*/AI="; }
  static const char *VECTOR_TYPE_HINT() { return ""; }

  ObAiColumnInfo()
    : max_retries_(0),
      sync_async_(true),
      state_column_id_(common::OB_INVALID_ID),
      request_column_id_(common::OB_INVALID_ID),
      result_spec_column_id_(common::OB_INVALID_ID),
      expr_(),
      type_hint_()
  {}
  void reset()
  {
    max_retries_ = 0;
    sync_async_ = true;
    state_column_id_ = common::OB_INVALID_ID;
    request_column_id_ = common::OB_INVALID_ID;
    result_spec_column_id_ = common::OB_INVALID_ID;
    expr_.reset();
    type_hint_.reset();
  }
  bool is_valid() const
  {
    return !expr_.empty() && common::OB_INVALID_ID != state_column_id_
        && common::OB_INVALID_ID != request_column_id_
        && common::OB_INVALID_ID != result_spec_column_id_;
  }

  // Serialize into an ObString allocated from `allocator`.
  int serialize_to_string(common::ObIAllocator &allocator, common::ObString &result) const
  {
    int ret = common::OB_SUCCESS;
    result.reset();
    const int64_t buf_len = 256 + expr_.length() + type_hint_.length();
    char *buf = static_cast<char *>(allocator.alloc(buf_len));
    if (OB_ISNULL(buf)) {
      ret = common::OB_ALLOCATE_MEMORY_FAILED;
    } else {
      int64_t pos = 0;
      int64_t n = snprintf(buf + pos, buf_len - pos, "%s|%ld|%d|%lu|%lu|%lu",
                           MAGIC(), max_retries_, sync_async_ ? 1 : 0,
                           state_column_id_, request_column_id_, result_spec_column_id_);
      if (OB_UNLIKELY(n < 0 || n >= buf_len - pos)) {
        ret = common::OB_BUF_NOT_ENOUGH;
      } else {
        pos += n;
        n = snprintf(buf + pos, buf_len - pos, "|expr:%ld:", expr_.length());
        if (OB_UNLIKELY(n < 0 || n >= buf_len - pos)) {
          ret = common::OB_BUF_NOT_ENOUGH;
        } else {
          pos += n;
          if (expr_.length() > 0) {
            MEMCPY(buf + pos, expr_.ptr(), expr_.length());
            pos += expr_.length();
          }
          n = snprintf(buf + pos, buf_len - pos, "|hint:%ld:", type_hint_.length());
          if (OB_UNLIKELY(n < 0 || n >= buf_len - pos)) {
            ret = common::OB_BUF_NOT_ENOUGH;
          } else {
            pos += n;
            if (type_hint_.length() > 0) {
              MEMCPY(buf + pos, type_hint_.ptr(), type_hint_.length());
              pos += type_hint_.length();
            }
            result.assign_ptr(buf, static_cast<int32_t>(pos));
          }
        }
      }
    }
    return ret;
  }

  // Parse from the serialized form stored in `str`. ObString members point into `str`.
  int deserialize_from_string(const char *str_ptr, const int64_t str_len)
  {
    int ret = common::OB_SUCCESS;
    reset();
    const int64_t magic_len = static_cast<int64_t>(strlen(MAGIC()));
    const char *ptr = str_ptr;
    const char *end = str_ptr + str_len;
    if (OB_ISNULL(ptr) || str_len <= magic_len || 0 != strncmp(ptr, MAGIC(), magic_len)) {
      ret = common::OB_INVALID_ARGUMENT;
    } else {
      ptr += magic_len;
      int64_t nums[5] = {0, 0, 0, 0, 0};
      for (int64_t i = 0; OB_SUCC(ret) && i < 5; ++i) {
        if (ptr >= end || '|' != *ptr) {
          ret = common::OB_INVALID_ARGUMENT;
        } else {
          ++ptr;
          char *end_ptr = NULL;
          const int64_t val = static_cast<int64_t>(strtoull(ptr, &end_ptr, 10));
          if (NULL == end_ptr || end_ptr > end) {
            ret = common::OB_INVALID_ARGUMENT;
          } else {
            nums[i] = val;
            ptr = end_ptr;
          }
        }
      }
      const char *value = NULL;
      int64_t value_len = 0;
      if (OB_SUCC(ret) && OB_FAIL(read_field(ptr, end, "expr:", value, value_len))) {
      } else if (OB_SUCC(ret)) {
        max_retries_ = nums[0];
        sync_async_ = (1 == nums[1]);
        state_column_id_ = static_cast<uint64_t>(nums[2]);
        request_column_id_ = static_cast<uint64_t>(nums[3]);
        result_spec_column_id_ = static_cast<uint64_t>(nums[4]);
        expr_.assign_ptr(value, static_cast<int32_t>(value_len));
        if (OB_FAIL(read_field(ptr, end, "hint:", value, value_len))) {
        } else {
          type_hint_.assign_ptr(value, static_cast<int32_t>(value_len));
        }
      }
    }
    return ret;
  }

  TO_STRING_KV(K_(max_retries), K_(sync_async), K_(state_column_id), K_(request_column_id),
               K_(result_spec_column_id), K_(expr), K_(type_hint));

  int64_t max_retries_;
  bool sync_async_;
  uint64_t state_column_id_;
  uint64_t request_column_id_;
  uint64_t result_spec_column_id_;
  common::ObString expr_;       // AI function expression SQL text
  common::ObString type_hint_;  // extra prompt for the result type
private:
  // read "|name:<len>:<value>", where ptr points to the '|' right after the previous field
  static int read_field(const char *&ptr, const char *end, const char *name,
                        const char *&value, int64_t &value_len)
  {
    int ret = common::OB_SUCCESS;
    const int64_t name_len = static_cast<int64_t>(strlen(name));
    if (ptr >= end || '|' != *ptr) {
      ret = common::OB_INVALID_ARGUMENT;
    } else {
      ++ptr;
      if (end - ptr < name_len || 0 != strncmp(ptr, name, name_len)) {
        ret = common::OB_INVALID_ARGUMENT;
      } else {
        ptr += name_len;
        char *len_end = NULL;
        const int64_t len = strtoll(ptr, &len_end, 10);
        if (NULL == len_end || len_end >= end || len < 0 || ':' != *len_end) {
          ret = common::OB_INVALID_ARGUMENT;
        } else {
          ptr = len_end + 1;
          if (end - ptr < len) {
            ret = common::OB_INVALID_ARGUMENT;
          } else {
            value = ptr;
            value_len = len;
            ptr += len;
          }
        }
      }
    }
    return ret;
  }
};

} // namespace schema
} // namespace share
} // namespace oceanbase

#endif // OCEANBASE_SHARE_SCHEMA_OB_AI_COLUMN_SCHEMA_H_

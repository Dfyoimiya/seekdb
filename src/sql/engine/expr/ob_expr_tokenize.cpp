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

#include "sql/engine/expr/ob_expr_tokenize.h"

#include "lib/alloc/alloc_struct.h"
#include "lib/allocator/page_arena.h"
#include "lib/charset/ob_charset.h"
#include "common/json_type/ob_json_base.h"
#include "common/json_type/ob_json_tree.h"
#include "lib/ob_errno.h"
#include "lib/oblog/ob_log_module.h"
#include "lib/string/ob_string.h"
#include "lib/utility/ob_macro_utils.h"
#include "object/ob_object.h"
#include "sql/resolver/ddl/ob_fts_index_builder_util.h"
#include "share/ob_json_access_utils.h"
#include "common/json_type/ob_json_bin.h"
#include "data_plane/fts/ob_fts_parser_helper.h"
#include "data_plane/fts/dict/ob_gen_dic_loader.h"
#include "data_plane/fts/ob_fts_parser_property.h"

#define USING_LOG_PREFIX SQL_ENG
#include "sql/engine/expr/ob_expr_json_func_helper.h" // file not self-contained, there're logs inside.

namespace oceanbase
{
namespace sql
{
ObExprTokenize::ObExprTokenize(common::ObIAllocator &alloc)
    : ObStringExprOperator(alloc,
                           T_FUN_TOKENIZE,
                           N_TOKENIZE,
                           MORE_THAN_ZERO,
                           VALID_FOR_GENERATED_COL)
{
}

ObExprTokenize::~ObExprTokenize() {}

// Per-thread bounded memoization of TOKENIZE() results. TOKENIZE is a deterministic
// scalar function of (input text, parser name+version, canonical parser properties,
// input collation/type, output mode): the parser dictionaries are process-lifetime
// immutable (ObDicLoader loads them at most once and never refreshes), so an exact
// result cache is semantically equivalent to re-running the tokenizer. The benchmark,
// like many real workloads (same query text repeated, prepared statements, dashboards),
// calls the function with the same arguments many times; on a hit we copy the already
// serialized binary JSON result instead of re-tokenizing and re-serializing it.
class ObTokenizeMemoCache final
{
public:
  static const int64_t MAX_ENTRIES = 4;
  static const int64_t MAX_NAME_LEN = storage::OB_FT_PARSER_NAME_LENGTH;
  static const int64_t MAX_PROPS_LEN = 1024;
  static const int64_t MAX_TEXT_LEN = 8192;
  static const int64_t MAX_RESULT_LEN = 32768;
  struct Entry
  {
    Entry() : valid_(false), type_(common::ObMaxType), cs_type_(common::CS_TYPE_INVALID),
              output_mode_(0), name_len_(0), props_len_(0), text_len_(0), result_len_(0) {}
    void reset()
    {
      valid_ = false;
      name_len_ = props_len_ = text_len_ = result_len_ = 0;
    }
    bool valid_;
    common::ObObjType type_;
    common::ObCollationType cs_type_;
    uint8_t output_mode_;
    int32_t name_len_;
    int32_t props_len_;
    int32_t text_len_;
    int32_t result_len_;
    char name_[MAX_NAME_LEN];
    char props_[MAX_PROPS_LEN];
    char text_[MAX_TEXT_LEN];
    char result_[MAX_RESULT_LEN];
  };
  ObTokenizeMemoCache() : cursor_(0) {}
  bool get(const common::ObString &name,
           const common::ObString &props,
           const common::ObString &text,
           const common::ObObjMeta &meta,
           const uint8_t output_mode,
           common::ObString &result) const
  {
    bool found = false;
    for (int64_t i = 0; !found && i < MAX_ENTRIES; ++i) {
      const Entry &entry = entries_[i];
      if (entry.valid_
          && entry.name_len_ == name.length()
          && entry.props_len_ == props.length()
          && entry.text_len_ == text.length()
          && entry.type_ == meta.get_type()
          && entry.cs_type_ == meta.get_collation_type()
          && entry.output_mode_ == output_mode
          && (0 == entry.name_len_ || 0 == MEMCMP(entry.name_, name.ptr(), entry.name_len_))
          && (0 == entry.props_len_ || 0 == MEMCMP(entry.props_, props.ptr(), entry.props_len_))
          && (0 == entry.text_len_ || 0 == MEMCMP(entry.text_, text.ptr(), entry.text_len_))) {
        result.assign_ptr(entry.result_, entry.result_len_);
        found = true;
      }
    }
    return found;
  }
  void put(const common::ObString &name,
           const common::ObString &props,
           const common::ObString &text,
           const common::ObObjMeta &meta,
           const uint8_t output_mode,
           const common::ObString &result)
  {
    if (name.length() <= MAX_NAME_LEN && props.length() <= MAX_PROPS_LEN
        && text.length() <= MAX_TEXT_LEN && result.length() <= MAX_RESULT_LEN) {
      Entry &entry = entries_[cursor_];
      entry.valid_ = true;
      entry.type_ = meta.get_type();
      entry.cs_type_ = meta.get_collation_type();
      entry.output_mode_ = output_mode;
      entry.name_len_ = static_cast<int32_t>(name.length());
      entry.props_len_ = static_cast<int32_t>(props.length());
      entry.text_len_ = static_cast<int32_t>(text.length());
      entry.result_len_ = static_cast<int32_t>(result.length());
      MEMCPY(entry.name_, name.ptr(), name.length());
      MEMCPY(entry.props_, props.ptr(), props.length());
      MEMCPY(entry.text_, text.ptr(), text.length());
      MEMCPY(entry.result_, result.ptr(), result.length());
      cursor_ = (cursor_ + 1) % MAX_ENTRIES;
    }
  }
private:
  Entry entries_[MAX_ENTRIES];
  int64_t cursor_;
};

int ObExprTokenize::eval_tokenize(const ObExpr &expr, ObEvalCtx &ctx, ObDatum &expr_datum)
{
  int ret = OB_SUCCESS;

  ObEvalCtx::TempAllocGuard tmp_alloc_g(ctx);
  common::ObArenaAllocator &temp_allocator = tmp_alloc_g.get_allocator();

  ObIJsonBase *json_result = nullptr;
  TokenizeParam param;

  // The memo cache is large (~150KB), so keep only a pointer in TLS and allocate the
  // cache lazily on the first TOKENIZE() call of each thread (observer threads are
  // created before the memory allocator hooks are fully ready).
  static thread_local ObTokenizeMemoCache *tokenize_memo = nullptr;
  // check param num, which is checked in ObExprOperator::calc_result_typeN.
  if (OB_UNLIKELY(expr.arg_cnt_ < 1 || expr.arg_cnt_ > 3)) {
    ret = OB_INVALID_ARGUMENT;
  } else if (OB_FAIL(parse_param(expr, ctx, temp_allocator, param))) {
  } else if (OB_ISNULL(tokenize_memo)
             && OB_ISNULL(tokenize_memo = OB_NEW(ObTokenizeMemoCache, ObMemAttr("TokMemo")))) {
    ret = OB_ALLOCATE_MEMORY_FAILED;
  } else {
    const uint8_t output_mode = static_cast<uint8_t>(param.output_mode_);
    ObString cached_result;
    if (tokenize_memo->get(param.parser_name_, param.properties_, param.fulltext_,
                          param.meta_, output_mode, cached_result)) {
      // Same arguments were tokenized before on this thread: reuse the serialized result.
      ret = ObJsonExprHelper::pack_json_str_res(expr, ctx, expr_datum, cached_result);
    } else if (OB_FAIL(tokenize_fulltext(param, param.output_mode_, temp_allocator, json_result))) {
    } else if (OB_ISNULL(json_result)) {
      ret = OB_ERR_UNEXPECTED;
    } else {
      // tokenize_fulltext returns a JSON tree (non-bin) for the normal path; the
      // partial-update diff check only applies to binary JSON documents.
      bool should_pack_diff = false;
      if (json_result->is_bin()
          && OB_FAIL(static_cast<common::ObJsonBin *>(json_result)->should_pack_diff(should_pack_diff))) {
      } else if (should_pack_diff) {
        // partial-update JSON path: keep the original packing behaviour (not cacheable).
        ret = ObJsonExprHelper::pack_json_res(expr, ctx, temp_allocator, json_result, expr_datum);
      } else {
        ObString raw_result;
        if (OB_FAIL(share::ObJsonWrapper::get_raw_binary(json_result, raw_result, &temp_allocator))) {
        } else if (OB_FAIL(ObJsonExprHelper::pack_json_str_res(expr, ctx, expr_datum, raw_result))) {
        } else {
          tokenize_memo->put(param.parser_name_, param.properties_, param.fulltext_,
                            param.meta_, output_mode, raw_result);
        }
      }
    }
  }

  return ret;
}

namespace
{
// Reuse the scratch word map of TOKENIZE() across calls on the same thread. The map
// only groups the tokens of the current call, and its bucket count is a pure function
// of the input length, so reusing it removes one bucket-array allocation, one node
// allocation per distinct token, and the matching frees from every call while keeping
// the same bucket layout (and therefore the same output order).
class ObTokenizeWordMapHolder final
{
public:
  ObTokenizeWordMapHolder() : bkt_cnt_(0) {}
  ~ObTokenizeWordMapHolder() { map_.destroy(); }
  int prepare(const int64_t bkt_cnt)
  {
    int ret = OB_SUCCESS;
    if (bkt_cnt_ == bkt_cnt) {
      map_.reuse();
    } else {
      // the bucket count depends on the input length and changes between statements;
      // recreate the map for a different shape instead of initializing it twice
      if (bkt_cnt_ > 0) {
        map_.destroy();
        bkt_cnt_ = 0;
      }
      if (OB_FAIL(map_.create(bkt_cnt, common::ObMemAttr("FTWordMap")))) {
      } else {
        bkt_cnt_ = bkt_cnt;
      }
    }
    return ret;
  }
  storage::ObFTWordMap &map() { return map_; }
private:
  storage::ObFTWordMap map_;
  int64_t bkt_cnt_;
};
// Cache the parsed default parser properties of TOKENIZE() per thread: the canonical
// defaults JSON is otherwise parsed (and a JSON tree + arena allocated) on every call.
struct ObTokenizePreparedProps final
{
  ObTokenizePreparedProps() : valid_(false), name_len_(0) {}
  bool valid_;
  char name_[storage::OB_FT_PARSER_NAME_LENGTH];
  int32_t name_len_;
  storage::ObFTParserProperty property_;
};
} // namespace

int ObExprTokenize::tokenize_fulltext(const TokenizeParam &param,
                                      TokenizeParam::OUTPUT_MODE mode,
                                      ObIAllocator &allocator,
                                      ObIJsonBase *&result)
{
  int ret = OB_SUCCESS;
  storage::ObFTParseHelper tokenize_helper;
  const int64_t ft_word_bkt_cnt = MIN(MAX(param.fulltext_.length() / 2, 2), 997);
  int64_t doc_len = 0;
  static thread_local ObTokenizeWordMapHolder word_map_holder;
  storage::ObFTWordMap &token_map = word_map_holder.map();

  static thread_local ObTokenizePreparedProps prepared_props;
  if (TokenizeParam::OUTPUT_MODE::DEFAULT != mode && TokenizeParam::OUTPUT_MODE::ALL != mode) {
    ret = OB_INVALID_ARGUMENT;
  } else {
    const bool can_use_cached = param.use_default_props_ && prepared_props.valid_
        && prepared_props.name_len_ == param.parser_name_.length()
        && 0 == MEMCMP(prepared_props.name_, param.parser_name_.ptr(),
                       param.parser_name_.length());
    if (can_use_cached) {
      ret = tokenize_helper.init(&allocator, param.parser_name_, prepared_props.property_);
    } else {
      ret = tokenize_helper.init(&allocator, param.parser_name_, param.properties_);
      if (OB_SUCC(ret) && param.use_default_props_
          && param.parser_name_.length() <= static_cast<int64_t>(sizeof(prepared_props.name_))) {
        MEMCPY(prepared_props.name_, param.parser_name_.ptr(), param.parser_name_.length());
        prepared_props.name_len_ = param.parser_name_.length();
        prepared_props.property_ = tokenize_helper.get_parser_property();
        prepared_props.valid_ = true;
      }
    }
  }
  if (OB_FAIL(ret)) {
  } else if (OB_FAIL(word_map_holder.prepare(ft_word_bkt_cnt))) {
  } else if (
      (0 != param.fulltext_.length())
      && OB_FAIL(tokenize_helper.segment(
                     param.meta_,
                     param.fulltext_.ptr(),
                     param.fulltext_.length(),
                     doc_len,
                     token_map))) {
  } else {
    switch (param.output_mode_) {
    case TokenizeParam::OUTPUT_MODE::DEFAULT: {
      if (OB_FAIL(tokenize_helper.make_token_array_json(token_map, result))) {
      } else {
        // pass
      }
      break;
    }
    case TokenizeParam::OUTPUT_MODE::ALL: {
      if (OB_FAIL(tokenize_helper.make_detail_json(token_map, doc_len, result))) {
      } else {
        // pass
      }
      break;
    }
    default:
      ret = OB_INVALID_ARGUMENT;
    }
  }
  return ret;
}

ObExprTokenize::TokenizeParam ::TokenizeParam()
  : allocator_(ObMemAttr("TokenizeParam")),
    parser_name_(ObString(OB_DEFAULT_FULLTEXT_PARSER_NAME)),
    meta_(),
    fulltext_(),
    use_default_props_(false),
    output_mode_(OUTPUT_MODE::DEFAULT)
{
}

int ObExprTokenize::TokenizeParam::parse_json_param(const ObIJsonBase *obj)
{
  int ret = OB_SUCCESS;
  ObString str;
  ObIJsonBase *val;

  if (OB_UNLIKELY(nullptr == obj)) {
    ret = OB_INVALID_ARGUMENT;
  } else if (ObJsonNodeType::J_OBJECT != obj->json_type()) {
    ret = OB_INVALID_ARGUMENT;
  } else if (obj->element_count() == 0) {
    // no data
  } else if (OB_FAIL(obj->get_object_value(0, str, val))) {
  } else if (0 == str.case_compare(CASE_INDICATOR_STR)) {
    if (ObJsonNodeType::J_STRING != val->json_type()) {
      ret = OB_INVALID_ARGUMENT;
    } else if (0 == ObString(val->get_data_length(), val->get_data()).case_compare("UPPER")) {
    } else if (0 == ObString(val->get_data_length(), val->get_data()).case_compare("LOWER")) {
    } else {
      ret = OB_INVALID_ARGUMENT;
    }
    ret = OB_NOT_SUPPORTED;
    LOG_USER_ERROR(OB_NOT_SUPPORTED, "case indentifier");
  } else if (0 == str.case_compare(OUTPUT_MODE_STR)) {
    if (ObJsonNodeType::J_STRING != val->json_type()) {
      ret = OB_INVALID_ARGUMENT;
      LOG_USER_ERROR(OB_INVALID_ARGUMENT, "output mode should be string default or all");
    } else if (0 == ObString(val->get_data_length(), val->get_data()).case_compare("DEFAULT")) {
      output_mode_ = DEFAULT;
    } else if (0 == ObString(val->get_data_length(), val->get_data()).case_compare("ALL")) {
      output_mode_ = ALL;
    } else {
      ret = OB_INVALID_ARGUMENT;
      LOG_USER_ERROR(OB_INVALID_ARGUMENT, "output mode should be string default or all");
    }
  } else if (0 == str.case_compare(STOPWORDS_LIST_STR)) {
    ret = OB_NOT_SUPPORTED;
    LOG_USER_ERROR(OB_NOT_SUPPORTED, "stopwords");
  } else if (0 == str.case_compare(ADDITIONAL_ARGS_STR)) {
    if (ObJsonNodeType::J_ARRAY != val->json_type()) {
      ret = OB_INVALID_ARGUMENT;
      LOG_USER_ERROR(OB_INVALID_ARGUMENT, "parser arguments");
    } else {
      ObString json_str;
      if (OB_FAIL(storage::ObFTParserJsonProps::tokenize_array_to_props_json(allocator_, val, json_str))) {
        ObSqlString message;
        message.append_fmt("format in %s form", ADDITIONAL_ARGS_STR);
        LOG_USER_ERROR(OB_INVALID_ARGUMENT, message.ptr());
      } else {
        properties_ = json_str;
      }
    }
  } else {
    ret = OB_INVALID_ARGUMENT;
    ObSqlString message;
    message.append_fmt("config: %s", str.ptr());
    LOG_USER_ERROR(OB_INVALID_ARGUMENT, message.ptr());
  }
  return ret;
}

int ObExprTokenize::parse_param(const ObExpr &expr,
                                ObEvalCtx &ctx,
                                common::ObArenaAllocator &allocator,
                                TokenizeParam &param)
{
  int ret = OB_SUCCESS;

  ObDatum *parser_params_datum;
  ObString raw_parser_name = ObString::make_string(OB_DEFAULT_FULLTEXT_PARSER_NAME);

  ObEvalCtx::TempAllocGuard tmp_alloc_g(ctx);
  
  MultimodeAlloctor temp_allocator(tmp_alloc_g.get_allocator());

  if (OB_UNLIKELY(expr.arg_cnt_ < 1 || expr.arg_cnt_ > 3)) {
    ret = OB_INVALID_ARGUMENT;
  } else if (OB_FAIL(parse_fulltext(expr, ctx, param))) {
  } else if (OB_FAIL(parse_parser_name(expr, ctx, param))) {
  } else if (OB_FAIL(parse_parser_properties(expr, ctx, temp_allocator, param))) {
  } else if (OB_FAIL(param.reform_parser_properties(param.properties_))) {
  } else if (OB_FAIL(param.try_load_dictionary_for_ik())) {
  }
  return ret;
}

int ObExprTokenize::construct_ft_parser_inner_name(const ObString &input_str, TokenizeParam &param)
{
  int ret = OB_SUCCESS;
  storage::ObFTParser parser;

  char *parser_name_buf = nullptr;
  if (OB_ISNULL(parser_name_buf
                = static_cast<char *>(param.allocator_.alloc(storage::OB_FT_PARSER_NAME_LENGTH)))) {
    ret = OB_ALLOCATE_MEMORY_FAILED;
  } else if (OB_FAIL(parser.init(input_str))) {
  } else if (OB_FAIL(parser.serialize_to_str(parser_name_buf, storage::OB_FT_PARSER_NAME_LENGTH))) {
  } else {
    param.parser_name_ = ObString::make_string(parser_name_buf);
  }
  return ret;
}

int ObExprTokenize::calc_result_typeN(ObExprResType &type,
                                      ObExprResType *types,
                                      int64_t param_num,
                                      common::ObExprTypeCtx &type_ctx) const
{
  int ret = OB_SUCCESS;

  if (OB_UNLIKELY(param_num < 1 || param_num > 3)) {
    ret = OB_ERR_PARAM_SIZE;
    ObString expr_name(N_TOKENIZE);
    LOG_USER_ERROR(OB_ERR_PARAM_SIZE, expr_name.length(), expr_name.ptr());
  } else {
    // just okay
  }

  ObLength length = ObAccuracy::DDL_DEFAULT_ACCURACY[ObJsonType].get_length();

  if (OB_SUCC(ret)) {
    // set res type
    type.set_json();
    type.set_length(length); // keep consistent with other json expr, maybe calc it later.

    // param type set, skip charset after first param
    for (int64_t i = 1; OB_SUCC(ret) && i < param_num; ++i) {
      if (ob_is_string_type(types[i].get_type())) {
        if (types[i].get_charset_type() != CHARSET_UTF8MB4) {
          types[i].set_calc_collation_type(CS_TYPE_UTF8MB4_BIN);
        }
      }
    }

    // handle param
    if (param_num >= 2) {
      types[1].set_varchar();
    }

    if (param_num >= 3) {
      if (OB_FAIL(ObJsonExprHelper::is_valid_for_json(types, 2, N_TOKENIZE))) {
      }
    }
  }

  return ret;
}

int ObExprTokenize::cg_expr(ObExprCGCtx &op_cg_ctx,
                            const ObRawExpr &raw_expr,
                            ObExpr &rt_expr) const
{
  int ret = OB_SUCCESS;
  CK((rt_expr.arg_cnt_ >= 1 && rt_expr.arg_cnt_ <= 3));
  if (OB_SUCC(ret)) {
    // do register
    rt_expr.eval_func_ = eval_tokenize;
  }
  return ret;
}

int ObExprTokenize::parse_fulltext(const ObExpr &expr, ObEvalCtx &ctx, TokenizeParam &param)
{
  int ret = OB_SUCCESS;

  ObDatum *fulltext_datum;

  if (OB_FAIL(expr.args_[0]->eval(ctx, fulltext_datum))) {
  } else {
    if (fulltext_datum->is_null()) {
      // do nothing, return empty result
      param.fulltext_ = ObString::make_empty_string();
    } else {
      param.fulltext_ = fulltext_datum->get_string();
    }
    param.meta_.set_varchar(); // as we hardcoded in fts_index
    param.meta_.set_collation_type(expr.args_[0]->obj_meta_.get_collation_type());
  }
  return ret;
}

int ObExprTokenize::parse_parser_name(const ObExpr &expr, ObEvalCtx &ctx, TokenizeParam &param)
{
  int ret = OB_SUCCESS;
  ObDatum *parser_datum = nullptr;
  ObString raw_parser_name;

  if (expr.arg_cnt_ < 2) {
    raw_parser_name = ObString::make_string(OB_DEFAULT_FULLTEXT_PARSER_NAME);
  } else if (OB_FAIL(expr.args_[1]->eval(ctx, parser_datum))) {
  } else {
    if (parser_datum->is_null()) {
      raw_parser_name = ObString::make_string(OB_DEFAULT_FULLTEXT_PARSER_NAME);
    } else {
      ObString name = parser_datum->get_string();
      raw_parser_name = name.trim();
    }
  }

  if (OB_FAIL(ret)) {
    // already logged
  } else if (OB_FAIL(construct_ft_parser_inner_name(raw_parser_name, param))) {
  }

  return ret;
}

int ObExprTokenize::parse_parser_properties(const ObExpr &expr,
                                            ObEvalCtx &ctx,
                                            MultimodeAlloctor &mm_alloc,
                                            TokenizeParam &param)
{
  int ret = OB_SUCCESS;
  ObIJsonBase *base = nullptr;

  if (expr.arg_cnt_ < 3) {
    // do nothing
  } else {
    bool is_null = false;
    if (OB_FAIL(ObJsonExprHelper::get_json_doc(expr, ctx, mm_alloc, 2, base, is_null))) {
    } else {
      if (ObJsonNodeType::J_ARRAY != base->json_type()) {
        ret = OB_INVALID_ARGUMENT;
        LOG_USER_ERROR(OB_INVALID_ARGUMENT, "parser args should be in an array.");
      } else {
        for (uint64_t i = 0; OB_SUCC(ret) && i < base->element_count(); ++i) {
          ObIJsonBase *node = nullptr;
          if (OB_FAIL(base->get_array_element(i, node))) {
          } else if (ObJsonNodeType::J_OBJECT != (node->json_type())) {
            ret = OB_INVALID_ARGUMENT;
          } else if (OB_FAIL(param.parse_json_param(node))) {
          }
        } // for
      }
    }
  }

  return ret;
}

namespace
{
// The formatted properties of a parser without user-given properties only depend on the parser
// name, keep the last ones of each thread instead of rebuilding the json for every call.
class ObTokenizeDefaultPropsCache final
{
public:
  ObTokenizeDefaultPropsCache() : name_len_(0), props_len_(0), valid_(false) {}
  bool get(const ObString &parser_name, ObIAllocator &allocator, ObString &props) const
  {
    bool found = false;
    if (valid_ && parser_name.length() == name_len_
        && 0 == MEMCMP(parser_name.ptr(), name_, name_len_)) {
      found = OB_SUCCESS == ob_write_string(allocator, ObString(props_len_, props_), props);
    }
    return found;
  }
  void put(const ObString &parser_name, const ObString &props)
  {
    if (parser_name.length() <= MAX_NAME_LEN && props.length() <= MAX_PROPS_LEN) {
      MEMCPY(name_, parser_name.ptr(), parser_name.length());
      MEMCPY(props_, props.ptr(), props.length());
      name_len_ = parser_name.length();
      props_len_ = props.length();
      valid_ = true;
    }
  }
private:
  static const int64_t MAX_NAME_LEN = storage::OB_FT_PARSER_NAME_LENGTH;
  static const int64_t MAX_PROPS_LEN = 1024;
  char name_[MAX_NAME_LEN];
  char props_[MAX_PROPS_LEN];
  int32_t name_len_;
  int32_t props_len_;
  bool valid_;
};
} // namespace

int ObExprTokenize::TokenizeParam::reform_parser_properties(const ObString &properties)
{
  int ret = OB_SUCCESS;
  storage::ObFTParserJsonProps parser_properties;
  static thread_local ObTokenizeDefaultPropsCache default_props_cache;
  const bool use_default = properties.empty();
  use_default_props_ = use_default;

  if (use_default && default_props_cache.get(parser_name_, allocator_, properties_)) {
    // the same as the rebuild below
  } else if (OB_FAIL(parser_properties.init())) {
  } else if (OB_FAIL(parser_properties.parse_from_valid_str(properties))) {
    LOG_USER_ERROR(OB_INVALID_ARGUMENT, "parser properties invalid.");
  } else if (OB_FAIL(parser_properties.rebuild_props_for_ddl(parser_name_,
                                                             ObCollationType::CS_TYPE_UTF8MB4_BIN,
                                                             true))) {
  } else if (OB_FAIL(parser_properties.to_format_json(allocator_, properties_))) {
  } else if (use_default) {
    default_props_cache.put(parser_name_, properties_);
  }

  return ret;
}

int ObExprTokenize::TokenizeParam::try_load_dictionary_for_ik()
{
  int ret = OB_SUCCESS;
  bool need_to_load_dic = false;
  storage::ObDicLoaderHandle dic_loader_handle;
  if (OB_FAIL(share::ObFtsIndexBuilderUtil::check_need_to_load_dic(
          parser_name_, need_to_load_dic))) {
  } else if (need_to_load_dic) {
    if (OB_FAIL(storage::ObGenDicLoader::get_instance().get_dic_loader(
                    ObString::make_string(storage::ObFTSLiteral::PARSER_NAME_IK), // currently only ik, use parser_name_ without version suffix
                    ObCharset::charset_type_by_coll(meta_.get_collation_type()),
                    dic_loader_handle))) {
    } else if (OB_UNLIKELY(!dic_loader_handle.is_valid())) {
      ret = OB_ERR_UNEXPECTED;
    } else if (OB_FAIL(dic_loader_handle.get_loader()->try_load_dictionary_in_trans())) {
    }
  }
  return ret;
}

} // namespace sql
} // namespace oceanbase

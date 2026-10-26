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

#define USING_LOG_PREFIX SQL_ENG
#include "ob_expr_ai_embed.h"
#include "query/ai/ob_ai_endpoint_resolver.h"
#include "share/rc/ob_server_runtime.h"

using namespace oceanbase::common;
using namespace oceanbase::sql;

namespace oceanbase 
{
namespace sql 
{
namespace
{
// One embedding HTTP request carries at most one default engine vectorized batch of
// SQL rows (the engine rowset batch size is 256). The shard loop is kept as a defensive
// bound for a hypothetical larger engine batch; it is unrelated to provider limits.
constexpr int64_t EMBED_REQUEST_MAX_INPUTS = 256;
// Generous request envelope bound: input bytes plus a small per-input JSON overhead.
// Only pathological inputs hit this; normal rows are far below it.
constexpr int64_t EMBED_REQUEST_MAX_BYTES = 16 * 1024 * 1024;
constexpr int64_t EMBED_INPUT_OVERHEAD_BYTES = 64;

// One active, non-NULL row of the current batch.
struct EmbedSlotInfo
{
  int64_t slot_;      // index in the SQL batch
  ObString content_;  // materialized content, allocated in the batch temporary allocator
  int64_t group_idx_; // index into the group array
};

// Rows sharing (model id, explicit dimension presence and value) can share one request.
struct EmbedGroupInfo
{
  ObString model_;      // materialized model id, allocated in the batch temporary allocator
  bool has_dimension_;  // whether the SQL call passed an explicit dimension
  int64_t dimension_;   // effective explicit dimension, 0 when not passed
  int64_t first_slot_;  // first index into the slot order array
  int64_t slot_count_;  // number of rows in this group
  int64_t cursor_;      // scratch cursor used while regrouping slots
};

// A validated response vector, staged until every request of the batch succeeded.
struct EmbedStagedValue
{
  int64_t slot_;
  ObString value_; // JSON array text, lives in the batch temporary allocator
};

// Materialize the real text of a model/content datum. The content argument may be a
// LOB, in which case the datum is a locator that must not be read as plain text.
int read_embed_string(ObEvalCtx &ctx,
                      ObIAllocator &allocator,
                      const ObExpr &arg_expr,
                      const ObDatum &datum,
                      ObString &str)
{
  return ObTextStringHelper::read_real_string_data(ctx.exec_ctx_,
                                                   allocator,
                                                   datum,
                                                   arg_expr.datum_meta_,
                                                   arg_expr.obj_meta_.has_lob_header(),
                                                   str);
}

// Read and validate an explicit dimension. NULL is not a legal dimension, and a value
// that was saturated/narrowed from an out-of-range unsigned input must not be used.
int read_embed_dimension(const ObDatum &datum, int64_t &dimension)
{
  int ret = OB_SUCCESS;
  dimension = 0;
  if (datum.is_null()) {
    ret = OB_INVALID_ARGUMENT;
    LOG_USER_ERROR(OB_INVALID_ARGUMENT,
                   "ai_embed, dimension parameter must be a positive integer, not null");
  } else {
    dimension = datum.get_int();
    if (dimension <= 0 || dimension > INT32_MAX) {
      ret = OB_INVALID_ARGUMENT;
      LOG_USER_ERROR(OB_INVALID_ARGUMENT,
                     "ai_embed, dimension parameter must be a positive integer");
    }
  }
  return ret;
}

// Build the request config. The config only carries "dimensions" when the SQL call
// passed an explicit dimension, so the provider default is used otherwise.
int build_embed_config(ObIAllocator &allocator, const int64_t dimension, ObJsonObject *&config)
{
  int ret = OB_SUCCESS;
  ObJsonInt *dim_json = nullptr;
  config = nullptr;
  if (dimension <= 0) {
    ret = OB_INVALID_ARGUMENT;
  } else if (OB_FAIL(ObAIFuncJsonUtils::get_json_object(allocator, config))) {
  } else if (OB_FAIL(ObAIFuncJsonUtils::get_json_int(allocator, dimension, dim_json))) {
  } else if (OB_FAIL(config->add("dimensions", dim_json))) {
  }
  return ret;
}

// Walk the current batch, skipping rows already evaluated or filtered out by the
// engine. Rows with a NULL model/content are staged as SQL NULL and never grouped,
// which also means no endpoint is resolved and no request is sent for them.
int collect_embed_slots(const ObExpr &model_expr,
                        const ObExpr &content_expr,
                        ObEvalCtx &ctx,
                        ObIAllocator &allocator,
                        const ObDatumVector &models,
                        const ObDatumVector &contents,
                        const ObDatumVector *dims,
                        const ObBitVector &work_skip,
                        const int64_t size,
                        ObArray<int64_t> &active_slots,
                        ObArray<int64_t> &null_slots,
                        ObArray<EmbedSlotInfo> &slots,
                        ObArray<EmbedGroupInfo> &groups)
{
  int ret = OB_SUCCESS;
  const bool with_dimension = OB_NOT_NULL(dims);
  for (int64_t i = 0; OB_SUCC(ret) && i < size; ++i) {
    if (work_skip.at(i)) {
      continue;
    }
    const ObDatum *model_datum = models.at(i);
    const ObDatum *content_datum = contents.at(i);
    if (OB_ISNULL(model_datum) || OB_ISNULL(content_datum)) {
      ret = OB_ERR_UNEXPECTED;
      LOG_WARN("unexpected null parameter datum", K(ret), K(i));
    } else if (OB_FAIL(active_slots.push_back(i))) {
    } else if (model_datum->is_null() || content_datum->is_null()) {
      // NULL model/content propagates SQL NULL and wins over a NULL dimension.
      if (OB_FAIL(null_slots.push_back(i))) {
        LOG_WARN("failed to stage null slot", K(ret), K(i));
      }
    } else {
      int64_t dimension = 0;
      ObString model_str;
      ObString content_str;
      if (with_dimension && OB_FAIL(read_embed_dimension(*dims->at(i), dimension))) {
      } else if (OB_FAIL(read_embed_string(ctx, allocator,
                                           model_expr, *model_datum, model_str))) {
      } else if (OB_FAIL(read_embed_string(ctx, allocator,
                                           content_expr, *content_datum, content_str))) {
      } else if (model_str.empty() || content_str.empty()) {
        ret = OB_INVALID_ARGUMENT;
        LOG_USER_ERROR(OB_INVALID_ARGUMENT, "ai_embed, model id or input is empty");
      } else {
        int64_t group_idx = -1;
        for (int64_t g = 0; OB_SUCC(ret) && g < groups.count(); ++g) {
          const EmbedGroupInfo &group = groups.at(g);
          if (group.has_dimension_ == with_dimension
              && (!with_dimension || group.dimension_ == dimension)
              && 0 == group.model_.compare(model_str)) {
            group_idx = g;
            break;
          }
        }
        if (OB_FAIL(ret)) {
        } else if (group_idx < 0) {
          EmbedGroupInfo group;
          group.model_ = model_str;
          group.has_dimension_ = with_dimension;
          group.dimension_ = dimension;
          group.first_slot_ = 0;
          group.slot_count_ = 0;
          group.cursor_ = 0;
          if (OB_FAIL(groups.push_back(group))) {
            LOG_WARN("failed to add embed group", K(ret));
          } else {
            group_idx = groups.count() - 1;
          }
        }
        if (OB_SUCC(ret)) {
          EmbedSlotInfo slot_info;
          slot_info.slot_ = i;
          slot_info.content_ = content_str;
          slot_info.group_idx_ = group_idx;
          if (OB_FAIL(slots.push_back(slot_info))) {
            LOG_WARN("failed to add embed slot", K(ret), K(i));
          } else {
            groups.at(group_idx).slot_count_ += 1;
          }
        }
      }
    }
  }
  return ret;
}

// Regroup collected slots so that every group owns a contiguous range of
// slot_order, preserving the ascending SQL batch order inside each range.
int build_embed_slot_order(ObArray<EmbedSlotInfo> &slots,
                           ObArray<EmbedGroupInfo> &groups,
                           ObArray<int64_t> &slot_order)
{
  int ret = OB_SUCCESS;
  int64_t offset = 0;
  for (int64_t g = 0; OB_SUCC(ret) && g < groups.count(); ++g) {
    EmbedGroupInfo &group = groups.at(g);
    group.first_slot_ = offset;
    group.cursor_ = offset;
    offset += group.slot_count_;
  }
  if (OB_FAIL(ret)) {
  } else if (OB_FAIL(slot_order.prepare_allocate(slots.count()))) {
    LOG_WARN("failed to prepare slot order", K(ret), K(slots.count()));
  } else {
    for (int64_t i = 0; OB_SUCC(ret) && i < slots.count(); ++i) {
      const int64_t group_idx = slots.at(i).group_idx_;
      if (OB_UNLIKELY(group_idx < 0 || group_idx >= groups.count())) {
        ret = OB_ERR_UNEXPECTED;
        LOG_WARN("unexpected embed group index", K(ret), K(group_idx));
      } else {
        slot_order.at(groups.at(group_idx).cursor_++) = i;
      }
    }
  }
  return ret;
}

// Send one bounded shard as a single multi-input HTTP request, validate the response
// cardinality, and stage every returned vector. The shared helper already validated the
// vector count/dimension/elements and restored provider order.
int send_embed_shard(ObAIFuncModel &model,
                     ObJsonObject *config,
                     ObArray<ObString> &inputs,
                     ObArray<int64_t> &input_slots,
                     ObArray<EmbedStagedValue> &staged_values)
{
  int ret = OB_SUCCESS;
  ObArray<ObString> outputs;
  if (OB_UNLIKELY(inputs.count() <= 0 || inputs.count() != input_slots.count())) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("invalid embed shard", K(ret), K(inputs.count()), K(input_slots.count()));
  } else if (OB_FAIL(model.call_dense_embedding_vector_v2(inputs, config, outputs))) {
  } else if (OB_UNLIKELY(outputs.count() != inputs.count())) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("unexpected embedding vector count", K(ret),
             K(inputs.count()), K(outputs.count()));
  } else {
    for (int64_t k = 0; OB_SUCC(ret) && k < inputs.count(); ++k) {
      EmbedStagedValue staged;
      staged.slot_ = input_slots.at(k);
      staged.value_ = outputs.at(k);
      if (OB_FAIL(staged_values.push_back(staged))) {
        LOG_WARN("failed to stage embedding vector", K(ret));
      }
    }
  }
  return ret;
}

// Send the rows of one group, sharded into bounded multi-input requests. All response
// vectors are validated before they are staged; nothing is written to the result
// datums here.
int stage_embed_group(ObIAllocator &allocator,
                      const ObArray<EmbedGroupInfo> &groups,
                      const ObArray<EmbedSlotInfo> &slots,
                      const ObArray<int64_t> &slot_order,
                      const int64_t group_idx,
                      query::ObIAiEndpointResolver *endpoint_resolver,
                      ObArray<EmbedStagedValue> &staged_values)
{
  int ret = OB_SUCCESS;
  if (OB_UNLIKELY(group_idx < 0 || group_idx >= groups.count())
      || OB_ISNULL(endpoint_resolver)) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("invalid embed group state", K(ret), K(group_idx), KP(endpoint_resolver));
  } else {
    const EmbedGroupInfo &group = groups.at(group_idx);
    ObAIFuncExprInfo *info = nullptr;
    share::ObAiModelEndpointInfo resolved_endpoint;
    ObJsonObject *config = nullptr;
    ObArray<ObString> inputs;
    ObArray<int64_t> input_slots;
    if (OB_FAIL(ObAIFuncUtils::get_ai_func_info(allocator, group.model_, info))) {
    } else if (OB_ISNULL(info)) {
      ret = OB_ERR_UNEXPECTED;
      LOG_WARN("unexpected null ai func info", K(ret));
    } else if (OB_FAIL(endpoint_resolver->resolve_by_model_name(
                   group.model_, allocator, resolved_endpoint))) {
    } else if (group.has_dimension_
               && OB_FAIL(build_embed_config(allocator, group.dimension_, config))) {
    } else {
      // info/resolved_endpoint stay alive for every shard of this group: the model
      // wrapper only keeps references to them.
      ObAIFuncModel model(allocator, *info, resolved_endpoint);
      int64_t shard_bytes = 0;
      for (int64_t k = 0; OB_SUCC(ret) && k < group.slot_count_; ++k) {
        const EmbedSlotInfo &slot = slots.at(slot_order.at(group.first_slot_ + k));
        const int64_t input_bytes = slot.content_.length() + EMBED_INPUT_OVERHEAD_BYTES;
        if (OB_UNLIKELY(input_bytes > EMBED_REQUEST_MAX_BYTES)) {
          // A single oversized input is rejected deterministically before any request.
          ret = OB_INVALID_ARGUMENT;
          LOG_USER_ERROR(OB_INVALID_ARGUMENT,
                         "ai_embed, input is too large for one request");
        } else if (inputs.count() > 0
                   && (inputs.count() >= EMBED_REQUEST_MAX_INPUTS
                       || shard_bytes + input_bytes > EMBED_REQUEST_MAX_BYTES)) {
          // Start a new bounded shard: row bound or request-byte guard reached.
          if (OB_FAIL(send_embed_shard(model, config, inputs, input_slots,
                                       staged_values))) {
            LOG_WARN("failed to send embed shard", K(ret));
          } else {
            inputs.reuse();
            input_slots.reuse();
            shard_bytes = 0;
          }
        }
        if (OB_SUCC(ret)) {
          if (OB_FAIL(inputs.push_back(slot.content_))) {
            LOG_WARN("failed to add shard input", K(ret));
          } else if (OB_FAIL(input_slots.push_back(slot.slot_))) {
            LOG_WARN("failed to add shard slot mapping", K(ret));
          } else {
            shard_bytes += input_bytes;
          }
        }
      }
      if (OB_SUCC(ret) && inputs.count() > 0) {
        if (OB_FAIL(send_embed_shard(model, config, inputs, input_slots,
                                     staged_values))) {
          LOG_WARN("failed to send final embed shard", K(ret));
        }
      }
    }
  }
  return ret;
}

// Publish staged results into the batch result datums. Every string is copied into the
// expression result memory owned by the corresponding slot. Evaluated flags are only
// set after every copy succeeded.
int publish_embed_results(const ObExpr &expr,
                          ObEvalCtx &ctx,
                          const int64_t size,
                          const ObArray<int64_t> &active_slots,
                          const ObArray<int64_t> &null_slots,
                          const ObArray<EmbedStagedValue> &staged_values,
                          ObBitVector &eval_flags)
{
  int ret = OB_SUCCESS;
  ObDatum *out = expr.locate_batch_datums(ctx);
  if (OB_ISNULL(out)) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("unexpected null batch result datums", K(ret));
  } else {
    ObEvalCtx::BatchInfoScopeGuard batch_guard(ctx);
    batch_guard.set_batch_size(size);
    for (int64_t i = 0; OB_SUCC(ret) && i < null_slots.count(); ++i) {
      out[null_slots.at(i)].set_null();
    }
    for (int64_t i = 0; OB_SUCC(ret) && i < staged_values.count(); ++i) {
      const EmbedStagedValue &staged = staged_values.at(i);
      ObString value = staged.value_;
      if (OB_UNLIKELY(staged.slot_ < 0 || staged.slot_ >= size)) {
        ret = OB_ERR_UNEXPECTED;
        LOG_WARN("unexpected staged slot", K(ret), K(staged.slot_), K(size));
      } else {
        batch_guard.set_batch_idx(staged.slot_);
        if (OB_FAIL(ObAIFuncUtils::set_string_result(
                expr, ctx, out[staged.slot_], value))) {
          LOG_WARN("failed to set embedding result", K(ret), K(staged.slot_));
        }
      }
    }
    if (OB_SUCC(ret)) {
      for (int64_t i = 0; i < active_slots.count(); ++i) {
        eval_flags.set(active_slots.at(i));
      }
    }
  }
  return ret;
}
} // anonymous namespace

ObExprAIEmbed::ObExprAIEmbed(common::ObIAllocator &alloc)
    : ObFuncExprOperator(alloc, 
                        T_FUN_SYS_AI_EMBED, 
                        N_AI_EMBED, 
                        MORE_THAN_ZERO,
                        NOT_VALID_FOR_GENERATED_COL, 
                        NOT_ROW_DIMENSION) 
{
}

ObExprAIEmbed::~ObExprAIEmbed() 
{
}

int ObExprAIEmbed::calc_result_typeN(ObExprResType &type,
                                     ObExprResType *types_stack,
                                     int64_t param_num,
                                     common::ObExprTypeCtx &type_ctx) const 
{
  UNUSED(type_ctx);
  int ret = OB_SUCCESS;
  if (OB_UNLIKELY(param_num > 3 || param_num < 2)) {
    ObString func_name_(get_name());
    ret = OB_ERR_PARAM_SIZE;
    LOG_USER_ERROR(OB_ERR_PARAM_SIZE, func_name_.length(), func_name_.ptr());
  } else {
    types_stack[MODEL_IDX].set_calc_type(ObVarcharType);
    types_stack[MODEL_IDX].set_calc_collation_type(CS_TYPE_UTF8MB4_BIN);
    const ObObjType content_type = types_stack[CONTENT_IDX].get_type();
    if (ob_is_text_tc(content_type)
        && CS_TYPE_BINARY != types_stack[CONTENT_IDX].get_collation_type()) {
      // Keep the LOB type (TEXT/LONGTEXT/...) and only normalize the collation, so the
      // runtime materializes the real content instead of a narrowed VARCHAR.
      types_stack[CONTENT_IDX].set_calc_collation_type(CS_TYPE_UTF8MB4_BIN);
    } else {
      // Baseline compatibility: every other content type (NULL literal, varchar/char,
      // BINARY/BLOB, numeric, JSON, temporal, ...) is implicitly converted to VARCHAR,
      // exactly as the previous implementation always did. The runtime NULL check below
      // still short-circuits a NULL content before any materialization or request.
      types_stack[CONTENT_IDX].set_calc_type(ObVarcharType);
      types_stack[CONTENT_IDX].set_calc_collation_type(CS_TYPE_UTF8MB4_BIN);
    }
    if (OB_SUCC(ret) && param_num == 3) {
      const ObObjType dimension_type = types_stack[DIM_IDX].get_type();
      if (ObNullType == dimension_type) {
        // Accepted at deduction time so the runtime can enforce the NULL ordering:
        // NULL model/content wins over an explicit NULL dimension.
      } else if (ob_is_integer_type(dimension_type)) {
        types_stack[DIM_IDX].set_calc_type(ObIntType);
        types_stack[DIM_IDX].set_precision(10);
        types_stack[DIM_IDX].set_scale(0);
      } else {
        ret = OB_INVALID_ARGUMENT;
        LOG_USER_ERROR(OB_INVALID_ARGUMENT, "ai_embed, dimension parameter must be an integer, not a decimal or float");
      }
    }
    if (OB_SUCC(ret)) {
      type.set_varchar();
      type.set_collation_type(CS_TYPE_UTF8MB4_BIN);
      type.set_collation_level(CS_LEVEL_COERCIBLE);
    }
  }
  return ret;
}

int ObExprAIEmbed::eval_ai_embed(const ObExpr &expr, ObEvalCtx &ctx, ObDatum &res) 
{
  INIT_SUCC(ret);
  ObDatum *arg_model_id = nullptr;
  ObDatum *arg_content = nullptr;
  ObDatum *arg_dim = nullptr;
  if (expr.arg_cnt_ == 3 ? OB_FAIL(expr.eval_param_value(ctx, arg_model_id, arg_content, arg_dim))
                         : OB_FAIL(expr.eval_param_value(ctx, arg_model_id, arg_content))) {
  } else if (OB_ISNULL(arg_model_id) || OB_ISNULL(arg_content)) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("unexpected null parameter datum", K(ret));
  } else if (arg_model_id->is_null() || arg_content->is_null()) {
    // NULL model/content propagates SQL NULL. It takes precedence over the explicit
    // NULL dimension rule and performs neither model resolution nor any HTTP work.
    res.set_null();
  } else {
    const bool has_dimension = OB_NOT_NULL(arg_dim);
    int64_t dim = 0;
    // Validate the dimension before touching any allocator or the endpoint resolver, so
    // an invalid dimension can never send a request.
    if (has_dimension && OB_FAIL(read_embed_dimension(*arg_dim, dim))) {
      res.set_null();
    } else {
      ObEvalCtx::TempAllocGuard tmp_alloc_g(ctx);
      MultimodeAlloctor temp_allocator(tmp_alloc_g.get_allocator());
      lib::ObMallocHookAttrGuard malloc_guard(lib::ObMemAttr(N_AI_EMBED));
      ObAIFuncExprInfo *info = nullptr;
      share::ObAiModelEndpointInfo resolved_endpoint;
      query::ObIAiEndpointResolver *endpoint_resolver =
          ::oceanbase::share::server_service<::oceanbase::query::ObIAiEndpointResolver>();
      ObString model_id;
      ObString content;
      ObJsonObject *config = nullptr;
      if (OB_FAIL(read_embed_string(ctx, temp_allocator,
                                    *expr.args_[MODEL_IDX], *arg_model_id, model_id))) {
      } else if (OB_FAIL(read_embed_string(ctx, temp_allocator,
                                           *expr.args_[CONTENT_IDX], *arg_content, content))) {
      } else if (model_id.empty() || content.empty()) {
        ret = OB_INVALID_ARGUMENT;
        LOG_USER_ERROR(OB_INVALID_ARGUMENT, "ai_embed, model id or input is empty");
        res.set_null();
      } else if (has_dimension && OB_FAIL(build_embed_config(temp_allocator, dim, config))) {
      } else if (OB_FAIL(ObAIFuncUtils::get_ai_func_info(temp_allocator, model_id, info))) {
      } else if (OB_ISNULL(info) || OB_ISNULL(endpoint_resolver)) {
        ret = OB_ERR_UNEXPECTED;
        LOG_WARN("invalid ai function state", K(ret), KP(info), KP(endpoint_resolver));
      } else if (OB_FAIL(endpoint_resolver->resolve_by_model_name(
                     model_id, temp_allocator, resolved_endpoint))) {
      } else {
        ObAIFuncModel model(temp_allocator, *info, resolved_endpoint);
        ObString result;
        if (OB_FAIL(model.call_dense_embedding(content, config, result))) {
        } else if (OB_FAIL(ObAIFuncUtils::set_string_result(expr, ctx, res, result))) {
        }
      }
    }
  }
  return ret;
}

int ObExprAIEmbed::eval_ai_embed_batch(const ObExpr &expr, ObEvalCtx &ctx,
                                       const ObBitVector &skip, const int64_t size)
{
  int ret = OB_SUCCESS;
  if (OB_UNLIKELY(size <= 0)) {
    // nothing to evaluate
  } else {
    ObBitVector &eval_flags = expr.get_evaluated_flags(ctx);
    ObBitVector &work_skip = expr.get_pvt_skip(ctx);
    // Active rows = not skipped by the engine and not evaluated by a previous batch
    // call. Existing evaluated flags are never reset here.
    work_skip.bit_calculate(skip, eval_flags, size,
                            [](const uint64_t l, const uint64_t r) { return (l | r); });
    if (work_skip.is_all_true(size)) {
      // Return before evaluating children: no child expression is touched, which also
      // matters for side-effecting children such as network-backed AI functions.
    } else {
      // One temporary allocator for materialized arguments, request bodies and the
      // staged responses of every group/shard of this call.
      ObEvalCtx::TempAllocGuard tmp_alloc_g(ctx);
      MultimodeAlloctor temp_allocator(tmp_alloc_g.get_allocator());
      lib::ObMallocHookAttrGuard malloc_guard(lib::ObMemAttr(N_AI_EMBED));
      ObDatumVector models;
      ObDatumVector contents;
      ObDatumVector dims;
      if (expr.arg_cnt_ == 3) {
        ret = expr.eval_batch_param_value(ctx, work_skip, size, models, contents, dims);
      } else {
        ret = expr.eval_batch_param_value(ctx, work_skip, size, models, contents);
      }
      if (OB_FAIL(ret)) {
        LOG_WARN("failed to evaluate ai_embed arguments", K(ret));
      } else if (OB_ISNULL(models.datums_) || OB_ISNULL(contents.datums_)) {
        ret = OB_ERR_UNEXPECTED;
        LOG_WARN("unexpected null argument datums", K(ret));
      } else {
        query::ObIAiEndpointResolver *endpoint_resolver =
            ::oceanbase::share::server_service<::oceanbase::query::ObIAiEndpointResolver>();
        const ObDatumVector *dim_vector = (expr.arg_cnt_ == 3) ? &dims : nullptr;
        ObArray<int64_t> active_slots;
        ObArray<int64_t> null_slots;
        ObArray<EmbedSlotInfo> slots;
        ObArray<EmbedGroupInfo> groups;
        ObArray<int64_t> slot_order;
        ObArray<EmbedStagedValue> staged_values;
        if (OB_ISNULL(endpoint_resolver)) {
          ret = OB_ERR_UNEXPECTED;
          LOG_WARN("unexpected null endpoint resolver", K(ret));
        } else if (OB_FAIL(collect_embed_slots(*expr.args_[MODEL_IDX],
                                               *expr.args_[CONTENT_IDX],
                                               ctx, temp_allocator,
                                               models, contents, dim_vector,
                                               work_skip, size,
                                               active_slots, null_slots, slots, groups))) {
        } else if (OB_FAIL(build_embed_slot_order(slots, groups, slot_order))) {
        } else {
          for (int64_t g = 0; OB_SUCC(ret) && g < groups.count(); ++g) {
            if (OB_FAIL(stage_embed_group(temp_allocator, groups, slots, slot_order,
                                          g, endpoint_resolver, staged_values))) {
              LOG_WARN("failed to stage embedding group", K(ret), K(g));
            }
          }
        }
        // Every request of every group/shard has been sent and validated: publish now.
        // On any error above nothing was written and no evaluated flag was set, so the
        // engine clears the result datums of this call.
        if (OB_SUCC(ret)
            && OB_FAIL(publish_embed_results(expr, ctx, size, active_slots, null_slots,
                                             staged_values, eval_flags))) {
        }
        // Keep ObEvalInfo::notnull_ conservative: it is never raised here, because
        // earlier evaluated rows of this batch may still be NULL.
      }
    }
  }
  return ret;
}

int ObExprAIEmbed::cg_expr(ObExprCGCtx &expr_cg_ctx, 
                           const ObRawExpr &raw_expr,
                           ObExpr &rt_expr) const 
{
  UNUSED(expr_cg_ctx);
  UNUSED(raw_expr);
  int ret = OB_SUCCESS;
  // TODO: support schema version match in plan cache for ai func
  // const ObRawExpr *model_key = raw_expr.get_param_expr(0);
  // if (OB_NOT_NULL(model_key)
  //     && (model_key->is_static_scalar_const_expr() || model_key->is_const_expr())
  //     && model_key->get_expr_type() != T_OP_GET_USER_VAR &&
  //     OB_NOT_NULL(expr_cg_ctx.schema_guard_)) {
  //   ObIAllocator *allocator = expr_cg_ctx.allocator_;
  //   ObExecContext *exec_ctx = expr_cg_ctx.session_->get_cur_exec_ctx();
  //   ObObj const_data;
  //   bool got_data = false;
  //   ObAIFuncExprInfo *info = nullptr;
  //   if (OB_ISNULL(allocator)) {
  //     ret = OB_ERR_UNEXPECTED;
  //     LOG_WARN("allocator is null", K(ret));
  //   } else if (OB_FAIL(ObSQLUtils::calc_const_or_calculable_expr(exec_ctx,
  //                                                         model_key,
  //                                                         const_data,
  //                                                         got_data,
  //                                                         *allocator))) {
  //     LOG_WARN("failed to calc offset expr", K(ret));
  //   } else if (!got_data || const_data.is_null()) {
  //   } else if (OB_FAIL(ObAIFuncUtils::get_ai_func_info(*allocator, const_data.get_string(), *expr_cg_ctx.schema_guard_, info))) {
  //     LOG_WARN("failed to get ai func info", K(ret), K(const_data.get_string()));
  //   } else {
  //     rt_expr.extra_info_ = info;
  //   }
  // }

  if (OB_SUCC(ret)) {
    // The scalar callback is preserved; plans that are not vectorized (constant calls)
    // keep using it. The batch callback only serves the rows of the current engine
    // batch and never prefetches rows from the scan operator.
    rt_expr.eval_func_ = ObExprAIEmbed::eval_ai_embed;
    rt_expr.eval_batch_func_ = ObExprAIEmbed::eval_ai_embed_batch;
  }
  return ret;
}

} // namespace sql
} // namespace oceanbase

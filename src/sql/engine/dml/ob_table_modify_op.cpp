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

#include "ob_table_modify_op.h"
#include "share/ob_autoincrement_service.h"
#include "query/session/ob_inner_sql_connection_access.h"
#include "query/engine/ob_exec_context_access.h"
#include "share/schema/ob_schema_getter_guard.h"
#include "share/schema/ob_table_schema.h"
#include "lib/string/ob_sql_string.h"
#include "lib/time/ob_time_utility.h"
#include "share/schema/ob_schema_struct.h"
#include "sql/engine/dml/ob_ai_column_dml_helper.h"
#include "sql/session/ob_sql_session_info.h"
#include "sql/engine/ob_physical_plan.h"
#include "sql/engine/dml/ob_dml_service.h"

namespace oceanbase
{
using namespace common;
using namespace common::sqlclient;
using namespace storage;
using namespace share;
using namespace share::schema;
using namespace observer;
namespace sql
{
int ForeignKeyHandle::do_handle(ObTableModifyOp &op,
                                const ObDMLBaseCtDef &dml_ctdef,
                                ObDMLBaseRtDef &dml_rtdef)
{
  int ret = OB_SUCCESS;
  if (op.need_foreign_key_checks()) {
    const ObExprPtrIArray &old_row = dml_ctdef.old_row_;
    const ObExprPtrIArray &new_row = dml_ctdef.new_row_;
    const bool save_in_ignore_cascading = op.get_exec_ctx().get_das_ctx().in_ignore_cascading_;
    op.get_exec_ctx().get_das_ctx().is_fk_cascading_ = true;
    op.get_exec_ctx().get_das_ctx().in_ignore_cascading_ = dml_ctdef.das_base_ctdef_.is_ignore_;
    if (OB_FAIL(op.check_stack())) {
    }
    for (int i = 0; OB_SUCC(ret) && i < dml_ctdef.fk_args_.count(); i++) {
      const ObForeignKeyArg &fk_arg = dml_ctdef.fk_args_.at(i);
      ObForeignKeyChecker *fk_checker = dml_rtdef.fk_checker_array_.at(i);
      if (OB_SUCC(ret) && !new_row.empty()) {
        if (ACTION_CHECK_EXIST == fk_arg.ref_action_) {
          // insert or update.
          bool is_foreign_key_cascade = ObSQLUtils::is_fk_nested_sql(&op.get_exec_ctx());
          bool in_ignore_cascading = false;
          ObExecContext* parent_ctx = op.get_exec_ctx().get_parent_ctx();
          if (OB_NOT_NULL(parent_ctx)) {
            in_ignore_cascading = parent_ctx->get_das_ctx().in_ignore_cascading_;
          }

          if (is_foreign_key_cascade && !in_ignore_cascading) {
            // nested update can not check parent row.
          } else if (OB_FAIL(check_exist(op, fk_arg, new_row, fk_checker, false, fk_arg.use_das_scan_))) {
          }
        }
      }
      if (OB_SUCC(ret) && !old_row.empty()) {
        if (ACTION_RESTRICT == fk_arg.ref_action_ || ACTION_NO_ACTION == fk_arg.ref_action_) {
          // update or delete.
          bool has_changed = false;
          if (OB_FAIL(value_changed(op, fk_arg.columns_, old_row, new_row, has_changed))) {
          } else if (!has_changed) {
            // nothing.
          } else if (OB_FAIL(check_exist(op, fk_arg, old_row, fk_checker, true, fk_arg.use_das_scan_))) {
          }
        } else if (ACTION_CASCADE == fk_arg.ref_action_) {
          // update or delete.
          bool is_self_ref = false;
          if (OB_FAIL(is_self_ref_row(op.get_eval_ctx(), old_row, fk_arg, is_self_ref))) {
          } else if (new_row.empty() && is_self_ref && op.is_fk_nested_session()) {
            // delete self refercnced row should not cascade delete.
          } else if (OB_FAIL(check_exist_inner_sql(op, fk_arg, old_row, true, true))) {
          } else if (OB_FAIL(cascade(op, fk_arg, old_row, new_row))) {
          } else if (!new_row.empty() && is_self_ref) {
            // we got here only when:
            //  1. handling update operator and
            //  2. foreign key constraint is self reference
            // need to change %new_row and %old_row
            //   (see 
            // xxx_row_res_info helps to restore row. restore row before get_next_row()
            //op.fk_self_ref_row_res_infos_.reset();
            for (int64_t i = 0; OB_SUCC(ret) && i < fk_arg.columns_.count(); i++) {
              const int32_t val_idx = fk_arg.columns_.at(i).idx_;
              const int32_t name_idx = fk_arg.columns_.at(i).name_idx_;
              if (OB_SUCC(ret)) {
                const ObDatum &updated_value = new_row.at(val_idx)->
                                                    locate_expr_datum(op.get_eval_ctx());
                ObDatum &new_row_name_col = new_row.at(name_idx)->
                                                  locate_expr_datum(op.get_eval_ctx());
                ObDatum &old_row_name_col = old_row.at(name_idx)->
                                                  locate_expr_datum(op.get_eval_ctx());

                OX(new_row_name_col = updated_value);
                OX(old_row_name_col = updated_value);
              }
            }
          }
        } else if (ACTION_SET_NULL == fk_arg.ref_action_) {
          if (OB_FAIL(check_exist_inner_sql(op, fk_arg, old_row, true, true))) {
          } else if (OB_FAIL(set_null(op, fk_arg, old_row))) {
          }
        }
      } // if (old_row.is_valid())
    } // for
    //fk cascading end
    op.get_exec_ctx().get_das_ctx().is_fk_cascading_ = false;
    op.get_exec_ctx().get_das_ctx().in_ignore_cascading_ = save_in_ignore_cascading;
  } else {
  }
  return ret;
}

int ForeignKeyHandle::value_changed(ObTableModifyOp &op,
                                    const ObIArray<ObForeignKeyColumn> &columns,
                                    const ObExprPtrIArray &old_row,
                                    const ObExprPtrIArray &new_row,
                                    bool &has_changed)
{
  int ret = OB_SUCCESS;
  has_changed = false;
  if (!old_row.empty() && !new_row.empty()) {
    ObDatum *old_row_col = NULL;
    ObDatum *new_row_col = NULL;
    for (int64_t i = 0; OB_SUCC(ret) && !has_changed && i < columns.count(); ++i) {
      int64_t col_idx = columns.at(i).idx_;
      CK(col_idx < old_row.count());
      CK(col_idx < new_row.count());
      CK(OB_NOT_NULL(old_row.at(col_idx)));
      CK(OB_NOT_NULL(new_row.at(col_idx)));
      OZ(old_row.at(col_idx)->eval(op.get_eval_ctx(), old_row_col));
      OZ(new_row.at(col_idx)->eval(op.get_eval_ctx(), new_row_col));
      OX(has_changed = (false == ObDatum::binary_equal(*old_row_col, *new_row_col)));
    }
  } else {
    has_changed = true;
  }
  return ret;
}

int ForeignKeyHandle::check_exist(ObTableModifyOp &modify_op, const ObForeignKeyArg &fk_arg,
                         const ObExprPtrIArray &row, ObForeignKeyChecker *fk_checker, bool expect_zero, bool use_das_scan)
{
  int ret = OB_SUCCESS;
  DEBUG_SYNC(BEFORE_FOREIGN_KEY_CONSTRAINT_CHECK);
  // insertup and merge_into currently have a core problem when checking foreign keys through das_scan_task.
  // Because both insertup and merge_into have both INSERT and UPDATE semantics,
  // the data may come from the new_row of INSERT or the new_row of UPDATE during the operation.
  // Earlier versions did not consider this problem, so there is a possibility of core
  bool is_insertup = false;
  ObPhyOperatorType op_type = modify_op.get_spec().get_type();
  if (op_type == PHY_INSERT_ON_DUP) {
    is_insertup = true;
  }
  if (use_das_scan && !is_insertup) {
    ret = check_exist_scan_task(modify_op, fk_arg, row, fk_checker);
  } else {
    if (OB_FAIL(check_exist_inner_sql(modify_op, fk_arg, row, expect_zero, true))) {
    } else if (OB_FAIL(check_exist_inner_sql(modify_op, fk_arg, row, expect_zero, false))) {
    }
  }
  return ret;
}

int ForeignKeyHandle::check_exist_scan_task(ObTableModifyOp &modify_op, const ObForeignKeyArg &fk_arg,
                         const ObExprPtrIArray &row, ObForeignKeyChecker *fk_checker)
{
  int ret = OB_SUCCESS;
  bool has_result = false;
  if (OB_ISNULL(fk_checker)) {
    ret = OB_ERR_UNEXPECTED;
  } else if (!fk_arg.use_das_scan_) {
    ret = OB_ERR_UNEXPECTED;
  } else if (OB_FAIL(fk_checker->do_fk_check_single_row(fk_arg.columns_, row, has_result))) {
  } else {
    if (!has_result) {
      ret = OB_ERR_NO_REFERENCED_ROW;
    } else {
      ret = OB_SUCCESS;
    }
  }
  return ret;
}

int ForeignKeyHandle::check_exist_inner_sql(ObTableModifyOp &op,
                                            const ObForeignKeyArg &fk_arg,
                                            const ObExprPtrIArray &row,
                                            bool expect_zero,
                                            bool iter_uncommitted_row)
{
  int ret = OB_SUCCESS;
  const char *select_fmt = "select /*+ no_parallel */ 1 from `%.*s`.`%.*s` where %.*s for update";
  ObArenaAllocator alloc(ObModIds::OB_MODULE_PAGE_ALLOCATOR,
                          OB_MALLOC_NORMAL_BLOCK_SIZE);
  char *stmt_buf = nullptr;
  int64_t stmt_len = 0;
  char *where_buf = nullptr;
  int64_t where_len = 0;
  int64_t stmt_pos = 0;
  int64_t where_pos = 0;
  const ObString &database_name = fk_arg.database_name_;
  const ObString &table_name = fk_arg.table_name_;
  if (row.empty()) {
    ret = OB_INVALID_ARGUMENT;
  } else if (OB_FAIL(gen_where(op.get_eval_ctx(), where_buf, where_len, where_pos,
                               fk_arg.columns_, row, alloc, op.get_obj_print_params()))) {
    if (OB_LIKELY(OB_ERR_NULL_VALUE == ret)) {
      // skip check exist if any column in foreign key is NULL.
      ret = OB_SUCCESS;
      stmt_pos = 0;
    } else {
    }
  } else if (OB_FAIL(databuff_printf(stmt_buf, stmt_len, stmt_pos, alloc, select_fmt,
                                     database_name.length(), database_name.ptr(),
                                     table_name.length(), table_name.ptr(),
                                     static_cast<int>(where_pos), where_buf))) {
  } else {
    stmt_buf[stmt_pos++] = 0;
  }
  if (OB_SUCC(ret) && stmt_pos > 0) {
    if (iter_uncommitted_row) {
      op.get_exec_ctx().get_das_ctx().iter_uncommitted_row_ = true;
    }
    SMART_VAR(ObMySQLProxy::MySQLResult, res) {
      if (OB_FAIL(op.begin_nested_session(fk_arg.is_self_ref_))) {
      } else {
        // must call end_nested_session() if begin_nested_session() success.
        bool is_zero = false;
        if (OB_FAIL(op.execute_read(stmt_buf, res))) {
        } else {
          // must call res.get_result()->close() if execute_read() success.
          if (OB_ISNULL(res.get_result())) {
            ret = OB_ERR_UNEXPECTED;
          } else if (OB_FAIL(res.get_result()->next())) {
            if (OB_ITER_END == ret) {
              is_zero = true;
              ret = OB_SUCCESS;
            } else {
            }
          }
          if (OB_SUCC(ret)) {
            if (is_zero != expect_zero) {
              // If it is a self-referencing foreign key new row references new row
              bool is_self_ref = false;
              // The FOR UPDATE check query does not use aggregate functions, so when is_zero is false
              // judge whether only one row is affected by whether the second record can be obtained.
              bool is_affect_only_one = false;
              if (!is_zero && OB_FAIL(res.get_result()->next())) {
                if (OB_ITER_END == ret) {
                  is_affect_only_one = true;
                  ret = OB_SUCCESS;
                } else {
                }
              }
              /**
               *  expect_zero is false when fk_arg.ref_action_ is equal to
               *  ACTION_CHECK_EXIST, if the is_zero != expect_zero condition is
               *  true, then is_zero is true, need to exclude the case of self reference.
               *  other cases return OB_ERR_NO_REFERENCED_ROW.
               *
               *  expect_zero is true when fk_arg.ref_action_ is equal to
               *  ACTION_RESTRICT or ACTION_NO_ACTION, if is_zero != expect_zero condition
               *  is true, then is_zero is false, need to exclude the case of self reference and
               *  only affect one row. other cases return OB_ERR_ROW_IS_REFERENCED.
               */
              if (!iter_uncommitted_row) {
                if (OB_FAIL(is_self_ref_row(op.get_eval_ctx(), row, fk_arg, is_self_ref))) {
                } else if (is_zero && !is_self_ref) {
                  ret = OB_ERR_NO_REFERENCED_ROW;
                } else if (!is_zero) {
                  ret = OB_ERR_ROW_IS_REFERENCED;
                }
              }
            }
          }
          int close_ret = res.get_result()->close();
          if (OB_SUCCESS != close_ret) {
            LOG_WARN("failed to close", K(close_ret));
            if (OB_SUCCESS == ret) {
              ret = close_ret;
            }
          }
        }
        int end_ret = op.end_nested_session();
        if (OB_SUCCESS != end_ret) {
          LOG_WARN("failed to end nested session", K(end_ret));
          if (OB_SUCCESS == ret) {
            ret = end_ret;
          }
        }
      }
    }
  }
  op.get_exec_ctx().get_das_ctx().iter_uncommitted_row_ = false;

  return ret;
}

int ForeignKeyHandle::cascade(ObTableModifyOp &op,
                              const ObForeignKeyArg &fk_arg,
                              const ObExprPtrIArray &old_row,
                              const ObExprPtrIArray &new_row)
{
  int ret = OB_SUCCESS;
  ObArenaAllocator alloc(ObModIds::OB_MODULE_PAGE_ALLOCATOR,
                          OB_MALLOC_NORMAL_BLOCK_SIZE);
  char *stmt_buf = nullptr;
  int64_t stmt_len = 0;
  char *where_buf = nullptr;
  int64_t where_len = 0;
  int64_t stmt_pos = 0;
  int64_t where_pos = 0;
  const ObString &database_name = fk_arg.database_name_;
  const ObString &table_name = fk_arg.table_name_;
  if (OB_FAIL(op.get_exec_ctx().check_status())) {
  } else if (old_row.empty()) {
    ret = OB_INVALID_ARGUMENT;
  } else if (OB_FAIL(gen_where(op.get_eval_ctx(), where_buf, where_len, where_pos,
                               fk_arg.columns_, old_row, alloc, op.get_obj_print_params()))) {
    if (OB_LIKELY(OB_ERR_NULL_VALUE == ret)) {
      // skip cascade if any column in foreign key is NULL.
      ret = OB_SUCCESS;
      stmt_pos = 0;
    } else {
    }
  } else {
    if (!new_row.empty()) {
      // update.
      const char *update_fmt = "update `%.*s`.`%.*s` set %.*s where %.*s";
      char *set_buf = nullptr;
      int64_t set_len = 0;
      int64_t set_pos = 0;
      if (OB_FAIL(gen_set(op.get_eval_ctx(), set_buf, set_len, set_pos,
                          fk_arg.columns_, new_row, alloc, op.get_obj_print_params()))) {
      } else if (OB_FAIL(databuff_printf(stmt_buf, stmt_len, stmt_pos, alloc, update_fmt,
                                         database_name.length(), database_name.ptr(),
                                         table_name.length(), table_name.ptr(),
                                         static_cast<int>(set_pos), set_buf,
                                         static_cast<int>(where_pos), where_buf))) {
      } else {
        stmt_buf[stmt_pos++] = 0;
      }
    } else {
      // delete.
      const char *delete_fmt = "delete from `%.*s`.`%.*s` where %.*s";
      if (OB_FAIL(databuff_printf(stmt_buf, stmt_len, stmt_pos, alloc, delete_fmt,
                                  database_name.length(), database_name.ptr(),
                                  table_name.length(), table_name.ptr(),
                                  static_cast<int>(where_pos), where_buf))) {
      } else {
        stmt_buf[stmt_pos++] = 0;
      }
    }
  }
  if (OB_SUCC(ret) && stmt_pos > 0) {
    if (OB_FAIL(op.begin_nested_session(fk_arg.is_self_ref_))) {
    } else {
      if (OB_FAIL(op.execute_write(stmt_buf))) {
      }
      int end_ret = op.end_nested_session();
      if (OB_SUCCESS != end_ret) {
        LOG_WARN("failed to end nested session", K(end_ret));
        if (OB_SUCCESS == ret) {
          ret = end_ret;
        }
      }
    }
  }
  return ret;
}

int ForeignKeyHandle::set_null(ObTableModifyOp &op,
                              const ObForeignKeyArg &fk_arg,
                              const ObExprPtrIArray &old_row)
{
  int ret = OB_SUCCESS;
  
  ObArenaAllocator alloc(ObModIds::OB_MODULE_PAGE_ALLOCATOR,
                          OB_MALLOC_NORMAL_BLOCK_SIZE);
  char *stmt_buf = nullptr;
  int64_t stmt_len = 0;
  char *where_buf = nullptr;
  int64_t where_len = 0;
  int64_t stmt_pos = 0;
  int64_t where_pos = 0;
  const ObString &database_name = fk_arg.database_name_;
  const ObString &table_name = fk_arg.table_name_;
  if (old_row.empty()) {
    ret = OB_INVALID_ARGUMENT;
  } else if (OB_FAIL(gen_where(op.get_eval_ctx(), where_buf, where_len, where_pos,
                               fk_arg.columns_, old_row, alloc, op.get_obj_print_params()))) {
    if (OB_LIKELY(OB_ERR_NULL_VALUE == ret)) {
      // skip cascade if any column in foreign key is NULL.
      ret = OB_SUCCESS;
      stmt_pos = 0;
    } else {
    }
  } else {
    const char *update_fmt = "update `%.*s`.`%.*s` set %.*s where %.*s";
    char *set_buf = nullptr;
    int64_t set_len = 0;
    int64_t set_pos = 0;
    if (OB_FAIL(gen_column_null_value(op.get_eval_ctx(), set_buf, set_len, set_pos, fk_arg.columns_, alloc, op.get_obj_print_params()))) {
    } else if (OB_FAIL(databuff_printf(stmt_buf, stmt_len, stmt_pos, alloc, update_fmt,
                                      database_name.length(), database_name.ptr(),
                                        table_name.length(), table_name.ptr(),
                                        static_cast<int>(set_pos), set_buf,
                                        static_cast<int>(where_pos), where_buf))) {
    } else {
      stmt_buf[stmt_pos++] = 0;
    }
  }
  
  if (OB_SUCC(ret) && stmt_pos > 0) {
    if (OB_FAIL(op.begin_nested_session(fk_arg.is_self_ref_))) {
    } else {
      if (OB_FAIL(op.execute_write(stmt_buf))) {
      }
      int end_ret = op.end_nested_session();
      if (OB_SUCCESS != end_ret) {
        LOG_WARN("failed to end nested session", K(end_ret));
        if (OB_SUCCESS == ret) {
          ret = end_ret;
        }
      }
    }
  }

  return ret;
}

int ForeignKeyHandle::gen_set(ObEvalCtx &eval_ctx, char *&buf, int64_t &len, int64_t &pos,
                              const ObIArray<ObForeignKeyColumn> &columns,
                              const ObExprPtrIArray &row,
                              ObIAllocator &alloc,
                              const ObObjPrintParams &print_params)
{
  return gen_column_value(eval_ctx, buf, len, pos, columns, row, ", ", alloc, print_params, false);
}

int ForeignKeyHandle::gen_where(ObEvalCtx &eval_ctx, char *&buf, int64_t &len, int64_t &pos,
                                const ObIArray<ObForeignKeyColumn> &columns,
                                const ObExprPtrIArray &row,
                                ObIAllocator &alloc,
                                const ObObjPrintParams &print_params)
{
  return gen_column_value(eval_ctx, buf, len, pos, columns, row, " and ", alloc, print_params, true);
}

int ForeignKeyHandle::gen_column_value(ObEvalCtx &eval_ctx, char *&buf, int64_t &len, int64_t &pos,
                                       const ObIArray<ObForeignKeyColumn> &columns,
                                       const ObExprPtrIArray &row,
                                       const char *delimiter,
                                       ObIAllocator &alloc,
                                       const ObObjPrintParams &print_params,
                                       bool forbid_null)
{
  const char *column_fmt = "`%.*s` = ";
  int ret = OB_SUCCESS;
  ObDatum *col_datum = NULL;
  if (OB_ISNULL(delimiter) || OB_ISNULL(print_params.tz_info_)) {
    ret = OB_INVALID_ARGUMENT;
  } else if (columns.count() <= 0) {
    ret= OB_ERR_UNEXPECTED;
    LOG_ERROR("columns count of fk is zero or less than zero", K(ret), K(columns.count()), K(columns));
  }
  for (int64_t i = 0; OB_SUCC(ret) && i < columns.count(); i++) {
    OZ(row.at(columns.at(i).idx_)->eval(eval_ctx, col_datum));
    if (OB_SUCC(ret)) {
      const ObString &col_name = columns.at(i).name_;
      const ObObjMeta &col_obj_meta = row.at(columns.at(i).idx_)->obj_meta_;
      ObObj col_obj;
      if (forbid_null && col_datum->is_null()) {
        ret = OB_ERR_NULL_VALUE;
        // NO LOG.
      } else if (OB_FAIL(databuff_printf(buf, len, pos, alloc, column_fmt,
                                        col_name.length(), col_name.ptr()))) {
      } else if (OB_FAIL(col_datum->to_obj(col_obj, col_obj_meta))) {
      } else if (OB_FAIL(col_obj.print_sql_literal(buf, len, pos, alloc, print_params))) {
      } else if (OB_FAIL(databuff_printf(buf, len, pos, alloc, "%s", delimiter))) {
      }
    }
  }
  if (OB_SUCC(ret)) {
    pos -= STRLEN(delimiter);
    buf[pos++] = 0;
  }
  return ret;
}

int  ForeignKeyHandle::gen_column_null_value(ObEvalCtx &ctx, char *&buf, int64_t &len, int64_t &pos,
                              const common::ObIArray<ObForeignKeyColumn> &columns,
                              common::ObIAllocator &alloc,
                              const common::ObObjPrintParams &print_params)
{
  int ret = OB_SUCCESS;
  const char *column_fmt = "`%.*s` = ";
  const char *delimiter = ", ";
  if (OB_ISNULL(delimiter) || OB_ISNULL(print_params.tz_info_)) {
    ret = OB_INVALID_ARGUMENT;
  } else if (columns.count() <= 0) {
    ret= OB_ERR_UNEXPECTED;
    LOG_ERROR("columns count of fk is zero or less than zero", K(ret), K(columns.count()), K(columns));
  }
  ObObj col_obj;
  col_obj.set_null();
  for (int64_t i = 0; OB_SUCC(ret) && i < columns.count(); i++) {
    if (OB_SUCC(ret)) {
      const ObString &col_name = columns.at(i).name_;
      if (OB_FAIL(databuff_printf(buf, len, pos, alloc, column_fmt,
                                        col_name.length(), col_name.ptr()))) {
      } else if (OB_FAIL(col_obj.print_sql_literal(buf, len, pos, alloc, print_params))) {
      } else if (OB_FAIL(databuff_printf(buf, len, pos, alloc, "%s", delimiter))) {
      }
    }
  }
  if (OB_SUCC(ret)) {
    pos -= STRLEN(delimiter);
    buf[pos++] = 0;
  }
  return ret;
}

int ForeignKeyHandle::is_self_ref_row(ObEvalCtx &eval_ctx,
                                      const ObExprPtrIArray &row,
                                      const ObForeignKeyArg &fk_arg,
                                      bool &is_self_ref)
{
  int ret = OB_SUCCESS;
  const common::ObDatumAccessContext *access_ctx = nullptr;
  is_self_ref = fk_arg.is_self_ref_;
  ObDatum *name_col = NULL;
  ObDatum *val_col = NULL;
  if (OB_FAIL(eval_ctx.get_datum_access_ctx(access_ctx))) {
  }
  for (int64_t i = 0; OB_SUCC(ret) && is_self_ref && i < fk_arg.columns_.count(); i++) {
    const int32_t name_idx = fk_arg.columns_.at(i).name_idx_;
    const int32_t val_idx = fk_arg.columns_.at(i).idx_;
    ObExprCmpFuncType cmp_func = row.at(name_idx)->basic_funcs_->null_first_cmp_;
    // TODO qubin.qb: uncomment below block revert the defensive check
    //OZ((cmp_func = (row.at(name_idx)->basic_funcs_->null_first_cmp_))
    //   != row.at(val_idx)->basic_funcs_->null_first_cmp_);
    OZ(row.at(name_idx)->eval(eval_ctx, name_col));
    OZ(row.at(val_idx)->eval(eval_ctx, val_col));
    int cmp_ret = 0;
    if (OB_FAIL(cmp_func(*name_col, *val_col, cmp_ret, access_ctx))) {
    } else {
      is_self_ref = (0 == cmp_ret);
    }
  }
  return ret;
}

// make MY_SPEC macro available.
OB_INLINE static const ObTableModifySpec &get_my_spec(const ObTableModifyOp &op)
{
  return op.get_spec();
}

ObTableModifySpec::ObTableModifySpec(common::ObIAllocator &alloc,
                                     const ObPhyOperatorType type)
  : ObOpSpec(alloc, type),
    expr_frame_info_(NULL),
    ab_stmt_id_(nullptr),
    flags_(0),
    das_dop_(0)
{
}

OB_DEF_SERIALIZE(ObTableModifySpec)
{
  int ret = OB_SUCCESS;
  BASE_SER((ObTableModifySpec, ObOpSpec));
  OB_UNIS_ENCODE(flags_);
  OB_UNIS_ENCODE(ab_stmt_id_);
  OB_UNIS_ENCODE(das_dop_);
  return ret;
}

OB_DEF_DESERIALIZE(ObTableModifySpec)
{
  int ret = OB_SUCCESS;
  BASE_DESER((ObTableModifySpec, ObOpSpec));
  OB_UNIS_DECODE(flags_);
  OB_UNIS_DECODE(ab_stmt_id_);
  OB_UNIS_DECODE(das_dop_);
  return ret;
}

OB_DEF_SERIALIZE_SIZE(ObTableModifySpec)
{
  int64_t len = 0;
  BASE_ADD_LEN((ObTableModifySpec, ObOpSpec));
  OB_UNIS_ADD_LEN(flags_);
  OB_UNIS_ADD_LEN(ab_stmt_id_);
  OB_UNIS_ADD_LEN(das_dop_);
  return len;
}

OB_SERIALIZE_MEMBER(ObTableModifyOpInput);

ObTableModifyOp::ObTableModifyOp(ObExecContext &ctx,
                                 const ObOpSpec &spec,
                                 ObOpInput *input)
  : ObOperator(ctx, spec, input),
    sql_proxy_(NULL),
    inner_conn_guard_(),
    inner_conn_(NULL),
    saved_conn_(),
    need_foreign_key_check_(false),
    need_close_conn_(false),
    iter_end_(false),
    dml_rtctx_(eval_ctx_, ctx, *this),
    execute_single_row_(false),
    dml_modify_rows_(ctx.get_allocator()),
    last_store_row_(),
    ai_task_del_table_id_(OB_INVALID_ID),
    ai_task_ins_buf_started_(false),
    ai_column_cached_table_id_(OB_INVALID_ID),
    ai_column_cached_guard_(nullptr),
    ai_column_cached_table_schema_(nullptr),
    saved_session_(NULL)
{
  obj_print_params_ = CREATE_OBJ_PRINT_PARAM(ctx_.get_my_session());
  obj_print_params_.need_cast_expr_ = true;
  // bugfix:
  // in NO_BACKSLASH_ESCAPES, obj_print_sql<ObVarcharType> won't escape.
  // We use skip_escape_ to indicate this case. It will finally be passed to ObHexEscapeSqlStr.
  GET_SQL_MODE_BIT(IS_NO_BACKSLASH_ESCAPES, ctx_.get_my_session()->get_sql_mode(), obj_print_params_.skip_escape_);
}

int ObTableModifyOp::inner_open()
{
  int ret = OB_SUCCESS;
  ObSQLSessionInfo *my_session = GET_MY_SESSION(ctx_);
  if (OB_FAIL(init_foreign_key_operation())) {
  } else if (MY_SPEC.plan_->has_nested_sql() && OB_FAIL(open_inner_conn())) {
  } else if (OB_FAIL(calc_single_table_loc())) {
  } else if (OB_FAIL(check_need_exec_single_row())) {
  } else {
    init_das_dml_ctx();
  }
  return ret;
}

void ObTableModifyOp::clear_dml_evaluated_flag(ObExpr *clear_expr)
{
  if (clear_expr->is_batch_result()) {
    clear_expr->get_evaluated_flags(eval_ctx_).unset(eval_ctx_.get_batch_idx());
  } else {
    clear_expr->get_eval_info(eval_ctx_).clear_evaluated_flag();
  }
  if (0 < clear_expr->parent_cnt_) {
    clear_dml_evaluated_flag(clear_expr->parent_cnt_, clear_expr->parents_);
  }
}

void ObTableModifyOp::clear_dml_evaluated_flag(int64_t parent_cnt, ObExpr **parent_exprs)
{
  for (int64_t i = 0; i < parent_cnt; ++i) {
    clear_dml_evaluated_flag(parent_exprs[i]);
  }
}

void ObTableModifyOp::clear_dml_evaluated_flag()
{
  // Clear the parent expr because the assignment expr may be changed
  for (int64_t i = 0; i < trigger_clear_exprs_.count(); ++i) {
    ObExpr *expr = trigger_clear_exprs_.at(i);
    clear_dml_evaluated_flag(expr);
  }
}

ObDasParallelType ObTableModifyOp::check_das_parallel_type()
{
  ObDasParallelType type = DAS_SERIALIZATION;
  // Local DAS modification runs serially.
  return type;
}

OB_INLINE int ObTableModifyOp::init_das_dml_ctx()
{
  ObSQLSessionInfo *session = GET_MY_SESSION(ctx_);
  const char *label = nullptr;
  switch(MY_SPEC.type_) {
  case PHY_INSERT:
    label = "InsDASCtx";
    break;
  case PHY_UPDATE:
    label = "UpdDASCtx";
    break;
  case PHY_DELETE:
    label = "DelDASCtx";
    break;
  case PHY_LOCK:
    label = "LockDASCtx";
    break;
  default:
    label = "DmlDASCtx";
    break;
  }
  ObMemAttr memattr(label, ObCtxIds::EXECUTE_CTX_ID);
  dml_rtctx_.das_ref_.set_expr_frame_info(nullptr != MY_SPEC.expr_frame_info_
                                        ? MY_SPEC.expr_frame_info_
                                        : &MY_SPEC.plan_->get_expr_frame_info());
  dml_rtctx_.das_ref_.set_mem_attr(memattr);
  dml_rtctx_.das_ref_.get_das_parallel_ctx().set_das_parallel_type(check_das_parallel_type());
  dml_rtctx_.das_ref_.get_das_parallel_ctx().set_das_dop(ctx_.get_das_ctx().get_real_das_dop());
  if (check_das_parallel_type() != DAS_SERIALIZATION) {
    LOG_TRACE("this sql use das parallel submit", K(check_das_parallel_type()));
  }
  return OB_SUCCESS;
}

int ObTableModifyOp::replace_implict_cursor(int64_t affected_rows,
                                            int64_t found_rows,
                                            int64_t matched_rows,
                                            int64_t duplicated_rows)
{
  int ret = OB_SUCCESS;
  bool is_ins_val_opt = ctx_.get_sql_ctx()->is_do_insert_batch_opt();
  ObPhysicalPlanCtx *plan_ctx = GET_PHY_PLAN_CTX(ctx_);
  if (MY_SPEC.ab_stmt_id_ != nullptr && !is_ins_val_opt) {
    ObDatum *stmt_id_datum = nullptr;
    ObImplicitCursorInfo implicit_cursor;
    if (OB_FAIL(prepare_implict_cursor(affected_rows,
                                       found_rows,
                                       matched_rows,
                                       duplicated_rows,
                                       implicit_cursor))) {
    } else if (OB_FAIL(plan_ctx->replace_implicit_cursor_info(implicit_cursor))) {
    }
  }
  return ret;
}

int ObTableModifyOp::prepare_implict_cursor(int64_t affected_rows,
                                            int64_t found_rows,
                                            int64_t matched_rows,
                                            int64_t duplicated_rows,
                                            ObImplicitCursorInfo &implicit_cursor)
{
  int ret = OB_SUCCESS;
  ObDatum *stmt_id_datum = nullptr;
  if (OB_FAIL(MY_SPEC.ab_stmt_id_->eval(eval_ctx_, stmt_id_datum))) {
  } else {
    ObPhysicalPlanCtx *plan_ctx = GET_PHY_PLAN_CTX(ctx_);
    int64_t stmt_id = stmt_id_datum->get_int();
    implicit_cursor.stmt_id_ = stmt_id;
    implicit_cursor.found_rows_ += found_rows;
    implicit_cursor.matched_rows_ += matched_rows;
    implicit_cursor.affected_rows_ += affected_rows;
    implicit_cursor.duplicated_rows_ += duplicated_rows;
    implicit_cursor.last_insert_id_ = plan_ctx->get_autoinc_col_value();
  }
  return ret;
}

int ObTableModifyOp::merge_implict_cursor(int64_t affected_rows,
                                          int64_t found_rows,
                                          int64_t matched_rows,
                                          int64_t duplicated_rows)
{
  int ret = OB_SUCCESS;
  bool is_ins_val_opt = ctx_.get_sql_ctx()->is_do_insert_batch_opt();
  ObPhysicalPlanCtx *plan_ctx = GET_PHY_PLAN_CTX(ctx_);
  if (MY_SPEC.ab_stmt_id_ != nullptr && !is_ins_val_opt) {
    ObDatum *stmt_id_datum = nullptr;
    ObImplicitCursorInfo implicit_cursor;
    if (OB_FAIL(prepare_implict_cursor(affected_rows,
                                       found_rows,
                                       matched_rows,
                                       duplicated_rows,
                                       implicit_cursor))) {
    } else if (OB_FAIL(plan_ctx->merge_implicit_cursor_info(implicit_cursor))) {
    }
  }
  return ret;
}

int ObTableModifyOp::inner_switch_iterator()
{
  int ret = OB_SUCCESS;
  if (OB_FAIL(ObOperator::inner_switch_iterator())) {
  }

  return ret;
}

int ObTableModifyOp::inner_close()
{
  int ret = OB_SUCCESS;
  ObPhysicalPlanCtx *plan_ctx = ctx_.get_physical_plan_ctx();
  // release cache_handle for auto-increment
  share::ObAutoincrementService &auto_service = share::ObAutoincrementService::get_instance();
  ObIArray<share::AutoincParam> &autoinc_params = plan_ctx->get_autoinc_params();
  for (int64_t i = 0; i < autoinc_params.count(); ++i) {
    if (NULL != autoinc_params.at(i).cache_handle_) {
      auto_service.release_handle(autoinc_params.at(i).cache_handle_);
    }
  }
  close_inner_conn();
  if (dml_rtctx_.das_ref_.has_task()) {
    if (OB_FAIL(dml_rtctx_.das_ref_.close_all_task())) {
    } else {
      dml_rtctx_.das_ref_.reset();
    }
  }
  dml_modify_rows_.clear();
  return ret;
}

OB_INLINE int ObTableModifyOp::init_foreign_key_operation()
{
  int ret = OB_SUCCESS;
  ObPhysicalPlanCtx *phy_plan_ctx = GET_PHY_PLAN_CTX(ctx_);
  if (OB_ISNULL(phy_plan_ctx)) {
    ret = OB_ERR_UNEXPECTED;
  } else if (!phy_plan_ctx->need_foreign_key_checks()) {
    // set fk check even if ret != OB_SUCCESS. see ObTableModifyOp::inner_close()
    need_foreign_key_check_ = false;
  } else {
    need_foreign_key_check_ = MY_SPEC.need_foreign_key_check_;
  }
  return ret;
}

int ObTableModifyOp::inner_rescan()
{
  int ret = OB_SUCCESS;
  if (OB_FAIL(ObOperator::inner_rescan())) {
  } else {
    iter_end_ = false;
    if (dml_rtctx_.das_ref_.has_task()) {
      if (OB_FAIL(dml_rtctx_.das_ref_.close_all_task())) {
      } else {
        dml_rtctx_.reuse();
      }
    }
  }
  if (OB_SUCC(ret)) {
    dml_modify_rows_.clear();
    if (OB_FAIL(calc_single_table_loc())) {
    }
  }
  return ret;
}

int ObTableModifyOp::check_need_exec_single_row() {
  int ret = OB_SUCCESS;
  if (MY_SPEC.is_returning_ && (need_foreign_key_checks() || MY_SPEC.need_trigger_fire_)) {
    execute_single_row_ = true;
  }
  return ret;
}

int ObTableModifyOp::get_gi_task()
{
  int ret = OB_SUCCESS;
  ObGranuleTaskInfo gi_task_info;
  GIPrepareTaskMap *gi_prepare_map = nullptr;
  ObDASCtx &das_ctx = ctx_.get_das_ctx();
  ObTableID table_loc_id = OB_INVALID_ID;
  ObTableID ref_table_id = OB_INVALID_ID;
  ObTabletID tablet_id;
  if (OB_FAIL(MY_SPEC.get_single_table_loc_id(table_loc_id, ref_table_id))) {
  } else if (OB_FAIL(ctx_.get_gi_task_map(gi_prepare_map))) {
  } else if (OB_FAIL(gi_prepare_map->get_refactored(MY_SPEC.id_, gi_task_info))) {
    if (ret != OB_HASH_NOT_EXIST) {
    } else {
      LOG_DEBUG("no prepared task info, set table modify to end",
        K(MY_SPEC.get_id()), K(this), K(lbt()));
      // Current DML operator cannot obtain task from GI, indicating current DML operator iter end
      iter_end_ = true;
      ret = OB_SUCCESS;
    }
  } else if (OB_ISNULL(get_input()->table_loc_) &&
      OB_ISNULL(get_input()->table_loc_ = das_ctx.get_table_loc_by_id(table_loc_id, ref_table_id))) {
    ret = OB_ERR_UNEXPECTED;
  } else {
    get_input()->tablet_loc_ = gi_task_info.tablet_loc_;
    LOG_DEBUG("DML operator consume a task", K(ret),
              K(gi_task_info), KPC(get_input()), K(MY_SPEC.id_), K(get_input()));
  }
  return ret;
}

int ObTableModifyOp::calc_single_table_loc()
{
  int ret = OB_SUCCESS;
  if (!MY_SPEC.use_dist_das_) {
    ObTableID table_loc_id = OB_INVALID_ID;
    ObTableID ref_table_id = OB_INVALID_ID;
    ObDASCtx &das_ctx = ctx_.get_das_ctx();
    ObDASTableLoc *table_loc = nullptr;
    if (OB_UNLIKELY(MY_SPEC.gi_above_)) {
      if (OB_FAIL(get_gi_task())) {
      }
    } else if (OB_FAIL(MY_SPEC.get_single_table_loc_id(table_loc_id, ref_table_id))) {
    } else if (OB_ISNULL(table_loc = das_ctx.get_table_loc_by_id(table_loc_id, ref_table_id))) {
      ret = OB_ERR_UNEXPECTED;
    } else {
      get_input()->table_loc_ = table_loc;
      get_input()->tablet_loc_ = table_loc->get_first_tablet_loc();
    }
  }
  return ret;
}

int ObTableModifyOp::open_inner_conn()
{
  int ret = OB_SUCCESS;
  ObSQLSessionInfo *session = NULL;
  if (OB_ISNULL(sql_proxy_ = ctx_.get_sql_proxy())) {
    ret = OB_NOT_INIT;
  } else if (OB_ISNULL(session = ctx_.get_my_session())) {
    ret = OB_NOT_INIT;
  } else if (NULL != session->get_inner_conn()) {
    // do nothing.
  } else if (OB_FAIL(
                 query::ObInnerSQLConnectionAccess::
                     create_connection_with_external_session(
                         session, inner_conn_guard_))) {
  } else if (OB_ISNULL(inner_conn_guard_.get_ptr())) {
    ret = OB_ERR_UNEXPECTED;
  } else {
    /**
     * session is the only data struct which can pass through multi layer nested sql,
     * so we put inner conn in session to share it within multi layer nested sql.
     */
    session->set_inner_conn(inner_conn_guard_.get_ptr());
    need_close_conn_ = true;
  }
  if (OB_SUCC(ret)) {
    inner_conn_ = as_inner_sql_connection(session->get_inner_conn());
    if (OB_ISNULL(inner_conn_)) {
      ret = OB_ERR_UNEXPECTED;
    }
  }
  return ret;
}

int ObTableModifyOp::close_inner_conn()
{
  /**
   * we can call it even if open_inner_conn() failed, because only the one who call
   * open_inner_conn() succeed first will do close job by "if (need_close_conn_)".
   */
  int ret = OB_SUCCESS;
  if (need_close_conn_) {
    ObSQLSessionInfo *session = ctx_.get_my_session();
    if (OB_ISNULL(sql_proxy_) || OB_ISNULL(session)) {
      ret = OB_INVALID_ARGUMENT;
    } else {
      OX(session->set_inner_conn(NULL));
      OX(inner_conn_guard_.reset());
    }
    need_close_conn_ = false;
  }
  sql_proxy_ = NULL;
  inner_conn_guard_.reset();
  inner_conn_ = NULL;
  return ret;
}

int ObTableModifyOp::begin_nested_session(bool skip_cur_stmt_tables)
{
  int ret = OB_SUCCESS;
  if (OB_ISNULL(inner_conn_)) {
    ret = OB_NOT_INIT;
  } else if (OB_FAIL(inner_conn_->begin_nested_session(get_saved_session(), saved_conn_,
                                                       skip_cur_stmt_tables))) {
  }
  return ret;
}

int ObTableModifyOp::end_nested_session()
{
  int ret = OB_SUCCESS;
  if (OB_ISNULL(inner_conn_)) {
    ret = OB_NOT_INIT;
  } else if (OB_FAIL(inner_conn_->end_nested_session(get_saved_session(), saved_conn_))) {
  }
  return ret;
}
int ObTableModifyOp::execute_write(const char *sql)
{
  int ret = OB_SUCCESS;
  int64_t affected_rows = 0;
  if (OB_ISNULL(inner_conn_)) {
    ret = OB_NOT_INIT;
  } else if (OB_ISNULL(sql)) {
    ret = OB_ERR_UNEXPECTED;
  } else if (OB_FAIL(inner_conn_->execute_write(sql, affected_rows))) {
  }
  return ret;
}

int ObTableModifyOp::execute_read(const char *sql, ObMySQLProxy::MySQLResult &res)
{
  int ret = OB_SUCCESS;
  if (OB_ISNULL(inner_conn_) || OB_ISNULL(sql_proxy_)) {
    ret = OB_NOT_INIT;
  } else if (OB_ISNULL(sql)) {
    ret = OB_ERR_UNEXPECTED;
  } else if (OB_FAIL(inner_conn_->execute_read(sql, res))) {
  }
 return ret;
}

// ================== AI COLUMN DML linkage (task-9) ==================
// Task rows are buffered per statement and written/removed through the
// FK-cascade-style extern-session inner connection in ai_column_flush_tasks(),
// which is called from submit_all_dml_task() after the outer DAS tasks have
// been executed. Everything stays inside the user transaction, so ROLLBACK /
// statement abort removes both the hidden-column invalidation and the tasks.
namespace
{
const char * const AI_TASK_INSERT_SQL_PREFIX =
    "insert into oceanbase.__all_ai_column_task"
    "(table_id, column_id, rowkey_predicate, request_id, state, retry_count,"
    " eligible_ts, definition_version, database_name) values ";
// At most one in-flight task per (row, AI result column): a repeated row change must
// REPLACE the pending task instead of violating the task-table primary key. The upsert
// keeps the rowkey predicate as the PK and refreshes the request/id/state/version so the
// worker's stale-result guard drops any old attempt and the newest request wins.
const char * const AI_TASK_INSERT_SQL_SUFFIX =
    " on duplicate key update request_id = values(request_id), state = values(state),"
    " retry_count = values(retry_count), eligible_ts = values(eligible_ts),"
    " definition_version = values(definition_version),"
    " database_name = values(database_name), last_error = NULL,"
    " claim_token = 0, result_state = 0, result_value = NULL";
const char * const AI_TASK_DELETE_SQL_PREFIX =
    "delete from oceanbase.__all_ai_column_task where table_id = ";
} // namespace

int ObTableModifyOp::ai_column_find_column_idx(const UIntFixedArray &column_ids,
                                               const uint64_t column_id,
                                               int64_t &idx)
{
  int ret = OB_SUCCESS;
  idx = -1;
  for (int64_t i = 0; OB_SUCC(ret) && i < column_ids.count(); ++i) {
    if (column_ids.at(i) == column_id) {
      idx = i;
      break;
    }
  }
  if (OB_SUCC(ret) && OB_UNLIKELY(idx < 0)) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("ai column: find_column_idx failed", K(ret), K(column_id),
              K(column_ids.count()));
  }
  return ret;
}

int ObTableModifyOp::ai_column_get_table(const uint64_t ref_table_id,
                                         share::schema::ObSchemaGetterGuard *&schema_guard,
                                         const share::schema::ObTableSchema *&table_schema)
{
  int ret = OB_SUCCESS;
  schema_guard = nullptr;
  table_schema = nullptr;
  if (OB_NOT_NULL(ai_column_cached_table_schema_)
      && ai_column_cached_table_id_ == ref_table_id) {
    schema_guard = ai_column_cached_guard_;
    table_schema = ai_column_cached_table_schema_;
  } else if (OB_ISNULL(schema_guard = query::ObExecContextAccess::get_schema_guard(ctx_))) {
    // Nested/inner execution (e.g. the task-table INSERT executed from the flush
    // helper) may run without a usable schema guard. This is not an error for the
    // AI-column hook: there is simply nothing to invalidate/queue here.
    LOG_WARN("ai column: no schema guard, skip ai column hook", K(ref_table_id),
              K(ctx_.get_my_session()->is_inner()),
              K(ctx_.get_my_session()->is_user_session()));
  } else if (OB_FAIL(schema_guard->get_table_schema(ref_table_id, table_schema))) {
    LOG_WARN("ai column: get table schema failed, skip ai column hook", K(ret),
              K(ref_table_id));
    ret = OB_SUCCESS;
    table_schema = nullptr;
  } else if (OB_ISNULL(table_schema)) {
    LOG_WARN("ai column: null table schema, skip ai column hook", K(ref_table_id));
  } else {
    ai_column_cached_table_id_ = ref_table_id;
    ai_column_cached_guard_ = schema_guard;
    ai_column_cached_table_schema_ = table_schema;
  }
  return ret;
}

int ObTableModifyOp::ai_column_get_database_name(
    share::schema::ObSchemaGetterGuard &schema_guard,
    const share::schema::ObTableSchema &table_schema,
    common::ObSqlString &db_name)
{
  int ret = OB_SUCCESS;
  const share::schema::ObDatabaseSchema *db_schema = nullptr;
  if (OB_FAIL(schema_guard.get_database_schema(table_schema.get_database_id(), db_schema))) {
    LOG_WARN("ai column: get database schema failed", K(ret), K(table_schema.get_database_id()));
  } else if (OB_ISNULL(db_schema)) {
    ret = OB_ERR_UNEXPECTED;
  } else if (OB_FAIL(db_name.assign(db_schema->get_database_name_str()))) {
    LOG_WARN("ai column: assign db name failed", K(ret));
  }
  return ret;
}

int ObTableModifyOp::ai_column_write_datum_int(const UIntFixedArray &column_ids,
                                               const ExprFixedArray &row,
                                               const uint64_t column_id,
                                               const int64_t value)
{
  int ret = OB_SUCCESS;
  int64_t idx = -1;
  if (OB_FAIL(ai_column_find_column_idx(column_ids, column_id, idx))) {
  } else if (OB_UNLIKELY(idx >= row.count()) || OB_ISNULL(row.at(idx))) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("ai column: write_int bad row slot", K(ret), K(column_id), K(idx),
              K(row.count()));
  } else {
    ObEvalCtx &eval_ctx = get_eval_ctx();
    ObExpr *expr = row.at(idx);
    expr->locate_datum_for_write(eval_ctx).set_int(value);
    expr->set_evaluated_flag(eval_ctx);
  }
  return ret;
}

int ObTableModifyOp::ai_column_write_datum_uint(const UIntFixedArray &column_ids,
                                                const ExprFixedArray &row,
                                                const uint64_t column_id,
                                                const uint64_t value)
{
  int ret = OB_SUCCESS;
  int64_t idx = -1;
  if (OB_FAIL(ai_column_find_column_idx(column_ids, column_id, idx))) {
  } else if (OB_UNLIKELY(idx >= row.count()) || OB_ISNULL(row.at(idx))) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("ai column: write_uint bad row slot", K(ret), K(column_id), K(idx),
              K(row.count()));
  } else {
    ObEvalCtx &eval_ctx = get_eval_ctx();
    ObExpr *expr = row.at(idx);
    expr->locate_datum_for_write(eval_ctx).set_uint(value);
    expr->set_evaluated_flag(eval_ctx);
  }
  return ret;
}

int ObTableModifyOp::ai_column_write_datum_null(const UIntFixedArray &column_ids,
                                                const ExprFixedArray &row,
                                                const uint64_t column_id)
{
  int ret = OB_SUCCESS;
  int64_t idx = -1;
  if (OB_FAIL(ai_column_find_column_idx(column_ids, column_id, idx))) {
  } else if (OB_UNLIKELY(idx >= row.count()) || OB_ISNULL(row.at(idx))) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("ai column: write_null bad row slot", K(ret), K(column_id), K(idx),
              K(row.count()));
  } else {
    ObEvalCtx &eval_ctx = get_eval_ctx();
    ObExpr *expr = row.at(idx);
    expr->locate_datum_for_write(eval_ctx).set_null();
    expr->set_evaluated_flag(eval_ctx);
  }
  return ret;
}

int ObTableModifyOp::ai_column_read_datum_uint(const UIntFixedArray &column_ids,
                                               const ExprFixedArray &row,
                                               const uint64_t column_id,
                                               uint64_t &value)
{
  int ret = OB_SUCCESS;
  int64_t idx = -1;
  ObDatum *datum = nullptr;
  value = 0;
  if (OB_FAIL(ai_column_find_column_idx(column_ids, column_id, idx))) {
  } else if (OB_UNLIKELY(idx >= row.count()) || OB_ISNULL(row.at(idx))) {
    ret = OB_ERR_UNEXPECTED;
  } else if (OB_FAIL(row.at(idx)->eval(get_eval_ctx(), datum))) {
    LOG_WARN("ai column: evaluate request datum failed", K(ret));
  } else if (OB_ISNULL(datum) || datum->is_null()) {
    // explicit internal sql did not provide the request id; treat as 0
  } else {
    ObObj obj;
    if (OB_FAIL(datum->to_obj(obj, row.at(idx)->obj_meta_))) {
      LOG_WARN("ai column: datum to obj failed", K(ret));
    } else {
      value = static_cast<uint64_t>(obj.get_uint64());
    }
  }
  return ret;
}

int ObTableModifyOp::ai_column_build_rowkey_predicate(
    const share::schema::ObTableSchema &table_schema,
    const UIntFixedArray &column_ids,
    const ExprFixedArray &row,
    common::ObSqlString &predicate)
{
  int ret = OB_SUCCESS;
  common::ObSEArray<uint64_t, 4> rowkey_column_ids;
  predicate.reuse();
  if (OB_FAIL(table_schema.get_rowkey_column_ids(rowkey_column_ids))) {
    LOG_WARN("ai column: get rowkey ids failed", K(ret));
  }
  for (int64_t i = 0; OB_SUCC(ret) && i < rowkey_column_ids.count(); ++i) {
    int64_t idx = -1;
    ObDatum *datum = nullptr;
    const share::schema::ObColumnSchemaV2 *column_schema = nullptr;
    const uint64_t column_id = rowkey_column_ids.at(i);
    ObArenaAllocator alloc(ObModIds::OB_MODULE_PAGE_ALLOCATOR, OB_MALLOC_NORMAL_BLOCK_SIZE);
    char *buf = nullptr;
    int64_t len = 0;
    int64_t pos = 0;
    if (OB_FAIL(ai_column_find_column_idx(column_ids, column_id, idx))) {
    } else if (OB_UNLIKELY(idx >= row.count()) || OB_ISNULL(row.at(idx))) {
      ret = OB_ERR_UNEXPECTED;
    } else if (OB_ISNULL(column_schema = table_schema.get_column_schema(column_id))) {
      ret = OB_ERR_UNEXPECTED;
      LOG_WARN("ai column: null rowkey column schema", K(ret), K(column_id));
    } else if (OB_FAIL(row.at(idx)->eval(get_eval_ctx(), datum))) {
      LOG_WARN("ai column: eval rowkey datum failed", K(ret));
    } else if (OB_ISNULL(datum) || datum->is_null()) {
      ret = OB_ERR_NULL_VALUE;
      LOG_WARN("ai column: null rowkey datum", K(ret), K(column_id));
    } else {
      ObObj obj;
      const ObString &column_name = column_schema->get_column_name_str();
      if (OB_FAIL(datum->to_obj(obj, row.at(idx)->obj_meta_))) {
        LOG_WARN("ai column: rowkey datum to obj failed", K(ret));
      } else if (predicate.length() > 0 && OB_FAIL(predicate.append(" and "))) {
        LOG_WARN("ai column: append predicate connector failed", K(ret));
      } else if (OB_FAIL(databuff_printf(buf, len, pos, alloc, "`%.*s` = ",
                                         column_name.length(), column_name.ptr()))) {
        LOG_WARN("ai column: append column name failed", K(ret));
      } else if (OB_FAIL(obj.print_sql_literal(buf, len, pos, alloc, obj_print_params_))) {
        LOG_WARN("ai column: print rowkey literal failed", K(ret));
      } else if (OB_FAIL(predicate.append(buf, pos))) {
        LOG_WARN("ai column: append rowkey predicate failed", K(ret));
      }
    }
  }
  return ret;
}

int ObTableModifyOp::ai_column_append_sql_escaped(common::ObSqlString &sql,
                                                  const common::ObString &str)
{
  int ret = OB_SUCCESS;
  for (int64_t i = 0; OB_SUCC(ret) && i < str.length(); ++i) {
    const char c = str.ptr()[i];
    if ('\'' == c) {
      if (OB_FAIL(sql.append("''"))) {
        LOG_WARN("ai column: append escaped quote failed", K(ret));
      }
    } else if (OB_FAIL(sql.append(&c, 1))) {
      LOG_WARN("ai column: append escaped char failed", K(ret));
    }
  }
  return ret;
}

int ObTableModifyOp::ai_column_append_task_insert(const uint64_t table_id,
                                                  const uint64_t column_id,
                                                  const common::ObString &rowkey_predicate,
                                                  const uint64_t request_id,
                                                  const int64_t definition_version,
                                                  const common::ObString &database_name)
{
  int ret = OB_SUCCESS;
  if (ai_task_ins_buf_started_ && OB_FAIL(ai_task_ins_buf_.append(", "))) {
    LOG_WARN("ai column: append values separator failed", K(ret));
  } else if (OB_FAIL(ai_task_ins_buf_.append_fmt("(%lu, %lu, '", table_id, column_id))) {
    LOG_WARN("ai column: append task values head failed", K(ret));
  } else if (OB_FAIL(ai_column_append_sql_escaped(ai_task_ins_buf_, rowkey_predicate))) {
  } else if (OB_FAIL(ai_task_ins_buf_.append_fmt(
                 "', %lu, %ld, 0, now(6), %ld, '",
                 request_id,
                 static_cast<int64_t>(AiColumnTaskRowState::PENDING),
                 definition_version))) {
    LOG_WARN("ai column: append task values body failed", K(ret));
  } else if (OB_FAIL(ai_column_append_sql_escaped(ai_task_ins_buf_, database_name))) {
  } else if (OB_FAIL(ai_task_ins_buf_.append("')"))) {
    LOG_WARN("ai column: append task values tail failed", K(ret));
  } else {
    ai_task_ins_buf_started_ = true;
  }
  return ret;
}

int ObTableModifyOp::ai_column_append_task_delete(const uint64_t table_id,
                                                  const common::ObString &rowkey_predicate)
{
  int ret = OB_SUCCESS;
  if (OB_UNLIKELY(OB_INVALID_ID != ai_task_del_table_id_
                  && ai_task_del_table_id_ != table_id)) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("ai column: delete tasks of two tables unsupported",
             K(ret), K(table_id), K(ai_task_del_table_id_));
  } else {
    ai_task_del_table_id_ = table_id;
    if (!ai_task_del_buf_.empty() && OB_FAIL(ai_task_del_buf_.append(", "))) {
      LOG_WARN("ai column: append delete separator failed", K(ret));
    } else if (OB_FAIL(ai_task_del_buf_.append("'"))) {
      LOG_WARN("ai column: append delete quote failed", K(ret));
    } else if (OB_FAIL(ai_column_append_sql_escaped(ai_task_del_buf_, rowkey_predicate))) {
    } else if (OB_FAIL(ai_task_del_buf_.append("'"))) {
      LOG_WARN("ai column: append delete quote failed", K(ret));
    }
  }
  return ret;
}

int ObTableModifyOp::ai_column_flush_tasks()
{
  int ret = OB_SUCCESS;
  const bool has_insert = ai_task_ins_buf_started_;
  const bool has_delete = OB_INVALID_ID != ai_task_del_table_id_;
  if (!has_insert && !has_delete) {
    // nothing to do
  } else {
    ObSQLSessionInfo *session = ctx_.get_my_session();
    common::sqlclient::ObISQLConnectionGuard spi_guard;
    common::sqlclient::ObISQLConnection *spi_conn = NULL;
    common::sqlclient::ObISQLConnection *flush_conn = NULL;
    void *saved_buf = NULL;
    ObSQLSessionInfo::StmtSavedValue *saved_value = NULL;
    bool session_saved = false;
    int64_t saved_nested_count = 0;
    int64_t affected_rows = 0;
    if (OB_ISNULL(session)) {
      ret = OB_ERR_UNEXPECTED;
    } else if (OB_FAIL(query::ObInnerSQLConnectionAccess::
                           create_spi_connection_with_external_session(session, spi_guard))) {
      LOG_WARN("ai column: flush create spi conn failed", K(ret));
    } else if (OB_ISNULL(spi_conn = spi_guard.get_ptr())) {
      ret = OB_ERR_UNEXPECTED;
    } else if (OB_ISNULL(flush_conn = spi_conn)) {
      ret = OB_ERR_UNEXPECTED;
    } else if (OB_ISNULL(saved_buf = ob_malloc(sizeof(ObSQLSessionInfo::StmtSavedValue),
                                               ObModIds::OB_SQL_SESSION))) {
      ret = OB_ALLOCATE_MEMORY_FAILED;
    } else if (FALSE_IT(saved_value = new (saved_buf) ObSQLSessionInfo::StmtSavedValue())) {
    } else if (OB_FAIL(session->save_session(*saved_value))) {
      LOG_WARN("ai column: flush save session failed", K(ret));
    } else {
      session_saved = true;
      saved_nested_count = session->get_nested_count();
      session->set_inner_session();
      session->set_query_start_time(ObTimeUtility::current_time());
      session->set_nested_count(-1);
    }
    if (OB_SUCC(ret) && has_delete) {
      ObSqlString sql;
      if (OB_FAIL(sql.append_fmt("%s%lu and rowkey_predicate in (%s)",
                                 AI_TASK_DELETE_SQL_PREFIX,
                                 ai_task_del_table_id_,
                                 ai_task_del_buf_.ptr()))) {
        LOG_WARN("ai column: flush build delete sql failed", K(ret));
      } else if (OB_FAIL(flush_conn->execute_write(
                     ObString(sql.length(), sql.ptr()), affected_rows))) {
        LOG_WARN("ai column: flush execute delete failed", K(ret), K(sql.string()));
      } else {
      }
    }
    if (OB_SUCC(ret) && has_insert) {
      ObSqlString sql;
      if (OB_FAIL(sql.append(AI_TASK_INSERT_SQL_PREFIX))
          || OB_FAIL(sql.append(ai_task_ins_buf_.string()))
          || OB_FAIL(sql.append(AI_TASK_INSERT_SQL_SUFFIX))) {
        LOG_WARN("ai column: flush build insert sql failed", K(ret));
      } else if (OB_FAIL(flush_conn->execute_write(
                     ObString(sql.length(), sql.ptr()), affected_rows))) {
        LOG_WARN("ai column: flush execute insert failed", K(ret), K(sql.string()));
      } else {
      }
    }
    if (session_saved) {
      session->set_nested_count(saved_nested_count);
      int tmp_ret = session->restore_session(*saved_value);
      if (OB_SUCCESS != tmp_ret) {
        LOG_WARN("ai column: flush restore session failed", K(tmp_ret));
        if (OB_SUCCESS == ret) {
          ret = tmp_ret;
        }
      }
      saved_value->~StmtSavedValue();
      ob_free(saved_buf);
      saved_buf = NULL;
      saved_value = NULL;
    } else if (OB_NOT_NULL(saved_buf)) {
      saved_value->~StmtSavedValue();
      ob_free(saved_buf);
      saved_buf = NULL;
    }
  }
  if (OB_SUCC(ret)) {
    ai_task_ins_buf_.reuse();
    ai_task_del_buf_.reuse();
    ai_task_ins_buf_started_ = false;
    ai_task_del_table_id_ = OB_INVALID_ID;
  }
  return ret;
}

int ObTableModifyOp::ai_column_handle_insert(const ObDMLBaseCtDef &dml_ctdef,
                                             const ExprFixedArray &new_row)
{
  int ret = OB_SUCCESS;
  ObSQLSessionInfo *session = ctx_.get_my_session();
  ObSchemaGetterGuard *schema_guard = nullptr;
  const ObTableSchema *table_schema = nullptr;
  const uint64_t ref_table_id = dml_ctdef.das_base_ctdef_.index_tid_;
  if (OB_UNLIKELY(!dml_ctdef.is_primary_index_)) {
    // only the primary table ctdef carries all columns
  } else if (OB_ISNULL(session)) {
    ret = OB_ERR_UNEXPECTED;
  } else if (session->is_inner() && !session->is_user_session()
             && ObSQLSessionInfo::AI_COLUMN_MODE_NORMAL == session->get_ai_column_internal_mode()) {
    // bootstrap / metadata inner SQL must never touch AI task rows
  } else if (session->is_ai_column_publish_mode()) {
    // worker publish: result columns are written directly, no invalidation
  } else if (OB_FAIL(ai_column_get_table(ref_table_id, schema_guard, table_schema))) {
  } else if (OB_ISNULL(table_schema)
             || table_schema->is_sys_table()
             || table_schema->get_ai_column_count() <= 0) {
    // recursion guard: the task-table INSERT issued by ai_column_flush_tasks() is a
    // system-table write and must never trigger the AI-column hook again; tables
    // without AI columns are no-ops as before.
    if (OB_NOT_NULL(table_schema) && table_schema->is_sys_table()) {
    }
  } else {
    const ObTableSchema::AiColumnArray &ai_columns = table_schema->get_ai_columns();
    const uint64_t request_id = generate_ai_column_request_id();
    ObSqlString db_name;
    ObSqlString rowkey_predicate;
    if (OB_FAIL(ai_column_get_database_name(*schema_guard, *table_schema, db_name))) {
    } else if (OB_FAIL(ai_column_build_rowkey_predicate(
                   *table_schema, dml_ctdef.column_ids_, new_row, rowkey_predicate))) {
    } else {
    }
    for (int64_t i = 0; OB_SUCC(ret) && i < ai_columns.count(); ++i) {
      const ObAiColumnSchema &ai_column = ai_columns.at(i);
      uint64_t hidden_state_column_id = 0;
      uint64_t hidden_request_column_id = 0;
      uint64_t hidden_spec_column_id = 0;
      if (OB_FAIL(resolve_ai_hidden_column_ids(*table_schema, ai_column,
                                               hidden_state_column_id,
                                               hidden_request_column_id,
                                               hidden_spec_column_id))) {
        LOG_WARN("ai column: insert resolve hidden ids failed", K(ret), K(i));
      } else if (OB_FAIL(ai_column_write_datum_null(dml_ctdef.column_ids_, new_row,
                                             ai_column.get_column_id()))) {
      } else if (OB_FAIL(ai_column_write_datum_int(dml_ctdef.column_ids_, new_row,
                                                   hidden_state_column_id,
                                                   static_cast<int64_t>(AiColumnHiddenState::PENDING)))) {
      } else if (OB_FAIL(ai_column_write_datum_uint(dml_ctdef.column_ids_, new_row,
                                                    hidden_request_column_id,
                                                    request_id))) {
      } else if (OB_FAIL(ai_column_write_datum_int(dml_ctdef.column_ids_, new_row,
                                                   hidden_spec_column_id,
                                                   ai_column.get_definition_version()))) {
      } else if (OB_FAIL(ai_column_append_task_insert(ref_table_id,
                                                      ai_column.get_column_id(),
                                                      rowkey_predicate.string(),
                                                      request_id,
                                                      ai_column.get_definition_version(),
                                                      db_name.string()))) {
        LOG_WARN("ai column: insert append task failed", K(ret), K(i),
                  K(ai_column.get_column_id()));
      } else {
      }
    }
  }
  return ret;
}

int ObTableModifyOp::ai_column_handle_update(const ObUpdCtDef &upd_ctdef,
                                             const ExprFixedArray &old_row,
                                             const ExprFixedArray &new_row)
{
  int ret = OB_SUCCESS;
  ObSQLSessionInfo *session = ctx_.get_my_session();
  ObSchemaGetterGuard *schema_guard = nullptr;
  const ObTableSchema *table_schema = nullptr;
  const uint64_t ref_table_id = upd_ctdef.das_base_ctdef_.index_tid_;
  if (OB_UNLIKELY(!upd_ctdef.is_primary_index_)) {
  } else if (OB_ISNULL(session)) {
    ret = OB_ERR_UNEXPECTED;
  } else if (session->is_inner() && !session->is_user_session()
             && ObSQLSessionInfo::AI_COLUMN_MODE_NORMAL == session->get_ai_column_internal_mode()) {
    // bootstrap / metadata inner SQL must never touch AI task rows
  } else if (session->is_ai_column_publish_mode()) {
    // worker publish
  } else if (OB_FAIL(ai_column_get_table(ref_table_id, schema_guard, table_schema))) {
  } else if (OB_ISNULL(table_schema)
             || table_schema->is_sys_table()
             || table_schema->get_ai_column_count() <= 0) {
    if (OB_NOT_NULL(table_schema) && table_schema->is_sys_table()) {
    }
  } else {
    const ObTableSchema::AiColumnArray &ai_columns = table_schema->get_ai_columns();
    const UIntFixedArray &column_ids = upd_ctdef.column_ids_;
    const ColContentFixedArray &assign_columns = upd_ctdef.assign_columns_;
    const int64_t full_row_base = upd_ctdef.full_row_.count() - assign_columns.count();
    // Find affected AI columns: the resolver adds implicit assignments to the
    // hidden request column of every invalidated AI column. Internal SQL in
    // RETRY mode assigns the same hidden columns explicitly.
    ObSEArray<int64_t, 2> affected_ai_columns;
    ObSEArray<int64_t, 2> affected_assign_idxs;
    bool has_implicit_request = false;
    if (OB_UNLIKELY(full_row_base < 0)) {
      ret = OB_ERR_UNEXPECTED;
      LOG_WARN("ai column: bad full row layout", K(ret), K(upd_ctdef.full_row_.count()),
               K(assign_columns.count()));
    }
    for (int64_t i = 0; OB_SUCC(ret) && i < ai_columns.count(); ++i) {
      const ObAiColumnSchema &ai_column = ai_columns.at(i);
      uint64_t hidden_state_column_id = 0;
      uint64_t hidden_request_column_id = 0;
      uint64_t hidden_spec_column_id = 0;
      bool found = false;
      if (OB_FAIL(resolve_ai_hidden_column_ids(*table_schema, ai_column,
                                               hidden_state_column_id,
                                               hidden_request_column_id,
                                               hidden_spec_column_id))) {
        LOG_WARN("ai column: update resolve hidden ids failed", K(ret), K(i));
      }
      for (int64_t j = 0; OB_SUCC(ret) && !found && j < assign_columns.count(); ++j) {
        const uint64_t projector_idx = assign_columns.at(j).projector_index_;
        if (OB_UNLIKELY(projector_idx >= static_cast<uint64_t>(column_ids.count()))) {
          ret = OB_ERR_UNEXPECTED;
        } else if (column_ids.at(projector_idx) == hidden_request_column_id) {
          found = true;
          if (OB_FAIL(affected_ai_columns.push_back(i))
              || OB_FAIL(affected_assign_idxs.push_back(j))) {
            LOG_WARN("ai column: push affected column failed", K(ret));
          } else if (assign_columns.at(j).is_implicit_) {
            has_implicit_request = true;
          }
        }
      }
    }
    if (OB_SUCC(ret) && !affected_ai_columns.empty()) {
      const uint64_t new_request_id = has_implicit_request ? generate_ai_column_request_id() : 0;
      ObSqlString db_name;
      ObSqlString new_predicate;
      if (OB_FAIL(ai_column_get_database_name(*schema_guard, *table_schema, db_name))) {
      } else if (OB_FAIL(ai_column_build_rowkey_predicate(
                     *table_schema, column_ids, new_row, new_predicate))) {
      }
      // PK change: the task of the old row must be removed as well; the new row gets
      // a new task whose rowkey_predicate references the NEW primary key.
      if (OB_SUCC(ret) && upd_ctdef.das_base_ctdef_.is_update_pk_) {
        ObSqlString old_predicate;
        if (OB_FAIL(ai_column_build_rowkey_predicate(
                *table_schema, column_ids, old_row, old_predicate))) {
        } else if (OB_FAIL(ai_column_append_task_delete(ref_table_id,
                                                        old_predicate.string()))) {
        }
      }
      for (int64_t k = 0; OB_SUCC(ret) && k < affected_ai_columns.count(); ++k) {
        const ObAiColumnSchema &ai_column = ai_columns.at(affected_ai_columns.at(k));
        const int64_t assign_idx = affected_assign_idxs.at(k);
        uint64_t column_request_id = 0;
        uint64_t hidden_state_column_id = 0;
        uint64_t hidden_request_column_id = 0;
        uint64_t hidden_spec_column_id = 0;
        if (OB_FAIL(resolve_ai_hidden_column_ids(*table_schema, ai_column,
                                                 hidden_state_column_id,
                                                 hidden_request_column_id,
                                                 hidden_spec_column_id))) {
          LOG_WARN("ai column: update resolve hidden ids(2) failed", K(ret), K(k));
        } else if (has_implicit_request && assign_columns.at(assign_idx).is_implicit_) {
          column_request_id = new_request_id;
          // Placeholder assignment (0) from the resolver: rewrite the runtime
          // datum in both the row image and the assignment slot that storage
          // writes for in-place updates.
          if (OB_FAIL(ai_column_write_datum_uint(column_ids, new_row,
                                                hidden_request_column_id,
                                                column_request_id))) {
          } else if (OB_UNLIKELY(full_row_base + assign_idx >= upd_ctdef.full_row_.count())
                     || OB_ISNULL(upd_ctdef.full_row_.at(full_row_base + assign_idx))) {
            ret = OB_ERR_UNEXPECTED;
          } else {
            ObEvalCtx &eval_ctx = get_eval_ctx();
            ObExpr *expr = upd_ctdef.full_row_.at(full_row_base + assign_idx);
            expr->locate_datum_for_write(eval_ctx).set_uint(column_request_id);
            expr->set_evaluated_flag(eval_ctx);
          }
        } else if (OB_FAIL(ai_column_read_datum_uint(column_ids, new_row,
                                                     hidden_request_column_id,
                                                     column_request_id))) {
        }
        if (OB_FAIL(ret)) {
        } else if (OB_FAIL(ai_column_append_task_insert(ref_table_id,
                                                        ai_column.get_column_id(),
                                                        new_predicate.string(),
                                                        column_request_id,
                                                        ai_column.get_definition_version(),
                                                        db_name.string()))) {
        }
      }
    }
  }
  return ret;
}

int ObTableModifyOp::ai_column_handle_delete(const ObDMLBaseCtDef &dml_ctdef,
                                             const ExprFixedArray &old_row)
{
  int ret = OB_SUCCESS;
  ObSQLSessionInfo *session = ctx_.get_my_session();
  ObSchemaGetterGuard *schema_guard = nullptr;
  const ObTableSchema *table_schema = nullptr;
  const uint64_t ref_table_id = dml_ctdef.das_base_ctdef_.index_tid_;
  if (OB_UNLIKELY(!dml_ctdef.is_primary_index_)) {
  } else if (OB_ISNULL(session)) {
    ret = OB_ERR_UNEXPECTED;
  } else if (session->is_inner() && !session->is_user_session()
             && ObSQLSessionInfo::AI_COLUMN_MODE_NORMAL == session->get_ai_column_internal_mode()) {
    // bootstrap / metadata inner SQL must never touch AI task rows
  } else if (session->is_ai_column_publish_mode()) {
  } else if (OB_FAIL(ai_column_get_table(ref_table_id, schema_guard, table_schema))) {
  } else if (OB_ISNULL(table_schema)
             || table_schema->is_sys_table()
             || table_schema->get_ai_column_count() <= 0) {
    if (OB_NOT_NULL(table_schema) && table_schema->is_sys_table()) {
    }
  } else {
    ObSqlString old_predicate;
    if (OB_FAIL(ai_column_build_rowkey_predicate(
            *table_schema, dml_ctdef.column_ids_, old_row, old_predicate))) {
    } else if (OB_FAIL(ai_column_append_task_delete(ref_table_id,
                                                    old_predicate.string()))) {
    }
  }
  return ret;
}

int ObTableModifyOp::check_stack()
{
  int ret = OB_SUCCESS;
  const int max_stack_deep = 16;
  bool is_stack_overflow = false;
  ObSQLSessionInfo *session = ctx_.get_my_session();
  if (OB_ISNULL(session)) {
    ret = OB_ERR_NULL_VALUE;
  } else if (session->get_nested_count() > max_stack_deep) {
    ret = OB_SIZE_OVERFLOW;
  } else if (OB_FAIL(check_stack_overflow(is_stack_overflow))) {
  } else if (is_stack_overflow) {
    ret = OB_SIZE_OVERFLOW;
  }
  return ret;
}
OperatorOpenOrder ObTableModifyOp::get_operator_open_order() const
{
  OperatorOpenOrder open_order = OPEN_CHILDREN_FIRST;
  if (spec_.plan_->is_use_px()) {
    // If PX is enabled in DML, there are two scenarios:
    // 1. PDML: in pdml, pdml-op completely does not need its corresponding input to provide runtime parameters, so it will directly return
    // open_order = OPEN_CHILDREN_FIRST
    // 2. DML+PX: In this case, the parameters of the dml run are completely fed by the GI operator above it, for example, such a plan:
    //   PX COORD
    //    PX TRANSMIT
    //      GI (FULL PARTITION WISE)
    //       DELETE
    //        TSC
    //  Such a plan requires GI to drive the deletion, GI rescan delete each time a new Task is iterated,
    //  Pass the information of the corresponding Task to the delete operator.
    open_order = OPEN_CHILDREN_FIRST;
  }
  return open_order;
}

int ObTableModifyOp::submit_all_dml_task()
{
  int ret = OB_SUCCESS;
  // AI COLUMN: task rows are flushed from the row-processing phase (inside the handlers),
  // which is the FK-cascade-like timing where nested extern-session writes are legal.
  if (dml_rtctx_.das_ref_.has_task()) {
    if (dml_rtctx_.need_pick_del_task_first() &&
                OB_FAIL(dml_rtctx_.das_ref_.pick_del_task_to_first())) {
    } else if (OB_FAIL(dml_rtctx_.das_ref_.execute_all_task())) {
    } else if (OB_FAIL(dml_rtctx_.das_ref_.close_all_task())) {
    } else if (OB_FAIL(ObDMLService::handle_after_row_processing(this, &get_dml_modify_row_list()))) {
    } else {
      dml_modify_rows_.clear();
      dml_rtctx_.reuse();
    }
  }
  return ret;
}

//The data to be written by DML will be buffered in the DAS Write Buffer
//When the buffer data exceeds 6M,
//needs to be written to the storage to release the memory.
int ObTableModifyOp::discharge_das_write_buffer()
{
  int ret = OB_SUCCESS;
  if (dml_rtctx_.need_submit_all_tasks()) {
    LOG_INFO("DASWriteBuffer full, now to write storage",
             "buffer memory", dml_rtctx_.das_ref_.get_das_alloc().used(),
             K(dml_rtctx_.get_das_task_memory_size()), K(dml_rtctx_.get_das_parallel_task_size()));
    ret = submit_all_dml_task();
  } else if (execute_single_row_) {
    if (REACH_COUNT_INTERVAL(100)) { // print log per 100 times.
    }
    ret = submit_all_dml_task();
  }
  return ret;
}

int ObTableModifyOp::get_next_row_from_child()
{
  int ret = OB_SUCCESS;
  clear_evaluated_flag();
  if (OB_FAIL(child_->get_next_row())) {
    if (OB_ITER_END != ret) {
    }
  } else {
    LOG_DEBUG("child output row", "row", ROWEXPR2STR(eval_ctx_, child_->get_spec().output_));
  }
  return ret;
}

int ObTableModifyOp::inner_get_next_row()
{
  int ret = OB_SUCCESS;
  if (iter_end_) {
    ret = OB_ITER_END;
  } else {
    int64_t row_count = 0;
    while (OB_SUCC(ret)) {
      if (OB_FAIL(try_check_status())) {
      } else if (OB_FAIL(get_next_row_from_child())) {
        if (OB_ITER_END != ret) {
        } else {
          iter_end_ = true;
          ret = OB_SUCCESS;
          break;
        }
      } else if (OB_FAIL(write_row_to_das_buffer())) {
      } else if (OB_FAIL(discharge_das_write_buffer())) {
      } else if (MY_SPEC.is_returning_) {
        break;
      }
      row_count ++;
    }

    if (OB_FAIL(ret)) {
      record_err_for_load_data(ret, row_count);
    }

    if (OB_SUCC(ret) && iter_end_ && dml_rtctx_.das_ref_.has_task()) {
      //DML operator reach iter end,
      //now submit the remaining rows in the DAS Write Buffer to the storage
      if (OB_FAIL(submit_all_dml_task())) {
      }
    }
    //to post process the DML info after writing all data to the storage or returning one row
    ret = write_rows_post_proc(ret);
    if (OB_SUCC(ret) && iter_end_) {
      ret = OB_ITER_END;
    }
  }
  return ret;
}

int ObTableModifyOp::perform_batch_fk_check()
{
  DEBUG_SYNC(BEFORE_FOREIGN_KEY_CONSTRAINT_CHECK);
  int ret = OB_SUCCESS;
  for (int64_t i = 0; OB_SUCC(ret) && i < fk_checkers_.count(); ++i) {
    bool all_has_result = false;
    ObForeignKeyChecker *fk_checker = fk_checkers_.at(i);
    if (OB_ISNULL(fk_checker)) {
      ret = OB_ERR_UNEXPECTED;
    } else if (OB_FAIL(fk_checker->do_fk_check_batch(all_has_result))) {
    } else if (!all_has_result) {
      ret = OB_ERR_NO_REFERENCED_ROW;
    }
  }
  return ret;
}
}  // namespace sql
}  // namespace oceanbase

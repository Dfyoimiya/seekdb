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

#define USING_LOG_PREFIX SQL_RESV
#include "sql/resolver/ddl/ob_explain_resolver.h"
#include "sql/resolver/ob_resolver.h"
#include "sql/parser/ob_parser.h"
#include "sql/engine/basic/ob_file_scan_utils.h"
#include "common/object/ob_obj_type.h"

using namespace oceanbase;
using namespace sql;
using namespace common;
const static int64_t EXPLAIN_FORMAT = 0;
const static int64_t EXPLAIN_DISPLAY_OPTION = 1;
const static int64_t EXPLAIN_INTO_TABLE = 2;
const static int64_t EXPLAIN_STMT_ID = 3;
const static int64_t EXPLAIN_CHILD_STMT = 4;
int ObExplainResolver::resolve(const ParseNode &parse_tree)
{
  int ret = OB_SUCCESS;
  ObExplainStmt *explain_stmt = NULL;
  if (!(T_EXPLAIN == parse_tree.type_  && 5 == parse_tree.num_child_)) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("invalid EXPLAIN syntax",
             "type", parse_tree.type_,
             "# of child", parse_tree.num_child_);
  } else if (NULL == (explain_stmt = create_stmt<ObExplainStmt>())) {
    ret = OB_SQL_RESOLVER_NO_MEMORY;
    LOG_WARN("failed to create explain stmt");
  } else {
    ParseNode *child_node = parse_tree.children_[EXPLAIN_CHILD_STMT];
    ObStmt *child_stmt = NULL;
    ObExplainDisplayOpt opt;
    opt.with_tree_line_ = true;
    if (OB_ISNULL(child_node)) {
      ret = OB_ERR_UNEXPECTED;
      LOG_WARN("empty parse tree for stmt");
    } else if (!(T_SELECT == child_node->type_
                 || T_DELETE == child_node->type_
                 || T_INSERT == child_node->type_
                 || T_UPDATE == child_node->type_
                 || T_REPLACE == child_node->type_)) {
      ret = OB_NOT_SUPPORTED;
      LOG_WARN("invalid stmt type for EXPLAIN", "type", child_node->type_);
      LOG_USER_ERROR(OB_NOT_SUPPORTED, "stmt type for EXPLAIN");
    } else {
      ObResolver resolver(params_);
      if (OB_FAIL(resolver.resolve(ObResolver::IS_NOT_PREPARED_STMT,
                                   *child_node,
                                   child_stmt))) {
      } else if (OB_ISNULL(child_stmt)) {
        ret = OB_ERR_UNEXPECTED;
        LOG_WARN("failed to generate stmt for child stmt");
      } else {
        explain_stmt->set_explain_query_stmt(static_cast<ObDMLStmt *>(child_stmt));
        ParseNode *format = parse_tree.children_[EXPLAIN_FORMAT];
        if (NULL != format) {
          switch (format->type_) {
          case T_OUTLINE:
          {
            explain_stmt->set_explain_format(EXPLAIN_OUTLINE);
            opt.with_tree_line_ = true;
          } break;
          case T_EXTENDED:
          {
            explain_stmt->set_explain_format(EXPLAIN_EXTENDED);
            opt.with_tree_line_ = true;
          } break;
          case T_PARTITIONS:
          {
            explain_stmt->set_explain_format(EXPLAIN_PARTITIONS);
            opt.with_tree_line_ = true;
          } break;
          case T_TRADITIONAL:
          {
            explain_stmt->set_explain_format(EXPLAIN_TRADITIONAL);
            opt.with_tree_line_ = true;
          } break;
          case T_FORMAT_JSON:
          {
            explain_stmt->set_explain_format(EXPLAIN_FORMAT_JSON);
            opt.with_tree_line_ = false;
          } break;
          case T_BASIC: {
            explain_stmt->set_explain_format(EXPLAIN_BASIC);
            opt.with_tree_line_ = true;
            break;
          }
          case T_EXTENDED_NOADDR: {
            explain_stmt->set_explain_format(EXPLAIN_EXTENDED_NOADDR);
            opt.with_tree_line_ = true;
            break;
          }
          case T_PLANREGRESS: {
            explain_stmt->set_explain_format(EXPLAIN_PLANREGRESS);
            opt.with_tree_line_ = true;
            break;
          }
          default:
            ret = OB_ERROR;
            LOG_WARN("unknown explain format", "format", format->type_);
            break;
          }
        }
      }
    }
    ParseNode *opt_node = parse_tree.children_[EXPLAIN_DISPLAY_OPTION];
    if (OB_SUCC(ret) && NULL != opt_node) {
      switch (opt_node->type_) {
      case T_PRETTY_COLOR:
        opt.with_color_ = true;
        // pass
      case T_PRETTY:
        opt.with_tree_line_ = true;
        break;
      default:
        ret = OB_ERR_UNEXPECTED;
      }
    }
    if (OB_SUCC(ret)) {
      explain_stmt->set_display_opt(opt);
    }
    ParseNode *into_table_node = parse_tree.children_[EXPLAIN_INTO_TABLE];
    if (OB_SUCC(ret) && NULL != into_table_node) {
      ObString into_table(into_table_node->str_len_, into_table_node->str_value_);
      explain_stmt->set_into_table(into_table);
    }
    ParseNode *statement_id_node = parse_tree.children_[EXPLAIN_STMT_ID];
    if (OB_SUCC(ret) && NULL != statement_id_node) {
      ObString statement_id(statement_id_node->str_len_, statement_id_node->str_value_);
      explain_stmt->set_statement_id(statement_id);
    }
  }

  return ret;
}

namespace {

int append_describe_string_literal(ObSqlString &sql, const ObString &value)
{
  int ret = OB_SUCCESS;
  if (OB_FAIL(sql.append("'"))) {
  } else {
    for (int64_t i = 0; OB_SUCC(ret) && i < value.length(); ++i) {
      const char c = value.ptr()[i];
      if ('\'' == c) {
        if (OB_FAIL(sql.append("''"))) {
        }
      } else if ('\\' == c) {
        if (OB_FAIL(sql.append("\\\\"))) {
        }
      } else if (OB_FAIL(sql.append(value.ptr() + i, 1))) {
      }
    }
    if (OB_SUCC(ret) && OB_FAIL(sql.append("'"))) {
    }
  }
  return ret;
}

int append_describe_row(ObSqlString &sql,
                        const ObString &column_name,
                        const ObString &column_type,
                        const bool nullable,
                        const bool first_row)
{
  int ret = OB_SUCCESS;
  if (!first_row && OB_FAIL(sql.append(" union all "))) {
  } else if (OB_FAIL(sql.append("select "))) {
  } else if (OB_FAIL(append_describe_string_literal(sql, column_name))) {
  } else if (OB_FAIL(sql.append(" as column_name, "))) {
  } else if (OB_FAIL(append_describe_string_literal(sql, column_type))) {
  } else if (OB_FAIL(sql.append(" as column_type, "))) {
  } else if (OB_FAIL(append_describe_string_literal(
               sql, nullable ? ObString::make_string("YES") : ObString::make_string("NO")))) {
  } else if (OB_FAIL(sql.append(
               " as `null`, NULL as `key`, NULL as `default`, NULL as `extra`"))) {
  }
  return ret;
}

// Column type display name for a file-table output column: BIGINT/DOUBLE/BOOLEAN/VARCHAR/
// DATE/DATETIME/NULL. Fall back to the engine type name for non file-table select items.
void get_describe_column_type(ObSelectStmt &inner_stmt,
                              const SelectItem &select_item,
                              ObString &column_type,
                              bool &nullable)
{
  nullable = true;
  column_type = ObString::make_string("NULL");
  ObRawExpr *expr = select_item.expr_;
  if (OB_ISNULL(expr)) {
    return;
  }
  if (expr->is_column_ref_expr()) {
    ObColumnRefRawExpr *column_expr = static_cast<ObColumnRefRawExpr *>(expr);
    const TableItem *table_item = inner_stmt.get_table_item_by_id(column_expr->get_table_id());
    if (OB_NOT_NULL(table_item) && table_item->is_file_table()
        && OB_NOT_NULL(table_item->file_table_def_)) {
      const uint64_t column_id = column_expr->get_column_id();
      if (column_id >= OB_APP_MIN_COLUMN_ID) {
        const int64_t column_index = static_cast<int64_t>(column_id - OB_APP_MIN_COLUMN_ID);
        const ObFileTableDef *file_def = table_item->file_table_def_;
        if (column_index < file_def->columns_.count()) {
          const ObFileTableColumnDef &file_column = file_def->columns_.at(column_index);
          column_type = ObString::make_string(
              ObFileScanUtils::column_type_name(file_column.type_));
          nullable = file_column.nullable_;
          return;
        }
      }
    }
  }
  column_type = ObString::make_string(ob_sql_type_str(expr->get_result_type().get_type()));
}

} // anonymous namespace

int ObDescribeSelectResolver::build_describe_select_sql(ObSelectStmt &inner_stmt,
                                                        ObSqlString &sql)
{
  int ret = OB_SUCCESS;
  const int64_t column_cnt = inner_stmt.get_select_item_size();
  if (OB_UNLIKELY(column_cnt <= 0)) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("describe select with empty select list", K(ret));
  }
  for (int64_t i = 0; OB_SUCC(ret) && i < column_cnt; ++i) {
    const SelectItem &select_item = inner_stmt.get_select_item(i);
    const ObString &column_name = select_item.alias_name_.empty()
                                  ? select_item.expr_name_ : select_item.alias_name_;
    ObString column_type;
    bool nullable = true;
    get_describe_column_type(inner_stmt, select_item, column_type, nullable);
    if (OB_SUCC(ret) && OB_FAIL(append_describe_row(sql, column_name, column_type,
                                                    nullable, 0 == i))) {
    }
  }
  return ret;
}

int ObDescribeSelectResolver::resolve(const ParseNode &parse_tree)
{
  int ret = OB_SUCCESS;
  const ParseNode *select_node = NULL;
  ObStmt *inner_stmt = NULL;
  ObStmt *literal_stmt = NULL;
  ObSqlString describe_sql;
  if (OB_UNLIKELY(T_DESCRIBE_SELECT != parse_tree.type_ || 1 != parse_tree.num_child_)) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("unexpected describe select parse tree", K(ret), K(parse_tree.type_),
             K(parse_tree.num_child_));
  } else if (OB_ISNULL(select_node = parse_tree.children_[0])) {
    ret = OB_ERR_UNEXPECTED;
  } else if (OB_ISNULL(session_info_) || OB_ISNULL(params_.allocator_)) {
    ret = OB_NOT_INIT;
  }
  // 1. resolve the inner query: file table schema inference happens in this step
  if (OB_SUCC(ret)) {
    ObResolver inner_resolver(params_);
    if (OB_FAIL(inner_resolver.resolve(ObResolver::IS_NOT_PREPARED_STMT, *select_node,
                                       inner_stmt))) {
    } else if (OB_ISNULL(inner_stmt) || OB_UNLIKELY(!inner_stmt->is_select_stmt())) {
      ret = OB_ERR_UNEXPECTED;
      LOG_WARN("describe select inner stmt is not a select stmt", K(ret));
    }
  }
  // 2. rewrite into the 6-column DuckDB-style metadata query
  if (OB_SUCC(ret) && OB_FAIL(build_describe_select_sql(
        *static_cast<ObSelectStmt *>(inner_stmt), describe_sql))) {
  }
  // 3. parse+resolve the rewritten query and return it as this statement
  if (OB_SUCC(ret)) {
    ParseResult parse_result;
    ObParser parser(*params_.allocator_, session_info_->get_sql_mode());
    if (OB_FAIL(parser.parse(describe_sql.string(), parse_result))) {
      LOG_WARN("failed to parse describe select rewrite", K(ret), K(describe_sql));
    } else if (OB_ISNULL(parse_result.result_tree_)
               || OB_UNLIKELY(1 != parse_result.result_tree_->num_child_)
               || OB_ISNULL(parse_result.result_tree_->children_[0])) {
      ret = OB_ERR_UNEXPECTED;
    } else {
      ObResolver literal_resolver(params_);
      if (OB_FAIL(literal_resolver.resolve(ObResolver::IS_NOT_PREPARED_STMT,
                                           *parse_result.result_tree_->children_[0],
                                           literal_stmt))) {
      } else if (OB_ISNULL(literal_stmt) || OB_UNLIKELY(!literal_stmt->is_select_stmt())) {
        ret = OB_ERR_UNEXPECTED;
      } else {
        set_basic_stmt(literal_stmt);
      }
    }
  }
  return ret;
}

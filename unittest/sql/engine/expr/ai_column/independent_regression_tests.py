#!/usr/bin/env python3
# Copyright (c) 2025 OceanBase.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
# http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""Independent regression cases for AI COLUMN edge semantics.

Run with the same isolated instance and mock settings as run_ai_column_tests.py:
  python3 unittest/sql/engine/expr/ai_column/independent_regression_tests.py \
    --host 127.0.0.1 --port 3896 --mock-port 19131 --expect-feature \
    --filter 'IR-01|IR-02'
"""
import sys

import run_ai_column_tests as harness


@harness.scenario(
    "IR-01", "ddl",
    "ADD AI COLUMN backfill keeps colliding primary keys independent",
    "self-designed(backfill-collision)", True,
    requirements=[
        "distinct rows with colliding CRC32 primary-key hashes keep distinct results",
        "each backfilled row is requested once and all tasks reach terminal cleanup",
    ])
def backfill_crc32_collision(ctx):
    db = ctx.database("ir_backfill_collision")
    model, _embed = harness._service_pair(ctx)
    ctx.sql_ok("create table docs(pk varchar(32) primary key, "
               "content varchar(100));", db)
    ctx.sql_ok("insert into docs values"
               "('CyYzE9eYoPXlxeQK','collision-first'),"
               "('gZ5UHoGXnXvwiwBB','collision-second');", db)
    ctx.eq("fixture rows share the backfill CRC32 key", ctx.scalar(
        "select count(distinct crc32(concat(pk, '#', 1))) from docs;", db),
        "1")

    ctx.mock.reset()
    ctx.sql_ok("alter table docs add column result varchar(400) AI COLUMN "
               "(AI_COMPLETE('%s', content)) "
               "WITH (sync_mode='async', max_retries=1);" % model, db)
    ctx.wait_value_db(db, "select count(*) from docs where result is not null;",
                      "2", timeout=30)
    ctx.eq("first colliding row keeps its own value", ctx.scalar(
        "select result from docs where pk='CyYzE9eYoPXlxeQK';", db),
        "mock:collision-first")
    ctx.eq("second colliding row keeps its own value", ctx.scalar(
        "select result from docs where pk='gZ5UHoGXnXvwiwBB';", db),
        "mock:collision-second")
    ctx.eq("backfill tasks cleaned", ctx.task_count(db, "docs"), "0")
    ctx.eq("one request per row", ctx.mock.call_count(), 2)


@harness.scenario(
    "IR-02", "strict_retry",
    "strict read catches AI references removed by constant folding",
    "self-designed(strict-read)", True,
    requirements=[
        "all AI-column references are checked before optimizer elimination",
        "false predicates and constant IF expressions cannot bypass strict read",
    ])
def strict_optimized_away_references(ctx):
    db = ctx.database("ir_strict_optimized_refs")
    model, _embed = harness._service_pair(ctx)
    harness._strict_fixture(ctx, db, model)
    ctx.mock.stop()
    try:
        ctx.sql_ok("alter table docs retry ai column result where id = 1;", db)
        statements = [
            "select result from docs where 0",
            "select if(0, result, 'x') from docs",
            "select count(*) from docs where result is null and 1 = 0",
        ]
        for statement in statements:
            ctx.script_error(["set session ai_column_strict_read = on",
                              statement], (11120,), db)
    finally:
        ctx.mock.start()
        ctx.mock.reset()


@harness.scenario(
    "IR-03", "ddl",
    "MODIFY READY AI column preserves both rows through rapid republish",
    "self-designed(backfill-modify)", True,
    requirements=[
        "MODIFY invalidates prior READY values for every affected row",
        "all rows receive their own new-definition result despite rapid polling",
    ])
def modify_ready_rows_republish(ctx):
    db = ctx.database("ir_modify_ready")
    model, _embed = harness._service_pair(ctx)
    ctx.sql_ok("create table docs(id bigint primary key, content varchar(100), "
               "result varchar(400) AI COLUMN "
               "(AI_COMPLETE('%s', concat('v1: ', content))) "
               "WITH (sync_mode='async', max_retries=1));" % model, db)
    ctx.sql_ok("insert into docs(id,content) values(1,'row-one'),(2,'row-two');",
               db)
    ctx.wait_value_db(db, "select count(*) from docs "
                      "where result = concat('mock:v1: ', content);", "2",
                      timeout=30)

    ctx.mock.reset()
    ctx.sql_ok("alter table docs modify column result varchar(400) AI COLUMN "
               "(AI_COMPLETE('%s', concat('fault-slower v2: ', content))) "
               "WITH (sync_mode='async', max_retries=1);" % model, db)
    ctx.wait_value_db(db, "select count(*) from docs "
                      "where result = concat('mock:fault-slower v2: ', content);",
                      "2", timeout=25, interval=0.1)
    ctx.eq("row one has new definition", ctx.scalar(
        "select result from docs where id=1;", db),
        "mock:fault-slower v2: row-one")
    ctx.eq("row two has new definition", ctx.scalar(
        "select result from docs where id=2;", db),
        "mock:fault-slower v2: row-two")
    ctx.eq("modify tasks cleaned", ctx.task_count(db, "docs"), "0")
    ctx.eq("one v2 request per row", ctx.mock.call_count(), 2)


@harness.scenario(
    "IR-04", "ddl",
    "multi-column ADD backfill groups siblings once per row",
    "self-designed(backfill-sibling-group)", True,
    requirements=[
        "one request group contains both AI-column siblings for each row",
        "different rows have separate request groups",
        "all sibling outputs publish together and tasks are removed",
    ])
def add_sibling_columns_grouped_per_row(ctx):
    db = ctx.database("ir_add_sibling_group")
    model, _embed = harness._service_pair(ctx)
    ctx.sql_ok("create table docs(id bigint primary key, content varchar(100));",
               db)
    ctx.sql_ok("insert into docs values(1,'row-one'),(2,'row-two');", db)
    ctx.mock.reset()
    ctx.sql_ok("alter table docs "
               "add column tags varchar(400) AI COLUMN "
               "(AI_COMPLETE('%s', concat('fault-slower tags: ', content))) "
               "WITH (sync_mode='async', max_retries=1), "
               "add column score varchar(400) AI COLUMN "
               "(AI_COMPLETE('%s', concat('fault-slower score: ', content))) "
               "WITH (sync_mode='async', max_retries=1);" % (model, model), db)

    group_count = ctx.scalar(
        "select count(*) from ("
        "select task.request_id from oceanbase.__all_ai_column_task task "
        "join oceanbase.__all_table t on t.table_id=task.table_id "
        "join oceanbase.__all_database d on d.database_id=t.database_id "
        "where d.database_name='%s' and t.table_name='docs' "
        "group by task.request_id having count(*)=2) groups_per_row;" % db)
    task_count = ctx.task_count(db, "docs")
    ctx.eq("two rows each have a two-column request group",
           "%s/%s" % (group_count, task_count), "2/4")

    ctx.wait_value_db(db, "select count(*) from docs where "
                      "tags=concat('mock:fault-slower tags: ', content) and "
                      "score=concat('mock:fault-slower score: ', content);",
                      "2", timeout=25, interval=0.1)
    ctx.eq("sibling tasks cleaned", ctx.task_count(db, "docs"), "0")
    ctx.eq("two columns requested for both rows", ctx.mock.call_count(), 4)


@harness.scenario(
    "IR-05", "strict_retry",
    "partitioned BIGINT UNSIGNED maximum key retries without overflow",
    "self-designed(unsigned-rowkey)", True,
    requirements=[
        "partitioned backfill preserves the full unsigned primary-key value",
        "RETRY selects and republishes the maximum BIGINT UNSIGNED row",
    ])
def retry_unsigned_bigint_max(ctx):
    db = ctx.database("ir_unsigned_max")
    model, _embed = harness._service_pair(ctx)
    max_id = "18446744073709551615"
    ctx.sql_ok("create table docs(id bigint unsigned primary key, "
               "content varchar(100)) partition by hash(id) partitions 2;", db)
    ctx.sql_ok("insert into docs values(%s,'unsigned-max');" % max_id, db)
    ctx.mock.reset()
    ctx.sql_ok("alter table docs add column result varchar(400) AI COLUMN "
               "(AI_COMPLETE('%s', concat('fault-slower ', content))) "
               "WITH (sync_mode='async', max_retries=1);" % model, db)
    ctx.eq("backfill uses full unsigned predicate", ctx.scalar(
        "select task.rowkey_predicate from oceanbase.__all_ai_column_task task "
        "join oceanbase.__all_table t on t.table_id=task.table_id "
        "join oceanbase.__all_database d on d.database_id=t.database_id "
        "where d.database_name='%s' and t.table_name='docs';" % db),
        "`id` = %s" % max_id)
    ctx.wait_value_db(db, "select result='mock:fault-slower unsigned-max' "
                      "from docs where id=%s;" % max_id, "1", timeout=20)

    ctx.mock.reset()
    ctx.sql_ok("alter table docs retry ai column result "
               "where status='READY' and id=%s;" % max_id, db)
    ctx.wait_for(lambda: ctx.mock.call_count() == 1, timeout=15,
                 description="unsigned maximum row reaches mock once on retry")
    ctx.wait_for(lambda: int(ctx.task_count(db, "docs")) == 0, timeout=15,
                 description="unsigned maximum retry task cleanup")
    ctx.eq("unsigned maximum retry result", ctx.scalar(
        "select result from docs where id=%s;" % max_id, db),
        "mock:fault-slower unsigned-max")


@harness.scenario(
    "IR-06", "strict_retry",
    "signed TINYINT minimum key retries as numeric data",
    "self-designed(numeric-rowkey)", True,
    requirements=[
        "RETRY does not hexadecimal-encode a signed integer primary key",
        "the selected row reaches the model and keeps the expected result",
    ])
def retry_tinyint_minimum(ctx):
    db = ctx.database("ir_tinyint_min")
    model, _embed = harness._service_pair(ctx)
    ctx.sql_ok("create table docs(id tinyint primary key, content varchar(100), "
               "result varchar(400) AI COLUMN "
               "(AI_COMPLETE('%s', concat('fault-slower tiny: ', content))) "
               "WITH (sync_mode='async', max_retries=1));" % model, db)
    ctx.sql_ok("insert into docs(id,content) values(-128,'tiny-min');", db)
    ctx.wait_value_db(db, "select result='mock:fault-slower tiny: tiny-min' "
                      "from docs where id=-128;", "1", timeout=20)

    ctx.mock.reset()
    ctx.sql_ok("alter table docs retry ai column result "
               "where status='READY' and id=-128;", db)
    ctx.wait_for(lambda: ctx.mock.call_count() == 1, timeout=15,
                 description="TINYINT minimum reaches mock once on retry")
    ctx.wait_for(lambda: int(ctx.task_count(db, "docs")) == 0, timeout=15,
                 description="TINYINT minimum retry task cleanup")
    ctx.eq("TINYINT minimum retry result", ctx.scalar(
        "select result from docs where id=-128;", db),
        "mock:fault-slower tiny: tiny-min")


@harness.scenario(
    "IR-07", "strict_retry",
    "partitioned INT primary key retries and republishes",
    "self-designed(partition-rowkey)", True,
    requirements=[
        "partitioned INT primary keys are formatted as numeric predicates",
        "RETRY republishes the selected row and removes its task",
    ])
def retry_partitioned_int_key(ctx):
    db = ctx.database("ir_partition_int")
    model, _embed = harness._service_pair(ctx)
    ctx.sql_ok("create table docs(id int primary key, content varchar(100), "
               "result varchar(400) AI COLUMN "
               "(AI_COMPLETE('%s', concat('fault-slower int: ', content))) "
               "WITH (sync_mode='async', max_retries=1)) "
               "partition by hash(id) partitions 2;" % model, db)
    ctx.sql_ok("insert into docs(id,content) values(1,'int-key');", db)
    ctx.wait_value_db(db, "select result='mock:fault-slower int: int-key' "
                      "from docs where id=1;", "1", timeout=20)

    ctx.mock.reset()
    ctx.sql_ok("alter table docs retry ai column result "
               "where status='READY' and id=1;", db)
    ctx.wait_for(lambda: ctx.mock.call_count() == 1, timeout=15,
                 description="partitioned INT key reaches mock once on retry")
    ctx.wait_for(lambda: int(ctx.task_count(db, "docs")) == 0, timeout=15,
                 description="partitioned INT retry task cleanup")
    ctx.eq("partitioned INT retry result", ctx.scalar(
        "select result from docs where id=1;", db),
        "mock:fault-slower int: int-key")


@harness.scenario(
    "IR-08", "ddl",
    "offline AI MODIFY remaps catalog and hidden IDs with the new definition",
    "self-designed(offline-modify)", True,
    requirements=[
        "offline MODIFY points catalog column_id at the visible AI result",
        "hidden sibling IDs and definition version follow the replacement table",
        "existing and newly inserted rows use the modified definition",
    ])
def offline_modify_remaps_ai_metadata(ctx):
    db = ctx.database("ir_offline_modify")
    model, _embed = harness._service_pair(ctx)
    ctx.sql_ok("create table docs_offline(id bigint primary key, "
               "content varchar(100), label varchar(400) AI COLUMN "
               "(AI_COMPLETE('%s', concat('offline-v1: ', content))) "
               "WITH (sync_mode='async', max_retries=1));" % model, db)
    ctx.sql_ok("insert into docs_offline(id,content) values(10,'old-row');", db)
    ctx.wait_value_db(db, "select label='mock:offline-v1: old-row' "
                      "from docs_offline where id=10;", "1", timeout=20)

    ctx.sql_ok("alter table docs_offline modify column label varchar(400) "
               "AI COLUMN (AI_COMPLETE('%s', "
               "concat('offline-v2: ', content))) "
               "WITH (sync_mode='async', max_retries=1) AFTER id;" % model, db)
    catalog_ok = ctx.scalar(
        "select count(*) from oceanbase.__all_ai_column a "
        "join oceanbase.__all_table t on t.table_id=a.table_id "
        "join oceanbase.__all_database d on d.database_id=t.database_id "
        "join oceanbase.__all_column r on r.table_id=a.table_id "
        "and r.column_id=a.column_id "
        "join oceanbase.__all_column s on s.table_id=a.table_id "
        "and s.column_id=a.state_column_id "
        "join oceanbase.__all_column q on q.table_id=a.table_id "
        "and q.column_id=a.request_column_id "
        "join oceanbase.__all_column p on p.table_id=a.table_id "
        "and p.column_id=a.result_spec_column_id "
        "where d.database_name='%s' and t.table_name='docs_offline' "
        "and a.column_name='label' and a.definition_version=2 "
        "and a.normalized_expr like '%%offline-v2%%' "
        "and r.column_name='label' and r.is_hidden=0 "
        "and (r.column_flags & 512)=512 "
        "and s.column_name=concat('__ai_state_',a.column_id) "
        "and s.is_hidden=1 and (s.column_flags & 16)=16 "
        "and q.column_name=concat('__ai_request_',a.column_id) "
        "and q.is_hidden=1 and (q.column_flags & 32)=32 "
        "and p.column_name=concat('__ai_spec_',a.column_id) "
        "and p.is_hidden=1 and (p.column_flags & 128)=128;" % db)
    ctx.eq("catalog and hidden IDs follow the reordered result column",
           catalog_ok, "1")
    ctx.eq("existing row receives v2 result", ctx.scalar(
        "select count(*) from docs_offline "
        "where id=10 and label='mock:offline-v2: old-row';", db), "1")

    insert_result = ctx.sql(
        "insert into docs_offline(id,content) values(11,'new-row');", db)
    ctx.check("insert after offline MODIFY succeeds", insert_result.ok,
              insert_result.stderr or insert_result.stdout)
    if insert_result.ok:
        ctx.wait_value_db(db, "select count(*) from docs_offline "
                          "where id=11 and label='mock:offline-v2: new-row';",
                          "1", timeout=20)
    ctx.eq("offline MODIFY tasks cleaned", ctx.task_count(db, "docs_offline"),
           "0")


if __name__ == "__main__":
    sys.exit(harness.main())

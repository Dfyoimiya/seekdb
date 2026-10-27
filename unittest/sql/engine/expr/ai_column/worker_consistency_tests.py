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

"""Focused worker consistency regressions, separate from the DML test runner.

Run with the same isolated instance and Mock settings as run_ai_column_tests.py:
  python3 unittest/sql/engine/expr/ai_column/worker_consistency_tests.py \
    --host 127.0.0.1 --port 3894 --mock-port 19130 --expect-feature \
    --filter WCS-01
"""
import sys

import run_ai_column_tests as harness


@harness.scenario(
    "WCS-01", "worker",
    "mixed success and retry remains invisible; terminal sibling is reused",
    "self-designed(worker-consistency)", True,
    requirements=[
        "a successful sibling is not published while another column can retry",
        "the successful sibling is not called again when only its sibling retries",
        "the group becomes visible only as final READY/FAILED terminal results",
    ])
def mixed_success_retry_is_atomic(ctx):
    db = ctx.database("wcs_atomic_retry")
    model = ctx.new_name("wcs_complete")
    ctx.create_model(model, "completion", "mock-complete")
    endpoint = ctx.new_name("wcs_complete_ep")
    ctx.create_endpoint(endpoint, model, "/v1/chat/completions", "mock-complete")
    ctx.sql_ok("""
        create table docs(
          id bigint primary key,
          content varchar(200),
          tags json AI COLUMN (
            AI_COMPLETE('%s', concat('Classify: ', content))
          ) WITH (sync_mode='async', max_retries=2),
          score bigint AI COLUMN (
            AI_COMPLETE('%s', concat('retry-once Score: ', content))
          ) WITH (sync_mode='async', max_retries=2)
        );""" % (model, model), db)

    ctx.mock.reset()
    ctx.sql_ok("insert into docs(id, content) values(1,'atomic-retry');", db)

    def retry_staged():
        return int(ctx.task_count(
            db, "docs", "task.state = 3 and task.retry_count = 1")) > 0

    ctx.wait_for(retry_staged, timeout=20,
                 description="one group member enters retry wait")
    partial_count = ctx.scalar(
        "select ifnull((tags is not null) + (score is not null),0) "
        "from docs where id=1;", db)
    ctx.eq("no successful sibling visible during retry", partial_count, "0")

    ctx.wait_value_db(db,
        "select count(*) from docs where tags is not null and score = 7;",
        "1", timeout=40)
    ctx.eq("group tasks removed", ctx.task_count(db, "docs"), "0")
    ctx.eq("retrying column called twice and cached sibling once",
           ctx.mock.call_count(), 3)
    ctx.mock.assert_("retry-once")
    ctx.mock.assert_("distinct-inputs", 2)


@harness.scenario(
    "WCS-02", "worker",
    "SQL NULL staging remains terminal while a sibling retries",
    "self-designed(worker-consistency)", True,
    requirements=[
        "NULL input is staged without an upstream request",
        "the NULL sibling remains cached while a sibling retries",
        "the complete group is eventually published and removed",
    ])
def null_input_is_terminal(ctx):
    db = ctx.database("wcs_null_input")
    model = ctx.new_name("wcs_null")
    ctx.create_model(model, "completion", "mock-complete")
    ctx.create_endpoint(ctx.new_name("wcs_null_ep"), model,
                        "/v1/chat/completions", "mock-complete")
    ctx.sql_ok("""
        create table docs(
          id bigint primary key,
          content varchar(200),
          result varchar(400) AI COLUMN (AI_COMPLETE('%s', cast(NULL as char)))
            WITH (sync_mode='async', max_retries=1),
          score varchar(400) AI COLUMN (AI_COMPLETE('%s', concat('retry-once ', content)))
            WITH (sync_mode='async', max_retries=1)
        );""" % (model, model), db)
    ctx.mock.reset()
    ctx.sql_ok("insert into docs(id, content) values(1, 'null-sibling');", db)
    ctx.wait_for(lambda: int(ctx.task_count(
        db, "docs", "task.state = 3 and task.retry_count = 1")) > 0,
        timeout=20, description="non-NULL sibling entered retry wait")
    ctx.eq("NULL sibling has no published partial state", ctx.scalar(
        "select result is null from docs where id=1;", db), "1")
    ctx.wait_value_db(db, "select score = 'mock:retry-once null-sibling' "
                      "and result is null from docs where id=1;", "1", timeout=40)
    ctx.eq("terminal task removed", ctx.task_count(db, "docs"), "0")
    ctx.eq("only retrying sibling reaches model", ctx.mock.call_count(), 2)


if __name__ == "__main__":
    sys.exit(harness.main())

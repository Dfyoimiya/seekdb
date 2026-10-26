-- sddctx 存储层 · seekdb / OceanBase 版（MySQL 协议，8.x 前语法兼容）
-- 用法：SDDCTX_DB_BACKEND=seekdb python -m sddctx init --reset
-- 连接参数见 sddctx.config.json 的 db.seekdb（host/port/user/password/database）。
-- 与 schema_sqlite.sql 等价；embedding 用 LONGTEXT 存 JSON，相似度在进程内计算。
--
-- 如需改成 seekdb 原生向量检索，可把 embedding 换成 `VECTOR(256)` 并加向量索引，
-- 再用 COSINE_DISTANCE 走 SQL 排序（README「扩展点 E2」有说明，当前交付未启用）。

CREATE TABLE IF NOT EXISTS spec_item (
    id           VARCHAR(191) NOT NULL PRIMARY KEY,
    spec_id      VARCHAR(64)  NOT NULL,
    version      INT          NOT NULL,
    title        VARCHAR(255) NOT NULL,
    statement    LONGTEXT     NOT NULL,
    status       VARCHAR(32)  NOT NULL,
    module       VARCHAR(64)  NULL,
    tags         VARCHAR(255) NULL,
    supersedes   VARCHAR(191) NULL,
    source_path  VARCHAR(255) NOT NULL,
    source_line  INT          NOT NULL,
    updated      VARCHAR(32)  NULL,
    embedding    LONGTEXT     NULL,
    KEY idx_spec_status (status),
    KEY idx_spec_module (module)
) DEFAULT CHARSET = utf8mb4;

CREATE TABLE IF NOT EXISTS code_symbol (
    id           VARCHAR(191) NOT NULL PRIMARY KEY,
    file         VARCHAR(255) NOT NULL,
    symbol       VARCHAR(191) NOT NULL,
    kind         VARCHAR(32)  NOT NULL,
    lineno       INT          NOT NULL,
    end_lineno   INT          NULL,
    doc          LONGTEXT     NULL,
    module       VARCHAR(64)  NULL,
    embedding    LONGTEXT     NULL,
    KEY idx_sym_module (module)
) DEFAULT CHARSET = utf8mb4;

CREATE TABLE IF NOT EXISTS test_case (
    id           VARCHAR(191) NOT NULL PRIMARY KEY,
    file         VARCHAR(255) NOT NULL,
    nodeid       VARCHAR(255) NOT NULL,
    name         VARCHAR(191) NOT NULL,
    kind         VARCHAR(32)  NOT NULL,
    lineno       INT          NOT NULL,
    doc          LONGTEXT     NULL,
    module       VARCHAR(64)  NULL,
    covers       VARCHAR(255) NULL,
    embedding    LONGTEXT     NULL,
    KEY idx_test_kind (kind)
) DEFAULT CHARSET = utf8mb4;

CREATE TABLE IF NOT EXISTS task_state (
    task_id      VARCHAR(191) NOT NULL PRIMARY KEY,
    revision     INT          NOT NULL,
    record       LONGTEXT     NOT NULL,
    updated      VARCHAR(32)  NOT NULL,
    source       VARCHAR(64)  NOT NULL
) DEFAULT CHARSET = utf8mb4;

CREATE TABLE IF NOT EXISTS import_run (
    run_id       VARCHAR(191) NOT NULL PRIMARY KEY,
    imported_at  VARCHAR(32)  NOT NULL,
    spec_dir     VARCHAR(255) NULL,
    project_root VARCHAR(255) NULL,
    spec_count   INT          NULL,
    symbol_count INT          NULL,
    test_count   INT          NULL,
    note         VARCHAR(255) NULL
) DEFAULT CHARSET = utf8mb4;

-- sddctx 存储层 · SQLite 版（默认后端，零依赖）
-- 与 schema_seekdb.sql 逻辑等价，差异仅在列类型：VARCHAR/TEXT 对应 sqlite 的 TEXT，
-- embedding 以 JSON 文本存（相似度在进程内计算，见 README「已知限制」）。

CREATE TABLE IF NOT EXISTS spec_item (
    id           TEXT PRIMARY KEY,   -- 形如 SPEC-EXPORT@2#REQ-EXPORT-002
    spec_id      TEXT NOT NULL,      -- 形如 SPEC-EXPORT
    version      INTEGER NOT NULL,   -- 规格版本号
    title        TEXT NOT NULL,
    statement    TEXT NOT NULL,      -- 需求正文（含"必须/不得"等约束句）
    status       TEXT NOT NULL,      -- active | deprecated | superseded
    module       TEXT,               -- 模块分区键，用于标量过滤
    tags         TEXT,               -- 逗号分隔关键词
    supersedes   TEXT,               -- 被本条取代的旧条目 id
    source_path  TEXT NOT NULL,      -- 相对 project root
    source_line  INTEGER NOT NULL,
    updated      TEXT,
    embedding    TEXT
);

CREATE TABLE IF NOT EXISTS code_symbol (
    id           TEXT PRIMARY KEY,   -- 形如 app/orders/export.py:42:export_orders
    file         TEXT NOT NULL,
    symbol       TEXT NOT NULL,
    kind         TEXT NOT NULL,      -- function | class | method | module
    lineno       INTEGER NOT NULL,
    end_lineno   INTEGER,
    doc          TEXT,
    module       TEXT,
    embedding    TEXT
);

CREATE TABLE IF NOT EXISTS test_case (
    id           TEXT PRIMARY KEY,   -- pytest nodeid，可直接 `pytest <nodeid>` 复跑
    file         TEXT NOT NULL,
    nodeid       TEXT NOT NULL,
    name         TEXT NOT NULL,
    kind         TEXT NOT NULL,      -- target | regression
    lineno       INTEGER NOT NULL,
    doc          TEXT,
    module       TEXT,
    covers       TEXT,               -- 覆盖的规格条目 id，逗号分隔
    embedding    TEXT
);

CREATE TABLE IF NOT EXISTS task_state (
    task_id      TEXT PRIMARY KEY,
    revision     INTEGER NOT NULL,
    record       TEXT NOT NULL,      -- JSON：done/todo/verifications/commit...
    updated      TEXT NOT NULL,
    source       TEXT NOT NULL       -- 本次写入由哪个入口触发
);

CREATE TABLE IF NOT EXISTS import_run (
    run_id       TEXT PRIMARY KEY,
    imported_at  TEXT NOT NULL,
    spec_dir     TEXT,
    project_root TEXT,
    spec_count   INTEGER,
    symbol_count INTEGER,
    test_count   INTEGER,
    note         TEXT
);

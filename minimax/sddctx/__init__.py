"""sddctx —— 面向持续演进的 SDD 工程上下文模块。

对外入口：
    python -m sddctx <subcommand> [...]
核心只依赖 Python 3.11 标准库；seekdb / PowerContext / MiniMax 均为可插拔后端。
"""

__version__ = "0.1.0"
__all__ = ["__version__"]

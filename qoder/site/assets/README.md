# site/assets

站点用到的演示截图放这里（文件名固定，`index.html` 里已经引用）：

| 文件名 | 内容 | 怎么生成 |
| --- | --- | --- |
| `screenshot-card.png` | 本地 Web 界面的开工卡片（左列课题 / 中间卡片 / 右列记一条） | 跑起 `python app/cli.py web --port 8020` 后截全窗口 |
| `screenshot-duplicate.png` | 重复写入被拦下的提示（显示相似度与已存在原文） | 在右侧表单重复提交一条已存在的结论后截图 |

可选补充：

- `qoder-dev-1.png` / `qoder-dev-2.png`：Qoder 里的开发对话截图（站点「Qoder 在项目里做了什么」区块可按需插入）；
- `demo.gif` / `demo.mp4`：一段 30–60 秒录屏，比静态图更有说服力。

自动截图（有 Playwright 的机器）：

```bash
python scripts/capture_screenshots.py --url http://127.0.0.1:8020
```

截图缺失时页面会显示带虚线边框的占位块（`onerror` 兜底），不会出现破图。
截图里不要出现真实 token、邮箱、手机号。

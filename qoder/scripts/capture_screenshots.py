"""用 Playwright 给本地 Web 界面截图，产物直接给站点的「演示截图」用。

前置：
  1. PowerContext Server 在跑（powercontext server run）
  2. RelayNote Web 在跑（python app/cli.py web --port 8020）
  3. 装了 playwright：pip install playwright && playwright install chromium

用法：
  python scripts/capture_screenshots.py --url http://127.0.0.1:8020
  （输出到 site/assets/）
"""

from __future__ import annotations

import argparse
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
SITE_ASSETS = HERE.parent / "site" / "assets"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--url", default="http://127.0.0.1:8020")
    parser.add_argument("--out", default=str(SITE_ASSETS))
    args = parser.parse_args()

    from playwright.sync_api import sync_playwright

    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)

    with sync_playwright() as playwright:
        browser = playwright.chromium.launch()
        page = browser.new_page(viewport={"width": 1500, "height": 980}, device_scale_factor=2)
        page.goto(args.url, wait_until="networkidle")
        page.wait_for_selector(".card, .card-empty", timeout=20000)
        time.sleep(1.2)
        card_path = out_dir / "screenshot-card.png"
        page.screenshot(path=str(card_path), full_page=True)
        print(f"已截图：{card_path}")

        # 视图 2：模拟重复写入被拦下的提示
        page.fill("#title", "不要再尝试在 Windows 上编译 seekdb 二进制")
        page.click("#add-form button[type=submit]")
        page.wait_for_selector(".add-result.dup", timeout=15000)
        time.sleep(0.6)
        dup_path = out_dir / "screenshot-duplicate.png"
        page.screenshot(path=str(dup_path), full_page=True)
        print(f"已截图：{dup_path}")

        browser.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""Build real AI helper gtests using the configured seekdb compiler/link flags.

Run inside the configured Linux build container AFTER current production static
libraries have been built. This does not change the production build graph:
  python3.11 unittest/sql/engine/expr/run_ai_unit_tests.py --build-dir build_sanity
Use --compile-only for early test-TU checks; then --skip-compile --output-dir DIR
to link/run the same objects once the production build finishes.
"""
import argparse
import json
from pathlib import Path
import shlex
import subprocess
import tempfile


def without_outputs(argv):
    result, index = [], 0
    while index < len(argv):
        arg = argv[index]
        if arg in ("-o", "-MF", "-MT", "-MQ"):
            index += 2
        elif arg in ("-c", "-MD", "-MMD", "-MP"):
            index += 1
        else:
            result.append(arg)
            index += 1
    return result


def main():
    root = Path(__file__).resolve().parents[4]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=root / "build_sanity")
    parser.add_argument("--output-dir", type=Path)
    parser.add_argument("--compile-only", action="store_true")
    parser.add_argument("--skip-compile", action="store_true")
    parser.add_argument("--gtest-filter", default="*")
    parser.add_argument("sources", nargs="*", type=Path)
    args = parser.parse_args()
    build = args.build_dir.resolve()
    output = (args.output_dir or Path(tempfile.mkdtemp(prefix="seekdb-ai-unit-"))).resolve()
    output.mkdir(parents=True, exist_ok=True)
    print("Test artifacts: " + str(output), flush=True)
    entries = json.loads((build / "compile_commands.json").read_text())
    entries = [e for e in entries if "unity_ob_sql_ob_sql_engine_expr_15_c___cxx.cxx" in e["file"]]
    if len(entries) != 1:
        raise RuntimeError("Expected exactly one AI expression Unity compile command")
    entry = entries[0]
    argv = shlex.split(entry["command"])
    source = argv[argv.index("-c") + 1]
    flags = [x for x in without_outputs(argv) if x != source]
    sources = args.sources or [root / "unittest/sql/engine/expr/test_ob_openai_utils.cpp",
                               root / "unittest/sql/engine/expr/ob_expr_ai_prompt_test.cpp"]
    objects = []
    for source in sources:
        source = source.resolve()
        obj = output / (source.stem + ".o")
        objects.append(str(obj))
        if not args.skip_compile:
            print("Compiling " + source.name, flush=True)
            subprocess.run(flags + ["-c", str(source), "-o", str(obj)], cwd=entry["directory"], check=True)
        elif not obj.is_file():
            raise RuntimeError("Missing compiled test object " + str(obj))
    if args.compile_only:
        return 0
    link_dir = build / "src/observer"
    link = shlex.split((link_dir / "CMakeFiles/seekdb.dir/link.txt").read_text())
    main_obj = "CMakeFiles/ob_main.dir/main.cpp.o"
    if link.count(main_obj) != 1:
        raise RuntimeError("Cannot identify the production main object safely")
    link.remove(main_obj)
    destination = link.index("-o") + 1
    executable = output / "ai_helper_tests"
    link[destination] = str(executable)
    gtest = root / "deps/3rd/usr/local/oceanbase/deps/devel/lib"
    archives = [gtest / "libgtest_main.a", gtest / "libgtest.a"]
    for archive in archives:
        if not archive.is_file():
            raise RuntimeError("Missing bundled gtest archive " + str(archive))
    link[destination + 1:destination + 1] = objects + list(map(str, archives))
    print("Linking helper tests against configured production libraries", flush=True)
    subprocess.run(link, cwd=link_dir, check=True)
    print("Running actual helper tests", flush=True)
    return subprocess.run([str(executable), "--gtest_filter=" + args.gtest_filter], cwd=output).returncode


if __name__ == "__main__":
    raise SystemExit(main())

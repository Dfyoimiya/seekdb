#!/usr/bin/env python3
"""Build and run FTS GTests against the configured seekdb production libraries.

Run on Linux from a configured build directory after rebuilding the affected
production library, for example:

  python3 unittest/storage/fts/run_fts_unit_tests.py --build-dir build_sanity

The runner reuses the production FTS compile flags and the seekdb link command;
it does not provide substitute implementations for production dependencies.
All generated objects and the test executable go to a temporary directory by
default. Use --compile-only to check test translation units before the
production library is ready.
"""
import argparse
import json
from pathlib import Path
import shlex
import subprocess
import tempfile


FTS_UNITY_SOURCE = "unity_ob_storage_ob_storage_fts_0_c___cxx.cxx"
MAIN_OBJECT = "CMakeFiles/ob_main.dir/main.cpp.o"


def without_outputs(argv):
    result = []
    index = 0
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
    root = Path(__file__).resolve().parents[3]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=root / "build_sanity")
    parser.add_argument("--output-dir", type=Path)
    parser.add_argument("--compile-only", action="store_true")
    parser.add_argument("--skip-compile", action="store_true")
    parser.add_argument("--gtest-filter", default="*")
    parser.add_argument("sources", nargs="*", type=Path)
    args = parser.parse_args()

    build = args.build_dir.resolve()
    output = (args.output_dir or Path(tempfile.mkdtemp(prefix="seekdb-fts-unit-"))).resolve()
    output.mkdir(parents=True, exist_ok=True)
    print("Test artifacts: " + str(output), flush=True)

    compile_db = build / "compile_commands.json"
    if not compile_db.is_file():
        raise RuntimeError("Missing configured compile database: " + str(compile_db))
    entries = json.loads(compile_db.read_text())
    entries = [entry for entry in entries if FTS_UNITY_SOURCE in entry["file"]]
    if len(entries) != 1:
        raise RuntimeError("Expected one production FTS Unity compile command; found " + str(len(entries)))
    entry = entries[0]
    argv = shlex.split(entry["command"])
    source_arg = argv[argv.index("-c") + 1]
    flags = [arg for arg in without_outputs(argv) if arg != source_arg]

    sources = args.sources or sorted((root / "unittest/storage/fts").glob("test_*.cpp"))
    if not sources:
        raise RuntimeError("No unittest/storage/fts/test_*.cpp sources found")
    objects = []
    for source in sources:
        source = source.resolve()
        if not source.is_file():
            raise RuntimeError("Missing test source: " + str(source))
        obj = output / (source.stem + ".o")
        objects.append(str(obj))
        if not args.skip_compile:
            print("Compiling " + source.name, flush=True)
            subprocess.run(flags + ["-c", str(source), "-o", str(obj)],
                           cwd=entry["directory"], check=True)
        elif not obj.is_file():
            raise RuntimeError("Missing compiled test object: " + str(obj))

    if args.compile_only:
        return 0

    link_dir = build / "src/observer"
    link_file = link_dir / "CMakeFiles/seekdb.dir/link.txt"
    if not link_file.is_file():
        raise RuntimeError("Missing configured production link command: " + str(link_file))
    link = shlex.split(link_file.read_text())
    if link.count(MAIN_OBJECT) != 1:
        raise RuntimeError("Cannot safely identify the production main object in " + str(link_file))
    link.remove(MAIN_OBJECT)
    destination = link.index("-o") + 1
    executable = output / "fts_unit_tests"
    link[destination] = str(executable)

    gtest_dir = root / "deps/3rd/usr/local/oceanbase/deps/devel/lib"
    archives = [gtest_dir / "libgtest_main.a", gtest_dir / "libgtest.a"]
    for archive in archives:
        if not archive.is_file():
            raise RuntimeError("Missing bundled Google Test archive: " + str(archive))
    link[destination + 1:destination + 1] = objects + [str(path) for path in archives]

    print("Linking FTS tests against configured production objects and libraries", flush=True)
    subprocess.run(link, cwd=link_dir, check=True)
    print("Running FTS unit tests", flush=True)
    return subprocess.run([str(executable), "--gtest_filter=" + args.gtest_filter],
                          cwd=output).returncode


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""Exercise the C13 quota detector against a small synthetic cgroup tree.

This extracts the real detector, substitutes only file reads, and compiles it
without ROCm. A failing case is evidence of a quota-selection defect, not a GPU
performance measurement. No source file is changed.
"""

import argparse
import pathlib
import shutil
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bridge", type=pathlib.Path)
    args = parser.parse_args()
    source = args.bridge.read_text()
    begin = source.index("static int ob_c13_read_first_num")
    end = source.index("static int ob_c13_effective_cpus", begin)
    detector = source[begin:end]
    compiler = shutil.which("clang++") or shutil.which("c++")
    if compiler is None:
        parser.error("a C++17 compiler is required")
    fixture = r'''
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
static std::map<std::string, std::string> fixture_files;
static FILE *fixture_fopen(const char *path, const char *) {
  auto it = fixture_files.find(path);
  if (it == fixture_files.end()) return nullptr;
  FILE *f = tmpfile();
  if (f != nullptr) { fputs(it->second.c_str(), f); rewind(f); }
  return f;
}
#define fopen fixture_fopen
'''
    cases = r'''
#undef fopen
int main() {
  int failures = 0;
  fixture_files["/proc/self/cgroup"] = "0::/parent/child\n";
  fixture_files["/sys/fs/cgroup/parent/child/cpu.max"] = "2400000 100000\n";
  fixture_files["/sys/fs/cgroup/parent/cpu.max"] = "800000 100000\n";
  fixture_files["/sys/fs/cgroup/cpu.max"] = "6400000 100000\n";
  int actual = ob_c13_quota_cores();
  printf("finite child=24, parent=8, root=64: actual=%d expected=8\n", actual);
  failures += actual != 8;
  fixture_files["/sys/fs/cgroup/parent/child/cpu.max"] = "max 100000\n";
  actual = ob_c13_quota_cores();
  printf("unlimited child, parent=8, root=64: actual=%d expected=8\n", actual);
  failures += actual != 8;
  fixture_files.clear();
  fixture_files["/proc/self/cgroup"] = "0::/\n";
  fixture_files["/sys/fs/cgroup/cpu.max"] = "1600000 100000\n";
  actual = ob_c13_quota_cores();
  printf("root quota=16: actual=%d expected=16\n", actual);
  failures += actual != 16;
  printf("failures=%d\n", failures);
  return failures ? 1 : 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="amd-cgroup-check-") as temp:
        folder = pathlib.Path(temp)
        cpp = folder / "quota.cpp"
        binary = folder / "quota-check"
        cpp.write_text(fixture + detector + cases)
        subprocess.run([compiler, "-std=c++17", "-O2", str(cpp), "-o", str(binary)], check=True)
        return subprocess.run([str(binary)], check=False).returncode


if __name__ == "__main__":
    raise SystemExit(main())

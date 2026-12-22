#!/usr/bin/env python3
"""Migrates a small C++ project step by step, and builds it after each one.

    python3 Tests/run_migration.py --cxxe path/to/installed/cxxe

A project must keep building whichever files were migrated first: sources or
headers, with CMake or with `cxxe build`. The CMake folder is expected next to
cxxe, as `cmake --install` puts it.
"""
import argparse
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

FILES = {
    "include/shop/item.hpp": '#pragma once\n#include <string>\n#include "money.h"\nnamespace shop {\n'
                             'struct Item { std::string name; Money price; };\nint total(const Item* items, int count, int discount = 0);\n}\n',
    "include/shop/money.h": "#ifndef MONEY_H\n#define MONEY_H\nstruct Money { int cents; };\n#endif\n",
    # named like a standard header: must not hide it
    "src/string.h": "#error this is not <string.h>\n",
    "src/detail.h": "#pragma once\ninline int apply(int sum, int discount) { return sum - discount; }\n",
    "src/item.cpp": '#include "shop/item.hpp"\n#include "detail.h"\n#include <string.h>\n'
                    "int shop::total(const Item* items, int count, int discount) {\n    int sum = 0;\n"
                    "    for (int i = 0; i < count; ++i) sum += items[i].price.cents;\n    return apply(sum, discount);\n}\n",
    "app/report.hpp": "#pragma once\nvoid report(int cents);\n",
    "app/report.cc": '#include "report.hpp"\n#include "shop/item.hpp"\n#include <cstdio>\nvoid report(int cents) { std::printf("%d\\n", cents); }\n',
    "app/main.cpp": '#include "shop/item.hpp"\n#include "report.hpp"\nint main() {\n    shop::Item items[2] = {{"a", {5}}, {"b", {7}}};\n'
                    "    report(shop::total(items, 2, 2));\n    return shop::total(items, 2, 2) == 10 ? 0 : 1;\n}\n",
    "CMakeLists.txt": "cmake_minimum_required(VERSION 3.21)\nproject(Shop LANGUAGES CXX)\nset(CMAKE_CXX_STANDARD 20)\n"
                      'list(APPEND CMAKE_MODULE_PATH "@CMAKE@")\ninclude(CXXE)\n'
                      "add_library(shop STATIC src/item.cpp)\ntarget_include_directories(shop PUBLIC include)\n"
                      "add_executable(app app/main.cpp ${CMAKE_CURRENT_SOURCE_DIR}/app/report.cc)\ntarget_link_libraries(app PRIVATE shop)\n"
                      "cxxe_enable(shop)\ncxxe_enable(app)\n",
}
STEPS = [
    [],
    ["src"],
    ["app"],
    ["src", "app"],
    ["include/shop/item.hpp"],
    ["include/shop/money.h"],
    ["app/report.hpp", "src/detail.h", "include/shop/item.hpp"],
    ["src", "app", "include/shop/item.hpp", "include/shop/money.h", "app/report.hpp", "src/detail.h"],
]
EXE = ".exe" if os.name == "nt" else ""


def run(command, cwd):
    done = subprocess.run([str(c) for c in command], cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, encoding="utf-8", errors="replace")
    if done.returncode:
        lines = [line for line in done.stdout.splitlines() if "rror" in line] or done.stdout.splitlines()
        raise RuntimeError(f"{pathlib.Path(str(command[0])).name}: " + "\n    ".join(lines[:6]))
    return done.stdout


def check(cxxe, step, with_cmake, root):
    for name, text in FILES.items():
        if name == "src/string.h" and with_cmake and os.name == "nt":
            continue  # Visual C++ has no -iquote: see _cxxe_quote_directories
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text.replace("@CMAKE@", (cxxe.parent / "CMake").as_posix()), encoding="utf-8")
    if step:
        run([cxxe, "-I", "include", "migrate", *step], root)
    if with_cmake:
        run(["cmake", "-B", "build", f"-DCXXE_EXECUTABLE={cxxe.as_posix()}"], root)
        run(["cmake", "--build", "build", "--config", "Release"], root)
        program = next(p for p in root.glob(f"build/**/app{EXE}") if p.is_file())
    else:
        sources = [p.relative_to(root).as_posix() for p in sorted(root.glob("*/*")) if p.suffix in (".cpp", ".cc", ".cppe")]
        run([cxxe, "-Iinclude", "build", *sources, "-o", "program" + EXE], root)
        program = root / ("program" + EXE)
    run([program], root)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cxxe", required=True)
    parser.add_argument("--cmake-only", action="store_true", help="skip `cxxe build`, which needs g++ or clang++")
    options = parser.parse_args()
    cxxe = pathlib.Path(options.cxxe).resolve()
    failed = 0
    for step in STEPS:
        for with_cmake in [True] if options.cmake_only else [True, False]:
            name = f"{'CMake' if with_cmake else 'cxxe build'}, migrated: {' '.join(step) or 'nothing'}"
            root = pathlib.Path(tempfile.mkdtemp(prefix="cxxe-migration-")).resolve()
            try:
                check(cxxe, step, with_cmake, root)
                print("ok   " + name, flush=True)
            except RuntimeError as error:
                failed += 1
                print(f"FAIL {name}\n    {error}", flush=True)
                if os.environ.get("GITHUB_ACTIONS"):
                    print(f"::error title=Migration::{name}%0A" + str(error).replace("%", "%25").replace("\n", "%0A"), flush=True)
            shutil.rmtree(root, ignore_errors=True)
    print(f"== {failed} failure(s)")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()

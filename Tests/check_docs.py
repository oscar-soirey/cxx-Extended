#!/usr/bin/env python3
"""Compiles and runs the C++ examples of the documentation.

    python3 Tests/check_docs.py --cxxe path/to/cxxe [file.md...]

Every ```cpp block must work. The standard headers it needs are added. Words
after `cpp` on the opening line change how the block is used:

    ```cpp           a program, or declarations when there is no main()
    ```cpp body      statements: they are placed in main()
    ```cpp error     cxxe must reject it
    ```cpp skip      not checked

When a program contains comments such as `// prints 42`, its output must be
exactly those lines.
"""
import argparse
import concurrent.futures
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
FILES = ["README.md", "docs/features.md", "docs/specification.md", "docs/migration.md", "docs/stdlib.md", "skills/cxx-extended/SKILL.md"]
HEADERS = """algorithm any cmath cstdio filesystem functional iostream map memory optional
set stdexcept string string_view utility variant vector""".split()
BLOCK = re.compile(r"^```cpp([^\n]*)\n(.*?)^```", re.M | re.S)


def check(cxxe, name, kind, code, work):
    """Returns an error message, or None."""
    program = code
    if kind == "body":
        program = "int main() {\n" + code + "}\n"
    elif kind != "error" and not re.search(r"\bmain\s*\(", code):
        program += "int main() {}\n"
    source = work / (re.sub(r"\W", "_", name) + ".cppe")
    source.write_text("".join(f"#include <{h}>\n" for h in HEADERS) + f'#line 1 "{name}"\n' + program, encoding="utf-8")
    command = [cxxe, "check" if kind == "error" else "run", source]
    done = subprocess.run(command, cwd=work, stdout=subprocess.PIPE, stderr=subprocess.PIPE, encoding="utf-8", errors="replace")
    if kind == "error":
        return None if done.returncode == 1 else "cxxe should reject this example"
    if done.returncode or "warning:" in done.stderr:
        return "\n    ".join((done.stderr or f"exit code {done.returncode}").splitlines()[:6])
    expected = [line.strip() for line in re.findall(r"// prints (.*)", code)]
    printed = [line.strip() for line in done.stdout.splitlines()]
    if expected and expected != printed:
        return f"expected {expected}\n    printed  {printed}"
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cxxe", default=shutil.which("cxxe"))
    parser.add_argument("files", nargs="*", default=FILES)
    options = parser.parse_args()
    if not options.cxxe:
        parser.error("cxxe not found: use --cxxe")
    cxxe = str(pathlib.Path(options.cxxe).resolve())

    checked = failed = 0
    with tempfile.TemporaryDirectory(prefix="cxxe-docs-") as work, concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
        futures = {}
        for file in options.files:
            text = (ROOT / file).read_text(encoding="utf-8")
            for block in BLOCK.finditer(text):
                kind = block[1].strip()
                name = f"{file}:{text.count(chr(10), 0, block.start()) + 2}"
                if kind != "skip":
                    futures[pool.submit(check, cxxe, name, kind, block[2], pathlib.Path(work))] = name
        for future in concurrent.futures.as_completed(futures):
            checked += 1
            error = future.result()
            if error:
                failed += 1
                print(f"FAIL {futures[future]}\n    {error}", flush=True)
                if os.environ.get("GITHUB_ACTIONS"):
                    print("::error title=" + futures[future].replace(":", " line ") + "::" + error.replace("%", "%25").replace("\n", "%0A"), flush=True)
    print(f"== {checked - failed} examples passed, {failed} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()

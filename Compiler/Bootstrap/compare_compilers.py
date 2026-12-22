#!/usr/bin/env python3
"""Checks that two builds of cxxe behave alike.

    python3 compare_compilers.py path/to/cxxe path/to/cxxe-bootstrap

Every C++Extended file of the repository, the sources of the bootstrap
included, goes through both: same C++, same errors, same intermediate
representation, same runtime.
"""
import pathlib
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCES = ROOT / "Compiler" / "Src"


def run(compiler, *arguments):
    done = subprocess.run([compiler, "-I", str(SOURCES), *map(str, arguments)], capture_output=True, timeout=120)
    return done.returncode, done.stdout, done.stderr


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    compilers = [str(pathlib.Path(p).resolve()) for p in sys.argv[1:]]
    files = sorted(p for p in ROOT.rglob("*") if p.suffix in {".cppe", ".hppe", ".he"} and "build" not in str(p.relative_to(ROOT)).lower())
    checks = [("translate", p, "-") for p in files]
    checks += [("runtime", *a) for a in ([], ["--help"], ["header", "-"], ["source", "-"], ["export"], ["header"], ["header", ""], ["unknown"], ["header", "/nowhere/x"])]
    failures = 0
    with tempfile.TemporaryDirectory() as folder:
        for path in files:
            # the file of the intermediate representation, then its text
            ir = pathlib.Path(folder) / "x.cpir"
            if run(compilers[0], "parse", path, ir)[0] == 0:
                checks.append(("dump", path))
        for check in checks:
            if check[0] == "dump":
                results = []
                for compiler in compilers:
                    run(compiler, "parse", check[1], ir)
                    results.append((ir.read_bytes(), run(compiler, "dump", ir)))
            else:
                results = [run(compiler, *check) for compiler in compilers]
            if results[0] != results[1]:
                failures += 1
                print("DIFFERENT:", *check)
    print(f"== {len(checks)} commands compared on {len(files)} files, {failures} different")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()

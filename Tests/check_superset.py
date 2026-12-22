#!/usr/bin/env python3
"""Checks that plain C++ goes through cxxe byte for byte.

    python3 Tests/check_superset.py --cxxe path/to/cxxe /usr/include/c++ ~/src/fmt ...

Every header and source found in the given files and folders is translated.
"""
import argparse
import concurrent.futures
import pathlib
import subprocess
import sys

EXTENSIONS = {".h", ".hh", ".hpp", ".hxx", ".cc", ".cpp", ".cxx", ".inl", ".tcc"}

# C++ that has another meaning in C++Extended: `f(x = 1)` where x is both a
# variable and a parameter of f is a named argument (write `f((x = 1))`).
KNOWN = {"format"}


def is_cpp(path):
    # standard headers have no extension
    return path.is_file() and (path.suffix in EXTENSIONS or (not path.suffix and "c++" in path.parts))


def check(cxxe, path):
    try:
        done = subprocess.run([cxxe, "translate", str(path), "-"], capture_output=True, timeout=60)
    except subprocess.TimeoutExpired:
        return "timeout"
    if done.returncode:
        return (done.stderr.decode("utf-8", "replace").strip().splitlines() or [f"exit code {done.returncode}"])[-1]
    source = path.read_bytes()
    if done.stdout.replace(b"\r\n", b"\n") != source.replace(b"\r\n", b"\n"):
        return "modified"
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cxxe", required=True)
    parser.add_argument("paths", nargs="+", type=pathlib.Path)
    options = parser.parse_args()
    files = []
    for path in options.paths:
        files += [path] if path.is_file() else [p for p in path.rglob("*") if is_cpp(p)]
    failed = 0
    with concurrent.futures.ThreadPoolExecutor() as pool:
        for path, problem in zip(files, pool.map(lambda p: check(options.cxxe, p), files)):
            if problem and path.name not in KNOWN:
                failed += 1
                print(f"FAIL {path}: {problem}")
    print(f"== {len(files) - failed} unchanged, {failed} failed")
    sys.exit(1 if failed or not files else 0)


if __name__ == "__main__":
    main()

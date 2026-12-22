#!/usr/bin/env python3
"""Test suite of the cxxe compiler.

    python3 Tests/run_tests.py --cxxe path/to/cxxe [filter...]

Each program is translated by cxxe, compiled with the C++ compiler, linked with
the runtime and executed (exit code 0 expected). Folders:

    Language/   one file per language feature
    Library/    one file per stde header
    SelfHost/, v0.2/examples/   older programs
    SelfHost/Multi/   programs made of several files and .hppe headers
    Errors/     programs cxxe must reject: `// error: text` marks the line and
                the expected message
    ../Examples/  the examples of the documentation
    Superset/   plain C++ that must come out byte for byte

Options: --cxx (default $CXX, g++), --std (default c++20), --sanitize.
MSVC is supported when the C++ compiler is called cl.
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

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent
EXE = ".exe" if os.name == "nt" else ""
EXPECTED_EXIT = {"cpp_regression": 27}
NEEDS_CXX20 = {"Modern"}


class Failure(Exception):
    pass


def run(command, cwd, timeout=300):
    try:
        done = subprocess.run([str(c) for c in command], cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    except subprocess.TimeoutExpired:
        raise Failure(f"timeout: {command[0]}")
    return done.returncode, done.stdout.decode("utf-8", "replace")


def excerpt(text, pattern="error"):
    lines = [line for line in text.splitlines() if pattern in line] or text.splitlines()
    return "\n    ".join(lines[:4])


class Suite:
    def __init__(self, options, work):
        self.cxxe = pathlib.Path(options.cxxe).resolve()
        self.cxx = options.cxx
        self.std = options.std
        self.sanitize = options.sanitize
        self.msvc = pathlib.Path(options.cxx).stem.lower() == "cl"
        self.work = work
        self.runtime = work / "runtime"
        self.stde = ROOT / "Compiler/stde"
        code, output = run([self.cxxe, "runtime", "export", self.runtime], work)
        if code:
            sys.exit(output)

    def translate(self, source, output, *includes):
        output.parent.mkdir(parents=True, exist_ok=True)
        command = [self.cxxe]
        for directory in (*includes, HERE, self.stde):
            command += ["-I", directory]
        code, text = run([*command, "translate", source, output], self.work)
        if code:
            raise Failure("cxxe: " + excerpt(text))
        if "warning:" in text:
            raise Failure("cxxe warning: " + excerpt(text, "warning"))

    def compile(self, sources, program, includes):
        directories = [*includes, self.runtime, HERE, self.stde]
        if self.msvc:
            command = [self.cxx, "/nologo", "/EHsc", "/permissive-", "/Zc:__cplusplus", "/utf-8", "/bigobj", "/std:" + self.std, "/Fe" + str(program),
                       "/Fo" + str(program.parent) + os.sep, *(f"/I{d}" for d in directories), *sources]
        else:
            command = [self.cxx, "-std=" + self.std, "-w", *(f"-I{d}" for d in directories), *sources, "-o", program]
            if os.name != "nt":
                command.append("-pthread")
            if self.sanitize:
                command += ["-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        code, text = run(command, program.parent, 900)
        if code:
            raise Failure("C++: " + excerpt(text))

    def execute(self, program, expected=0):
        code, text = run([program], program.parent)
        if code != expected:
            raise Failure(f"exit code {code}: " + "\n    ".join(text.splitlines()[-4:]))

    def program(self, source):
        directory = self.work / source.parent.name / source.stem
        output = directory / (source.stem + ".cpp")
        self.translate(source, output, source.parent)
        program = directory / (source.stem + EXE)
        self.compile([output], program, [source.parent])
        self.execute(program, EXPECTED_EXIT.get(source.stem, 0))

    def project(self, folder):
        directory = self.work / "Multi" / folder.name
        sources = []
        for header in folder.rglob("*.hppe"):
            self.translate(header, directory / header.relative_to(folder).with_suffix(".hpp"), folder)
        for source in folder.rglob("*.cppe"):
            output = directory / source.relative_to(folder).with_suffix(".cpp")
            self.translate(source, output, folder)
            sources.append(output)
        program = directory / ("program" + EXE)
        self.compile(sources, program, [directory, folder])
        self.execute(program)

    def error(self, source):
        code, text = run([self.cxxe, "-I", HERE, "-I", self.stde, "check", source], self.work)
        if code != 1:
            raise Failure(f"an error was expected, got exit code {code}")
        found = re.search(r":(\d+):(\d+): error: (.*)", text)
        if not found:
            raise Failure("error without file:line:column: " + excerpt(text))
        for number, line in enumerate(source.read_text(encoding="utf-8").splitlines(), 1):
            expected = re.search(r"// error: (.*)", line)
            if expected and (int(found[1]) != number or expected[1].strip() not in found[3]):
                raise Failure(f"expected line {number} '{expected[1].strip()}', got line {found[1]} '{found[3].strip()}'")

    def superset(self, source):
        output = self.work / "Superset" / source.name
        self.translate(source, output)
        if output.read_bytes() != source.read_bytes():
            raise Failure("plain C++ was modified")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cxxe", default=shutil.which("cxxe"))
    parser.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    parser.add_argument("--std", default="c++20")
    parser.add_argument("--sanitize", action="store_true", help="AddressSanitizer and UBSan on the generated programs")
    parser.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 2)
    parser.add_argument("--keep", metavar="DIR", help="keep the generated files there")
    parser.add_argument("filter", nargs="*", help="only run tests whose name contains one of these")
    options = parser.parse_args()
    if not options.cxxe:
        parser.error("cxxe not found: use --cxxe")

    work = pathlib.Path(options.keep or tempfile.mkdtemp(prefix="cxxe-tests-")).resolve()
    work.mkdir(parents=True, exist_ok=True)
    suite = Suite(options, work)
    tests = []
    for pattern in ("Language/*.cppe", "Library/*.cppe", "SelfHost/Cases/*.cppe", "v0.2/examples/*.cppe", "../Examples/*.cppe"):
        tests += [(path, suite.program) for path in sorted(HERE.glob(pattern)) if options.std != "c++17" or path.stem not in NEEDS_CXX20]
    tests += [(path, suite.project) for path in sorted(HERE.glob("SelfHost/Multi/*/"))]
    for pattern in ("Errors/*.cppe", "SelfHost/Errors/*.cppe"):
        tests += [(path, suite.error) for path in sorted(HERE.glob(pattern))]
    tests += [(path, suite.superset) for path in sorted(HERE.glob("Superset/*.cpp"))]
    names = {path: path.resolve().relative_to(ROOT).as_posix() for path, _ in tests}
    if options.filter:
        tests = [t for t in tests if any(f in names[t[0]] for f in options.filter)]

    failed = 0
    with concurrent.futures.ThreadPoolExecutor(options.jobs) as pool:
        futures = {pool.submit(function, path): path for path, function in tests}
        for future in concurrent.futures.as_completed(futures):
            try:
                future.result()
            except Failure as failure:
                failed += 1
                name = names[futures[future]]
                print(f"FAIL {name}\n    {failure}", flush=True)
                if os.environ.get("GITHUB_ACTIONS"):  # shown on the page of the run
                    message = str(failure).replace("%", "%25").replace("\r", "").replace("\n", "%0A")
                    print(f"::error file={name},title={name}::{message}", flush=True)
    print(f"== {len(tests) - failed} passed, {failed} failed")
    if not options.keep:
        shutil.rmtree(work, ignore_errors=True)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()

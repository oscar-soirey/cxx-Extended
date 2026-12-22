# Contributing

Bug reports, questions and changes are welcome, in English or in French.

## Repository

| | |
|---|---|
| `Compiler/Src/` | cxxe, in C11 ([architecture](Compiler/README.md)) |
| `Compiler/Runtime/` | runtime compiled with the generated programs, in C++17 |
| `Compiler/stde/` | headers of the standard library |
| `CMake/` | CMake functions and example project |
| `Tools/Ls/` | language server |
| `Tools/Extensions/Vscode/` | VS Code extension |
| `Tests/`, `Examples/` | |
| `docs/` | documentation; the website is generated from it |
| `skills/` | the language explained to AI assistants |

## Building and testing

You need CMake, a C compiler, g++ or clang++, and Python 3.

```sh
cmake -S Compiler -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build
python3 Tests/run_tests.py --cxxe build/cxxe          # everything
python3 Tests/run_tests.py --cxxe build/cxxe Match    # names containing Match
python3 Tests/check_docs.py --cxxe build/cxxe         # examples of the documentation
python3 Tests/language-server/run_lsp_tests.py
```

`--sanitize` runs the programs with AddressSanitizer and UBSan. For cxxe itself,
add `-DCMAKE_C_FLAGS="-fsanitize=address,undefined"` to the first command.

GitHub runs all of this on Linux, macOS and Windows for each push.

## Changing something

- **Fixing a bug**: add the case to the test of the feature in
  `Tests/Language/` or `Tests/Library/`. An error message is tested by a file in
  `Tests/Errors/`, with `// error: text` on the line where it is expected.
- **Editing the runtime**: change `Compiler/Runtime/cxxe_runtime.*`, then run
  `python3 Compiler/Tools/embed_runtime.py`, which embeds it in the compiler.
- **Editing the documentation**: run `python3 docs/build_site.py` to update the
  website. C++ examples are compiled and run: see `Tests/check_docs.py`.
- **Adding a feature**: [`Compiler/README.md`](Compiler/README.md#adding-a-feature)
  lists the files involved.

Two rules guide the language:

1. Valid C++ comes out byte for byte (`Tests/check_superset.py` checks it on any
   folder of C++ files). A new keyword must only be special where C++ would be
   invalid.
2. The generated code is readable C++17 that works with GCC, Clang and Visual
   C++.

## Releasing

Update the version in `Compiler/Src/Cli/Cli.h`, `Compiler/CMakeLists.txt` and
`Tools/Ls/Src/Main.c`, then push a tag:

```sh
git tag v0.3.0 && git push origin v0.3.0
```

GitHub builds the packages of each system and the VS Code extension, and
publishes them.

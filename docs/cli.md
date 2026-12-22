# Installation and command line

## Installation

Download the package of your system from the
[releases](https://github.com/oscar-soirey/cxx-Extended/releases), extract it
and add its folder to the `PATH`. When there is none, or to get the latest
version, build cxxe: it only needs a C compiler and CMake.

```sh
git clone https://github.com/oscar-soirey/cxx-Extended
cd cxx-Extended
cmake -S Compiler -B build
cmake --build build --config Release
cmake --install build --config Release --prefix ~/cxxe   # any folder
```

On Windows with MinGW, `Compiler\Build.bat` also builds `cxxe.exe` at the root
of the repository. Keep the `stde` folder next to the executable: it holds the
standard headers.

`build` and `run` also need a C++17 compiler: g++ or clang++ (on Windows,
MinGW-w64). To use Visual C++, go through [CMake](#cmake).

## Programs

```sh
cxxe run hello.cppe                      # build and run
cxxe build main.cppe player.cppe -o game # one program from several files
cxxe build main.cppe util.cpp -o game -- -O2 -lm
```

`build` translates the `.cppe` files and the `.hppe` headers they include, then
calls the C++ compiler: `$CXX`, or g++, or clang++. What follows `--` is passed
to it. Its errors refer to the lines of the `.cppe` files.

Arguments after the file of `run` are those of the program.

## Translation

```sh
cxxe translate main.cppe main.cpp   # '-' writes to the standard output
cxxe check main.cppe player.cppe    # only report the errors
```

`translate` does not translate the included `.hppe` headers: do it for each of
them (`player.hppe` to `player.hpp`), or let `build` or CMake do it.

Errors are written `file:line:column: error: message`. The exit code is 0, 1
for an error in the source, or 2 for a wrong command line.

## Options

They come before the command.

| Option | |
|---|---|
| `-I <dir>` | include directory, repeatable |
| `-std=<standard>` | C++ standard used by `build` and `run`: `c++17`, `c++20` (default), `c++23`… |
| `-h`, `--help` | |
| `-v`, `--version` | |

## Runtime

Generated files may include `cxxe_runtime.hpp`, which contains `dynamic`, the
reflection, the enums… Its two files are embedded in cxxe. `build`, `run` and
CMake take care of them; in another build system, export them and compile
`cxxe_runtime.cpp` with the program:

```sh
cxxe runtime export generated/
cxxe translate main.cppe generated/main.cpp
g++ -std=c++20 -Igenerated -I<cxxe folder>/stde generated/*.cpp -pthread -o program
```

`runtime header <file>` and `runtime source <file>` write only one of them. The
runtime needs C++17 and no other library. `-pthread` is for `<ioutput>`.

## CMake

`CMake/CXXE.cmake` adds functions that work like those of CMake, with `.cppe`
and `.hppe` files:

```cmake
cmake_minimum_required(VERSION 3.24)
project(Game LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)

list(APPEND CMAKE_MODULE_PATH "/path/to/cxxe/CMake")
include(CXXE)

cxxe_add_library(engine STATIC src/engine.cppe INCLUDE_DIRS include)
cxxe_add_executable(game src/main.cppe src/util.cpp INCLUDE_DIRS include)
target_link_libraries(game PRIVATE engine)
```

They translate the sources, and the headers found next to them and in
`INCLUDE_DIRS`, only when a file changed. The result is an ordinary target for
any compiler: GCC, Clang, Visual C++.

The compiler is the `cxxe` target when `Compiler/` is part of the build, then
`CXXE_EXECUTABLE`, then the one next to the module or in the `PATH`. To download
and build it with the project:

```cmake
include(FetchContent)
FetchContent_Declare(cxxe GIT_REPOSITORY https://github.com/oscar-soirey/cxx-Extended GIT_TAG main SOURCE_SUBDIR Compiler)
FetchContent_MakeAvailable(cxxe)
list(APPEND CMAKE_MODULE_PATH "${cxxe_SOURCE_DIR}/CMake")
include(CXXE)
```

With the toolchain file, `include(CXXE)` is not needed:

```sh
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=/path/to/cxxe/CMake/CXXEToolchain.cmake
```

[`CMake/example`](https://github.com/oscar-soirey/cxx-Extended/tree/main/CMake/example)
is a complete project.

## Editors

The [VS Code extension](https://github.com/oscar-soirey/cxx-Extended/tree/main/Tools/Extensions/Vscode/Source)
gives highlighting, errors while typing, completion, navigation, renaming, a
view of the generated C++, and a Run command. Install the `.vsix` file of a
release with `code --install-extension cxxe-vscode-….vsix`.

Other editors can use the [language server](CXXE_LANGUAGE_SERVER.md),
`cxxe-language-server`, through the Language Server Protocol.

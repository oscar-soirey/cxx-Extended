# Migrating a C++ project

C++Extended is a superset of C++, so there is nothing to rewrite: a project moves
one file at a time, keeps building at each step, and can stop, or go back, at any
moment. Files that have not moved are compiled exactly as before.

## In short

```sh
cxxe migrate src/player.cpp        # renames it to player.cppe and updates CMakeLists.txt
```

```cmake
list(APPEND CMAKE_MODULE_PATH "/path/to/cxxe/CMake")   # once per project
include(CXXE)

add_executable(game src/main.cpp src/player.cppe)      # your target, as it was
cxxe_enable(game)                                      # one line per target
```

`player.cppe` can now use the whole language. That is all; the rest of this page
explains the order to follow and the few traps.

## Step by step

### 1. Prepare the build

[Install cxxe](cli.md#installation), then add the two lines above to the
`CMakeLists.txt`, and `cxxe_enable(target)` after each target that will contain
C++Extended files. A target without such files is not changed by it. Build and run
your tests: nothing should be different.

To avoid an installation on each machine, let CMake download and build cxxe with
the project: see [CMake](cli.md#cmake).

Without CMake, see [other build systems](#other-build-systems).

### 2. See what can move

```sh
cxxe -I include migrate --dry-run src
```

For each file, cxxe checks that it would give it back byte for byte. If so, the
renamed file is compiled exactly like the original. Nothing is written with
`--dry-run`.

A file that is refused is reported with the line that has another meaning in
C++Extended. In practice it is a call `f(x = 1)` that assigns a variable `x` while
`f` also has a parameter called `x`: write `f((x = 1))`.

### 3. Move one source file

```sh
cxxe -I include migrate src/player.cpp
```

The file becomes `src/player.cppe`, and the `CMakeLists.txt` files that name it are
updated. (`cxxe_enable` also accepts the old name, for the lists that are computed.)
Use `git mv` afterwards or let Git detect the renaming: the content is identical.

Choose a file where the language helps and that few people are editing: one with
many getters, a `switch` on types, manual clean-up, or a critical parser that
deserves `safe`.

### 4. Use the language where it helps

Change the code little by little; the old and the new styles mix freely.

| Before | After |
|---|---|
| `if (p) p->update();` | `p?->update();` |
| `p ? p->hp : 0` | `p?->hp ?? 0` |
| `draw(10, 20, 0, 1, true);` | `draw(10, 20, visible=true);` |
| `std::to_string(a) + "/" + std::to_string(b)` | `$"{a}/{b}"` |
| a class only there to clean up | `defer close(handle);` |
| `if (auto* c = dynamic_cast<Circle*>(s)) … else if …` | `match s { Circle: …  Square: … }` |
| `switch` to turn an enum into text | `stde::enum_to_string(value)` |
| hand-written JSON | `@serializable` |
| `std::thread`, `join`, a vector of threads | `spawn`, `parallel for` |
| CUDA, OpenCL or a compute shader for a simple loop | `gpu for` |
| `std::lock_guard<std::mutex> l(m);` in a block | `lock (m) { … }` |
| a function that reads untrusted data | `safe` in front of it |

`getX()` and `setX()` can become a property without touching their callers: keep the
methods, and make them use it.

### 5. Move headers when you need to

A `.cppe` file can include your `.h` and `.hpp` files as they are. A header only has
to move if the header itself uses the language: a property in a class, a decorator
shared by several files, a `safe` inline function.

```sh
cxxe -I include migrate include/game/player.hpp     # player.hppe
```

**No `#include` has to change.** `#include "game/player.hpp"` finds the header
generated from `player.hppe`, in C++ files as well as in C++Extended ones. `x.h`
becomes `x.he`, and gives `x.h`.

Each target that includes a migrated header needs `cxxe_enable`, or must link to a
library that has it and exposes the header with `target_include_directories(… PUBLIC
…)`. Libraries made only of headers (`INTERFACE`) work too.

To move all the headers of a folder, use `cxxe migrate --headers include`.

### 6. Make critical code safe

```cpp
safe int read_length(const std::vector<unsigned char>& packet) {
    return packet[0] * 256 + packet[1];     // checked: throws stde::SafetyError
}
```

Start with functions that read files, the network or user input. The errors show
what the function does that cannot be verified; put it in `unsafe { }` when you are
sure of it. See [safe code](features.md#safe-code).

## Mixing C++ and C++Extended

- C++ code calls C++Extended functions and classes normally: they are C++ once
  translated. Decorated functions keep their signature.
- For plain C++ files, a property is a pair of methods: `player.get_health()` and
  `player.set_health(5)`. **Making a property from a public field that C++ files
  access directly bypasses the accessors in these files**: `player.health = 5` still
  compiles there, and writes the variable. Move these files first, or make the
  variable private so that the compiler finds them.
- Named arguments use the names of the declaration in the header: renaming a
  parameter there now matters.
- A `.cpp` file that is included by another (`#include "part.cpp"`) should not be
  renamed.
- Precompiled headers and C++20 modules must remain in plain C++ files.
- With Visual C++, a header of yours that has the name of a standard one
  (`string.h`, `time.h`…) next to a migrated file would hide it: rename it.
- Files containing Objective-C++ cannot be migrated: `@` has another meaning.

## Debugging and tools

- Compiler errors, debuggers and `__LINE__` show the `.cppe` file.
- The generated C++ is in `cxxe-generated/<target>` in the build directory. `cxxe
  translate file.cppe -` prints it.
- `clang-format` and `clang-tidy` do not know the new syntax: run them on the
  files that are still C++, or `clang-tidy` on the generated ones.
- On GitHub, a `.gitattributes` file makes `.cppe` files highlighted and counted as
  C++:

```text
*.cppe linguist-language=C++
*.hppe linguist-language=C++
*.he linguist-language=C++
```

## Going back

The generated C++ is standard, commented and formatted like your source. To leave
C++Extended, for one file or for all:

```sh
cxxe -I include translate src/player.cppe src/player.cpp
```

If the file uses `dynamic`, reflection or another part of the runtime, also keep the
two files written by `cxxe runtime export`, and the headers of `stde` it includes.

## Other build systems

The build must run two commands before the C++ compiler:

```sh
cxxe runtime export generated                               # once
cxxe -I include -MF generated/player.d translate src/player.cppe generated/player.cpp
```

then compile `generated/*.cpp` with `-Igenerated -I<cxxe>/stde`, in C++17 or later.
Headers are translated the same way, `player.hppe` to `player.hpp`, keeping their
folders. `-MF` writes the headers used, in the format of Make and Ninja. For a
small program, `cxxe build src/*.cppe src/*.cpp -o program` does everything.

A `Makefile` rule:

```text
build/%.cpp: src/%.cppe
	cxxe -I include -MF $@.d translate $< $@
-include $(wildcard build/*.d)
```

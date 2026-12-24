<img src="./docs/assets/icon-transparent_white_line.png" alt="C++Extended logo" width="110">

# C++Extended (cxxe)

[![CI](https://github.com/oscar-soirey/cxx-Extended/actions/workflows/ci.yml/badge.svg)](https://github.com/oscar-soirey/cxx-Extended/actions/workflows/ci.yml)

**C++Extended** is C++ with a few things it lacks: named arguments, properties,
decorators, `defer`, pattern matching, null-safe access, string interpolation,
reflection, JSON serialization, simple multithreading, loops on the graphics card, and safety inspired by Rust
where you ask for it: checked memory accesses, single ownership, errors that cannot be
forgotten.

Its compiler, `cxxe`, translates `.cppe` files to standard C++17, which any C++
compiler then builds. It is a superset: all your C++ code remains valid, and
comes out unchanged. A project can adopt it one file at a time.

```cpp
#include <iostream>
#include <json>

enum class Rank { Soldier, Captain };

@serializable class Player {
public:
    std::string name = "Ann";
    Rank rank = Rank::Soldier;
    int health = 100;
    property health {                                   // code around a variable
        get { return health; }
        set { health = std::clamp(value, 0, 100); }
    }
};

void @log(const std::string& what) -> func(...) {       // a decorator
    std::cout << $"> {what}\n";
    func(...);
}

@log("healing")
void heal(Player* player, int amount = 10, bool promote = false) {
    defer std::cout << "healed\n";                      // runs last
    player?->health += amount;                          // skipped when null
    if (promote) player?->rank = Rank::Captain;
}

int main() {
    Player ann;
    ann.health = 95;
    heal(&ann, promote=true);                           // named argument
    // prints > healing
    // prints healed

    std::string state = match ann.health {
        case 100 => "in full health";
        case 0 ... 20 => "in danger";
        default => "fine";
    };
    std::cout << $"{ann.name} is {state}\n";            // prints Ann is in full health
    std::cout << stde::to_json(ann) << "\n";            // prints {"name":"Ann","rank":"Captain","health":100}
}
```

## Start

Download cxxe from the
[releases](https://github.com/oscar-soirey/cxx-Extended/releases), or build it
with CMake and a C compiler (no other dependency):

```sh
git clone https://github.com/oscar-soirey/cxx-Extended && cd cxx-Extended
cmake -S Compiler -B build && cmake --build build --config Release
```

Then, with g++ or clang++ installed:

```sh
cxxe run Examples/hello.cppe             # build and run
cxxe build main.cppe player.cppe -o game # several files
cxxe translate main.cppe main.cpp        # only write the C++
```

With CMake, including Visual C++:

```cmake
list(APPEND CMAKE_MODULE_PATH "/path/to/cxxe/CMake")
include(CXXE)
add_executable(game src/main.cppe src/util.cpp)
cxxe_enable(game)
```

To convert an existing project, one file at a time, follow
[Migrating a C++ project](docs/migration.md): `cxxe migrate src/player.cpp` does the
work.

The [VS Code extension](Tools/Extensions/Vscode/Source) gives highlighting,
errors while typing, completion and navigation.

## Features

| | |
|---|---|
| [Named arguments](docs/features.md#named-arguments) | `area(height=2, width=3)` |
| [Properties](docs/features.md#properties) | `property health { get { … } set { … } }` |
| [defer](docs/features.md#defer) | `defer fclose(file);` |
| [Interpolated strings](docs/features.md#interpolated-strings) | `$"{name}: {ratio:.1%}"` |
| [dynamic](docs/features.md#dynamic) | `dynamic value = 42; value = "text";` |
| [match](docs/features.md#match) | on types, values, ranges, with guards; statement or expression |
| [Null safety](docs/features.md#null-safety) | `player?->weapon?->damage ?? 5` |
| [Safe code](docs/features.md#safe-code) | `safe` functions, classes and blocks: borrow checking and verified accesses, only where you want them |
| [own](docs/features.md#own) | `own std::vector<int> data;`: can be moved and referred to, never copied |
| [try and Result](docs/features.md#try-and-result) | `int port = try parse(text);` gives the value or returns the error |
| [Tasks](docs/features.md#tasks) | `spawn f(x)`, `parallel for`, `parallel { }`, `lock (mutex) { }` |
| [GPU loops](docs/features.md#gpu-loops) | `gpu for (int i = 0; i < n; ++i) out[i] = f(in[i]);`: NVIDIA, AMD, Intel, Apple, without SDK |
| [Custom decorators](docs/features.md#custom-decorators) | `@retry<NetworkError>(3)` |
| [Reflection](docs/features.md#reflection) | `@register`, `@exposed`: objects and members by name |
| [Enums](docs/features.md#enums) | `stde::enum_to_string(Color::Red)` |
| [Serialization](docs/features.md#serialization) | `@serializable`, `stde::to_json(config)` |
| [Lifecycle decorators](docs/features.md#lifecycle-decorators) | `@deprecated`, `@since`, `@experimental` |
| [Headers](docs/features.md#headers) | `.hppe` files with all of this |
| [Standard library](docs/stdlib.md) | `<json>`, `<text>`, `<file>`, `<result>`, `<checked>`, `<task>`, `<gpu>`, `<channel>`, `<guarded>`, `<event>`, `<ioutput>`, `<dynamic_list>`, `<stopwatch>` |

Signals (`signal:`), described in earlier versions of this page, were
abandoned: a property with an [`<event>`](docs/stdlib.md#event) does the same.

## Documentation

- [Language reference](docs/features.md)
- [Specification](docs/specification.md): the exact behaviour of each construct
- [Migrating a C++ project](docs/migration.md)
- [Standard library](docs/stdlib.md)
- [Installation, command line, CMake](docs/cli.md)
- [Examples](Examples)
- [Language server](docs/CXXE_LANGUAGE_SERVER.md)
- [Contributing](CONTRIBUTING.md) and [architecture of the compiler](Compiler/README.md)

The [skill](skills/cxx-extended/SKILL.md) teaches the language to AI assistants.
Copy `skills/cxx-extended` to the skills folder of your assistant
(`.claude/skills/` for Claude Code), or give it the file.

## Limits

- `f(x = 1)` is a named argument when `f` has a parameter called `x`. To assign
  a variable `x` there, write `f((x = 1))`. This is the only known case where
  valid C++ changes meaning.
- `safe` finds many memory errors but is not a proof like the one of Rust: see
  [what it covers](docs/features.md#safe-code).
- Macro definitions are not translated, and `#if` is not evaluated.
- Class templates cannot be registered for reflection.

## License

[MIT](LICENSE). The code generated by `cxxe`, runtime included, can be used in
any program, open source or not.

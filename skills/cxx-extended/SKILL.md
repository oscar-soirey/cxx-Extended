---
name: cxx-extended
description: Write, read, fix and build C++Extended (cxxe) code - .cppe and .hppe files with named arguments, properties, decorators, defer, match, dynamic, ?->, ??, $"strings", safe code, own variables, Result with try, spawn/parallel tasks, reflection and the stde library. Also covers migrating C++ projects to it. Use whenever a project contains .cppe/.hppe files or CXXE.cmake, or the user mentions C++Extended, cxxe or stde.
---

# C++Extended

C++Extended is C++ plus the constructs below. `cxxe` translates `.cppe` to
standard C++17, then a normal C++ compiler builds it. **Any valid C++ is valid
C++Extended**: write normal modern C++, and use these constructs where they make
it shorter. Do not invent others: what is not listed here does not exist (no
`signal`, `async`, `await`, `fn`, `let`, `mut`, `import`, optional types `T?`, `f()?`…).

## Workflow

```sh
cxxe check file.cppe             # errors of the language only, fast
cxxe run file.cppe [args]        # build and run one file
cxxe build a.cppe b.cppe c.cpp -o app -- -O2 -lm   # options of the C++ compiler after --
cxxe translate file.cppe -       # show the generated C++
```

- `-I <dir>` and `-std=c++20` (default) go **before** the command.
- After editing, run `cxxe check`, then build: `check` does not see C++ errors.
  Errors of both refer to the lines of the `.cppe` file.
- If `cxxe` is missing, look for it in the project, or build it:
  `git clone https://github.com/oscar-soirey/cxx-Extended`, then
  `cmake -S Compiler -B build && cmake --build build` (gives `build/cxxe`; keep
  `build/stde` next to it).
- CMake: `include(CXXE)`, then `cxxe_enable(target)` after an ordinary
  `add_executable`/`add_library` that lists `.cppe` files.
- Existing C++: `cxxe migrate src/a.cpp` renames a file to `.cppe` after checking that
  it keeps its meaning, and updates `CMakeLists.txt`. Move one file at a time and
  build in between. Includes never change: `#include "x.hpp"` finds `x.hppe`
  (`x.h` finds `x.he`).
- Never edit generated `.cpp`/`.hpp` files or `cxxe_runtime.*`.

Files: `.cppe` for sources, `.hppe` for headers that use these constructs,
included as `#include "x.hppe"`. Include the usual standard headers yourself.
The namespace of the library is `stde` (not `std`).

## Constructs

### Named arguments

```cpp
int area(int width, int height = 2, int depth = 1) { return width * height * depth; }
struct Style { int size = 12; bool bold = false; int color = 0; };

int main() {
    int a = area(depth=4, width=3);      // any order; the others take their default
    int b = area(3, depth=2);            // positional first
    Style s{color=7, bold=true};         // fields of an aggregate; constructors too
    return a + b + s.size - 24 - 12 - 12;
}
```

The declaration must be visible to cxxe (same file or included header).
Trap: `f(x = 1)` where `f` has a parameter `x` is a named argument. To assign a
variable, write `f((x = 1))`.

### Properties

```cpp
class Character {
public:
    int health = 100;                                     // the variable
    property health {                                     // same name, right after it
        get { return health; }
        set { health = std::clamp(value, 0, 100); }       // `value` is the assigned value
    }
    property bool alive { get { return health > 0; } }    // computed: type, no variable
    void hit(int n) { this->health -= n; }                // this-> uses the property
};

int main() {
    Character c;
    c.health = 150;                                       // set
    c.health -= 30;                                       // get, then set
    c.hit(500);
    return c.alive ? 1 : 0;                               // no parentheses
}
```

- **Inside the class, the bare name is the raw variable**; `this->name` calls the
  accessors. In constructors and private code, choose deliberately.
- Omit `set` for a read-only property, `get` to only filter writes.
- Not possible: arrays, static variables, a reference or pointer to the
  property (`&c.health`), `const` accessors written by hand (`get` is already
  `const`).

### defer

```cpp body
std::FILE* file = std::fopen("x", "r");
defer { if (file) std::fclose(file); }   // runs when the scope ends, however it ends
defer std::puts("bye");                  // one statement; reverse order: this one first
```

No `return` inside, nor `break`/`goto` leaving the block. Prefer RAII types when
they exist.

### Interpolated strings

```cpp body
std::string name = "Ann";
double ratio = 0.256;
std::string s = $"{name}: {ratio:.1%}, {name.size():03}, {{braces}}";  // Ann: 25.6%, 003, {braces}
std::cout << $"{(ratio > 1 ? "big" : "small")}\n";   // a conditional needs parentheses
```

Result: `std::string`. Formats are those of `std::format`. Any type with
`operator<<` works. The language server and the compiler reject `{}`.

### dynamic

```cpp body
dynamic v = 42;                       // any copyable type
v = std::string("text");              // a literal "text" would be held as const char*
if (v.is<std::string>()) std::cout << v.as<std::string>().size();  // as<T>: exact type or throws std::bad_any_cast
double d = dynamic(3).to<double>();   // to<T>: converts
if (auto* p = v.get_if<std::string>()) p->clear();
std::vector<dynamic> list = {1, 2.5, "x"};
dynamic sum = list[0] + list[1];      // + - * / == < << work, or throw std::runtime_error
```

### match

```cpp
std::string describe(dynamic value) {
    match value {
        case 0: return "zero";                 // values need `case`, except literals
        case 1, 2: return "small";             // several values
        case 3 ... 9: return "medium";         // inclusive range
        int if (value < 0): return "negative"; // type with a guard
        int: return std::to_string(value * 2); // value IS an int here
        float, double: return "real";          // several types
        std::string: return value;
        default: return "?";                   // last
    }
}

enum class Color { Red, Green };

int main() {
    Color color = Color::Green;
    std::string text = match color {           // expression: `=>`, one value, `;` after each
        case Color::Red => "stop";
        default => "go";
    };
    int n = match text.size() * 2 as size { case 4 => 1; default => (int)size; };  // `as` names an expression
    return text == "go" && n == 1 && describe(7) == "medium" ? 0 : 1;
}
```

- No fall-through and no `break` needed: `break`/`continue` act on the enclosing
  loop.
- Types: on `dynamic`, `std::any`, `std::variant`, and references or pointers to
  polymorphic classes (`Circle:` performs the cast).
- `case 1: case 2:` is an error: write `case 1, 2:`.
- Statement form uses `:`, expression form uses `=>`. Do not mix them.
- An expression without `default` must list every enumerator, or every type of the
  `std::variant` (error otherwise); on other values it throws `std::runtime_error`
  when nothing matches.

### Null safety

```cpp
struct Weapon { int damage = 7; };
struct Player { Weapon* weapon = nullptr; int hp = 3; void update() {} };

int main() {
    Player* player = nullptr;
    player?->update();                             // skipped when null
    player?->hp = 5;                               // also skipped
    int damage = player?->weapon?->damage ?? 1;    // 1
    std::optional<int> port;
    int p = port ?? 8080;                          // pointers, optional, dynamic
    std::cout << (port ?? 1) + 1 << "\n";          // prints 2
    return damage == 1 && p == 8080 ? 0 : 1;
}
```

Raw and smart pointers. Without `??`, a null gives the default value of the
member type. `??` binds less tightly than `+` (`a ?? b + 1` is `a ?? (b + 1)`):
use parentheses. `x ?? throw std::runtime_error("…")` is allowed.

### Safe code

For the parts where memory errors matter (parsers, input, shared data):

```cpp
safe int read(const std::vector<int>& v, int i) { return v[i]; }   // index checked, throws stde::SafetyError
safe class Buffer { std::vector<int> data; int count; public: int size() const { return count; } };
void f(std::vector<int>& v) { safe { v[0] = 1; unsafe { v.data()[1] = 2; } } }
int main() { std::vector<int> v(2); f(v); return read(v, 0) + v[1] - 3 + Buffer().size(); }
```

Inside `safe`, do not write: `new`/`delete`/`malloc`/`memcpy`, pointer or iterator
arithmetic (`it + 1`, `p[i]`, `*it`), `reinterpret_cast`, `const_cast`, C casts to
pointers, `static_cast` to pointer or reference. Use indexes, range-for,
`std::make_unique`, `std::span`. Errors also come from: using a variable after
`std::move` (even if only one branch moves it), using a reference, pointer, view or
iterator after its container was modified, returning a reference to a local, writing a
shared variable in a task or `parallel for` without `lock`/`std::atomic`. Fix the cause
(copy the value, use an index, reorder) before resorting to `unsafe { }`.

### own

```cpp
int total(const std::vector<int>& v) { return (int)v.size(); }
int consume(own std::vector<int> v) { return (int)v.size(); }     // parameters
struct Image { own std::vector<int> pixels; };                    // fields: Image becomes move-only

int main() {
    own std::vector<int> data = {1, 2};       // never copied
    data.push_back(3);
    int a = total(data);                      // by reference: fine
    const auto& same = data;                  // fine; `auto copy = data;` is an error
    int b = same.size() + consume(std::move(data));   // then `data` cannot be used until assigned
    return a + b - 9;
}
```

Errors: passing it by value, `push_back(x)`, capturing `[x]` or `[=]`, `{x}` in a list,
`spawn f(x)`, returning an `own` field by value. Fix with `std::move(x)` or a reference.

### try and Result

```cpp
#include <result>

stde::Result<int> parse(const std::string& s) {        // Result<T, E = std::string>, Result<void>
    if (s.empty()) return stde::error("empty");
    return (int)s.size();
}
stde::Result<int> twice(const std::string& s) {
    int n = try parse(s);                              // value, or returns the error
    return n * 2;
}
int main() {
    auto r = twice("");
    if (!r) std::cout << r.error() << "\n";            // prints empty
    return (twice("ab") ?? 0) + *twice("a") - 6;       // * and value() throw stde::ResultError on error
}
```

`try` is the whole value of a statement (`x = try f();`, `return try f();`, `try f();`),
never inside a larger expression. The function must return a `Result` (or an optional
for a `try` on an optional); in a lambda, write the return type. `Result` has no
`is_ok`, `unwrap` or `expect`: use `ok()`, `value()`, `value_or`, `map`, `map_error`,
`and_then`.

### Tasks

```cpp
int work(int x) { return x * 2; }

int main() {
    auto t = spawn work(3);                       // stde::Task<int>; arguments copied now
    auto u = spawn { return work(4); };           // block: variables by reference, loop variables copied
    int sum = t.get() + u.get();                  // waits; rethrows; only once

    std::vector<int> out(100);
    parallel for (int i = 0; i < 100; ++i) out[i] = work(i);   // also: parallel for (auto& x : range)

    std::mutex mutex;
    parallel {                                    // waits for the spawns inside
        spawn { lock (mutex) { sum += 1; } }
        spawn { lock (mutex) { sum += 1; } }
    }
    return sum == 16 && out[99] == 198 ? 0 : 1;
}
```

`Task` waits in its destructor: `spawn f();` alone is not allowed outside
`parallel { }`. Use `std::ref(x)` to pass a reference. No `break`/`return` out of
`parallel`. Prefer this to `std::thread`/`std::async`.

### GPU loops

```cpp
struct Body { float x, speed; };
@gpu float square(float v) { return v * v; }      // every function called in a gpu for needs @gpu

int main() {
    std::vector<float> in(1000, 3), out(1000);
    float scale = 2, total = 0;
    gpu for (int i = 0; i < 1000; ++i) out[i] = square(in[i]) * scale;   // same headers as parallel for
    gpu for (float v : out) total += v;                                  // reduction: only += *= &= |= ^= ++, x = std::min(x, v), std::max

    stde::GpuArray<Body> bodies(100, {0, 1});     // stays on the card between loops
    for (int s = 0; s < 10; ++s) gpu for (auto& b : bodies) b.x += b.speed;

    std::vector<int> grid(64 * 64), bins(4);
    gpu for (int y = 0; y < 64; ++y) gpu for (int x = 0; x < 64; ++x) grid[y * 64 + x] = x ^ y;  // one 2D loop
    gpu for (int v : grid) stde::atomic_add(bins[v % 4], 1);             // several turns, same element
    return total == 18000 && bodies.vector()[0].x == 10 && bins[0] == 1024 ? 0 : 1;
}
```

`<gpu>` is included automatically. Works with every vendor, falls back to the processor.
Allowed: numbers, structs of numbers, contiguous containers, `<cmath>`, `if`/`for`/`while`/
`match` on values. Not allowed: pointers, `new`, exceptions, text, printing, lambdas,
`switch`, methods other than `size()`/`empty()`, named arguments, `break`/`return` out of
the loop, writing an outer variable (use a reduction). Write `0.1f`, not `0.1`: many
cards have no `double` and the loop would run on the processor. Debug with
`CXXE_GPU_LOG=1`; choose with `CXXE_GPU=vulkan` or `stde::gpu_use("vulkan")`.

### Custom decorators

```cpp
void @log(const std::string& name, int level = 0) -> func(...) {   // void: the result of func is kept
    std::cout << std::string(level, ' ') << name << "\n";
    func(...);                                                      // forwards the arguments, literally `...`
}
template <class Error>
auto @retry(int attempts) -> func(...) {                            // auto: return it yourself
    for (int i = 1; i < attempts; ++i) try { return func(...); } catch (const Error&) {}
    return func(...);
}
int @doubled() -> func(int x) { return func(x) * 2; }               // only for functions taking (int)

@log("adding", level=1)
@retry<std::runtime_error>(3)
int add(int a, int b) { return a + b; }

@doubled int next(int x) { return x + 1; }

int main() { return add(1, 2) == 3 && next(1) == 4 ? 0 : 1; }
```

Declared at file, namespace or header level, used as `@ns::name(args)` on a
function or method **definition** (not a declaration, constructor, operator or
lambda). The first decorator written is the outermost.

### Built-in decorators

| | |
|---|---|
| `@register` | class (not a template) or enum known by name at run time |
| `@exposed` | public field, property or method usable through `get_member`; the class needs `@register` |
| `@serializable` | class or struct for `<json>`; all fields, private and inherited included |
| `@deprecated("why")`, `@since("1.2")`, `@experimental("why")` | any declaration |

```cpp
#include <json>

enum class Mode { Easy, Hard };        // no @register needed for the enum functions

@register @serializable class Entity {
public:
    @exposed int health = 10;
    Mode mode = Mode::Hard;
    @exposed int hit(int n) { return health -= n; }
    virtual ~Entity() = default;
};

int main() {
    std::unique_ptr<Entity> e = stde::factory_unique<Entity>("Entity");  // or: Entity* p = stde::factory_new("Entity");
    e->get_member("health") = 50;                       // names include the namespace: "game::Entity"
    int left = e->get_member("hit")(8).as<int>();
    std::cout << left << "\n";                          // prints 42
    std::cout << stde::to_json(*e) << "\n";             // prints {"health":42,"mode":"Hard"}
    auto copy = stde::from_json<Entity>(stde::Json::parse("{\"health\": 1}"));   // missing keys keep their default
    std::cout << stde::enum_to_string(copy.mode) << "\n"; // prints Hard
    Mode mode = stde::enum_parse<Mode>("Nope") ?? Mode::Easy;   // string_to_enum throws instead
    return (int)mode + stde::enum_count<Mode>() - 2;
}
```

Others: `class_names()`, `member_names("A")`, `is_registered("A")`,
`enum_values<E>()`, `enum_names<E>()`, `enum_has_value(v)`,
`enum_has_name<E>("A")`. Errors throw `std::runtime_error`.

## Library

All in `stde::`.

| Header | Main contents |
|---|---|
| `<json>` | `Json::parse(text)`, `try_parse`, `Json::object({{"a", 1}})`, `Json::array({1})`, `json["a"][0]`, `.dump(2)`, `.find("a")`, `.contains`, `.push`, `.as_string()` / `as_integer` / `as_double` / `as_bool` / `as_array` / `as_object`, `.get<T>()`; `to_json(x)`, `from_json<T>(json)`; `JsonError` |
| `<text>` | `split`, `split_words`, `split_lines`, `join(range, ", ")`, `trim`, `replace_all`, `starts_with`, `ends_with`, `contains`, `to_lower`, `to_upper`, `repeat`, `parse<int>("42")` (optional) |
| `<file>` | `read_text`, `try_read_text` (optional), `read_lines`, `write_text`, `append_text` |
| `<result>` | `Result<T, E>`, `error(e)`, `attempt(f)`: see above |
| `<checked>` | `Checked<int>` (throws `std::overflow_error`), `checked_add/sub/mul/div(a, b)` (optional), `saturating_…`, `wrapping_…`, `narrow<T>(x)` |
| `<task>` | included by `spawn`/`parallel`: `parallel_map(range, f)`, `parallel_reduce(range, identity, op)`, `parallel_sort(first, last)`, `blocking(f)` |
| `<gpu>` | included by `gpu for`/`@gpu`: `GpuArray<T>`, `atomic_add/min/max(place, v)`, `gpu_device()` (optional), `gpu_devices()`, `gpu_use("vulkan")`, `gpu_report()` |
| `<channel>` | `Channel<T> c(capacity); c.send(x); c.receive()` (optional); `for (auto& x : c)`; `c.close()` |
| `<guarded>` | `Guarded<T> g; g.lock()->method(); auto a = g.lock(); *a = …; g.with([](auto& x) {…})` |
| `<event>` | `Event<int> e; Connection c = e.subscribe([](int v) {…}); e(3); c.disconnect();` the subscription ends with `c`: store it, or `detach()` |
| `<ioutput>` | `IOutput` (override `write(std::string_view)`), `OutputRedirection r(output);` until the end of the scope, `StringOutput`, `FileOutput`, `capture_output(function)` |
| `<dynamic_list>` | `DynamicList l = {1, "a"}; l.push(x); l.of<int>(); l.at<int>(0); l.each<int>(f); l.remove<int>();` |
| `<stopwatch>` | `Stopwatch w; w.seconds(); w.milliseconds(); w.restart(); measure(function)` |

## Limits

- Macro bodies are not translated: no construct inside `#define`.
- `#if` is not evaluated: code in both branches must be readable by cxxe.
- `dynamic` is a reserved type name. `property`, `match`, `defer`, `value`, `get`,
  `set`, `as`, `safe`, `own`, `spawn`, `parallel`, `gpu`, `lock` stay usable as ordinary names.
- To run something when a variable changes, use a property whose `set` calls an
  `stde::Event`.

Full documentation: https://github.com/oscar-soirey/cxx-Extended/tree/main/docs

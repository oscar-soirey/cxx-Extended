# Language reference

Everything C++Extended adds to C++. All C++ code remains valid: a `.cppe` file
that uses none of these features is translated to the same file, byte for byte.

The examples leave out the standard `#include` lines they need (`<iostream>`,
`<string>`…). They are compiled and run by the test suite. The [specification](specification.md) gives
the exact behaviour of each construct.

## Named arguments

Arguments can be passed by name, in any order, after the positional ones.
Parameters that are left out take their default value.

```cpp
int volume(int width, int height = 2, int depth = 1) { return width * height * depth; }

struct Window {
    Window(int width, int height = 600, std::string title = "untitled")
        : width(width), height(height), title(title) {}
    int width, height;
    std::string title;
};

struct Style { int size = 12; bool bold = false; int color = 0; };

int main() {
    std::cout << volume(depth=4, width=3) << "\n";  // prints 24
    Window w(800, title="Editor");                  // constructors
    Style s{color=7, bold=true};                    // fields of an aggregate
    std::cout << w.title << w.height << s.size << "\n"; // prints Editor60012
}
```

They work for functions, methods, constructors (including member initialiser
lists), templates, overloads, aggregates, and lambdas stored in an `auto`
variable. cxxe must see a declaration of the function, in the file or in a
header it includes; otherwise it prints a warning and leaves the call as it is.

An unknown, repeated or missing argument is an error.

> **Note** — In C++, `f(x = 1)` assigns `x`. It keeps that meaning unless `f`
> has a parameter called `x`. To assign in that case, write `f((x = 1))`.

## Properties

A property runs code when a member is read or written.

```cpp
class Character {
public:
    int health = 100;
    property health {
        get { return health; }
        set { health = std::clamp(value, 0, 100); }
    }
    property bool alive { get { return health > 0; } } // computed
};

int main() {
    Character c;
    c.health = 150;
    std::cout << c.health << "\n";   // prints 100
    c.health -= 200;
    std::cout << c.alive << "\n";    // prints 0
}
```

- `property name { … }` wraps the member variable with exactly the same name.
- `property Type name { … }` has no variable: its value is computed.
- `get` returns the value; `set` receives the new one in `value`. One of the two
  can be omitted. Without `get`, reading gives the variable; without `set`,
  writing is an error.
- Every operator works: `=`, `+=`, `++`… as well as chained assignments, on
  objects reached through pointers, containers, calls and templates.
- Inside the class, the bare name `health` is the variable itself, and
  `this->health` goes through the property.
- They are inherited, and work in classes, structs and unions. Arrays and static
  variables cannot be wrapped.

The generated accessors are ordinary methods, `get_health()` and
`set_health(value)`: plain C++ files can call them.

## defer

`defer` runs code at the end of the scope, however it is left: end of block,
`return`, `break`, exception. Several `defer` run in reverse order.

```cpp
void work() {
    std::puts("open");
    defer std::puts("close");           // one statement
    defer { std::puts("save"); }        // or a block
    std::puts("use");
}

int main() {
    work();
    // prints open
    // prints use
    // prints save
    // prints close
}
```

A `defer` block cannot contain a `return`, or a `break` or `goto` that leaves
it. An exception thrown while it runs because of another one ends the program,
as in a destructor.

## Interpolated strings

`$"…"` builds a `std::string`. Braces contain any expression, optionally
followed by a format.

```cpp
int main() {
    std::string name = "Ann";
    int score = 42;
    double ratio = 0.1234;
    std::cout << $"{name}: {score + 1} points\n";      // prints Ann: 43 points
    std::cout << $"{ratio:.2f} {ratio:.1%} {score:05} {255:x}\n"; // prints 0.12 12.3% 00042 ff
    std::cout << $"[{name:>6}] [{name:*^7}] {{braces}}\n";         // prints [   Ann] [**Ann**] {braces}
}
```

Any type that `std::ostream` can print is accepted. The format is that of
`std::format`: fill and alignment (`<`, `^`, `>`), sign, `#`, `0`, width,
precision and type. A conditional needs parentheses because of its colon:
`{(a > 0 ? "yes" : "no")}`.

## dynamic

A `dynamic` holds a value of any copyable type, known at run time.

```cpp
int main() {
    dynamic value = 42;
    std::cout << value + 1 << "\n";                 // prints 43
    value = std::string("hello");                   // another type
    std::cout << value.is<std::string>() << "\n";   // prints 1
    std::cout << value.as<std::string>().size() << "\n"; // prints 5

    std::vector<dynamic> list = {1, 2.5, "three", true};
    for (const auto& item : list) std::cout << item << " "; // prints 1 2.5 three true
}
```

| Member | |
|---|---|
| `is<T>()` | is it exactly a `T`? |
| `as<T>()` | the `T` itself; throws `std::bad_any_cast` when it is another type |
| `get_if<T>()` | pointer to the `T`, or `nullptr` |
| `to<T>()` | converted: numbers to one another, anything printable to `std::string` |
| `is_number()`, `is_string()`, `has_value()` | |
| `to_string()` | text of the value |

Arithmetic (`+ - * /`), comparisons and `<<` work on the held values and throw
`std::runtime_error` when they make no sense (`dynamic(1) + "a"`). A string
literal is held as a `const char*`.

## match

`match` chooses according to the type or the value of an expression. The first
case that fits is taken, and only that one: there is no fall-through.

```cpp
std::string describe(dynamic value) {
    match value {
        case 0: return "zero";
        case 1, 2, 3: return "a few";
        case 4 ... 99: return "many";
        int if (value < 0): return "negative";
        int: return "integer " + std::to_string(value);  // value is an int here
        float, double: return $"half is {value / 2}";
        std::string: return "text of " + std::to_string(value.size());
        default: return "?";
    }
}

int main() {
    std::cout << describe(2) << "\n";                 // prints a few
    std::cout << describe(50) << "\n";                // prints many
    std::cout << describe(-5) << "\n";                // prints negative
    std::cout << describe(100) << "\n";               // prints integer 100
    std::cout << describe(2.5) << "\n";               // prints half is 1.25
    std::cout << describe(std::string("abc")) << "\n"; // prints text of 3
}
```

| Pattern | Matches |
|---|---|
| `int`, `std::string`, `Circle` | that type; the matched variable has it inside the case |
| `float, double` | one of these types; the case is compiled for each |
| `case 1`, `case Color::Red`, `"text"` | an equal value (`case` is optional before a literal) |
| `case 1, 2` | one of the values |
| `case 4 ... 9` | a value of the range, both ends included |
| `pattern if (condition)` | the pattern, when the condition holds too |
| `default` or `_` | anything; must be last |

Types can be tested on a `dynamic`, a `std::any`, a `std::variant`, and on
references or pointers to polymorphic classes:

```cpp
struct Shape { virtual ~Shape() = default; };
struct Circle : Shape { double radius = 1; };
struct Square : Shape { double side = 2; };

double area(const Shape& shape) {
    match shape {
        Circle: return 3.0 * shape.radius * shape.radius;
        Square: return shape.side * shape.side;
        default: return 0;
    }
}

int main() {
    std::cout << area(Square()) << "\n"; // prints 4
}
```

With `=>`, `match` is an expression. `as` names the value when it is not a
simple variable.

```cpp
int roll() { return 6; }

int main() {
    std::string text = match roll() as n {
        case 6 => "win";
        int if (n > 3) => "good";
        default => "bad";
    };
    std::cout << text << "\n"; // prints win
}
```

Without `default`, forgetting a value of an enum or a type of a `std::variant` is
an error in an expression, and in the statements of [safe code](#safe-code):

```cpp error
enum class Light { Red, Orange, Green };
bool can_go(Light light) {
    return match light {            // match does not handle Orange
        case Light::Red => false;
        case Light::Green => true;
    };
}
```

On other values, such as numbers, an expression without `default` throws
`std::runtime_error` when nothing matches.

`break` and `continue` inside a case belong to the enclosing loop.

## Null safety

`?->` accesses a member only when the pointer is not null. `??` gives a value
to use instead.

```cpp
struct Weapon { int damage = 7; };
struct Player {
    Weapon* weapon = nullptr;
    void update() { std::cout << "updated\n"; }
};

int main() {
    Weapon axe;
    Player ann;
    Player* some = &ann;
    Player* none = nullptr;

    some?->update();                                      // prints updated
    none?->update();                                      // nothing
    std::cout << (none?->weapon?->damage ?? 1) << "\n";   // prints 1
    some?->weapon = &axe;                                 // skipped when null
    std::cout << (some?->weapon?->damage ?? 1) << "\n";   // prints 7

    std::optional<int> missing;
    int value = missing ?? 10;
    std::cout << value << "\n";                           // prints 10
}
```

- `?->` works on raw and smart pointers. A chain stops at the first null.
  Without `??`, the result is then the default value of the member type (`0`,
  `""`, `nullptr`…).
- `a ?? b` accepts pointers, `std::optional`, `dynamic` and `?->` chains. `b`
  is only computed when needed; it can be a `throw`.
- `??` binds less tightly than `+` and more tightly than comparisons and `<<`.

## Safe code

`safe` marks the code whose memory accesses must be verified, in the spirit of
Rust. Everything else stays ordinary C++: you choose the critical parts.

```cpp
safe int read_length(const std::vector<unsigned char>& packet) {   // a function
    return packet[0] * 256 + packet[1];
}

safe class Inventory {                                             // a class
    std::vector<std::string> items;
    int capacity;                                                  // starts at 0
public:
    void add(std::string item) { items.push_back(std::move(item)); }
    const std::string& at(int i) const { return items[i]; }
};

int main() {
    try { read_length({1}); }
    catch (const stde::SafetyError& e) { std::cout << "rejected\n"; } // prints rejected

    int table[3] = {1, 2, 3}, sum = 0;
    safe {                                                         // a block
        for (int i = 0; i < 3; ++i) sum += table[i];
        unsafe { sum += *(table + 1); }                            // the way out
    }
    std::cout << sum << "\n"; // prints 8
}
```

Some mistakes are errors when the file is translated:

```cpp error
safe std::string twice(std::string s) {
    std::string a = std::move(s);
    return a + s;           // 's' is used after being moved
}
```

```cpp error
safe int first_after(std::vector<int>& v) {
    int& first = v[0];
    v.push_back(1);         // may move the elements
    return first;           // 'first' may be invalid
}
```

- use of a variable after `std::move`, in any branch or loop turn that can reach
  it;
- use of a reference, pointer, iterator, `string_view` or lambda whose object was
  modified, moved or destroyed; a container modified inside its range-for;
- returning or storing a reference to a local variable;
- a variable modified by several threads without a lock ([tasks](#tasks));
- `new`, `delete`, `malloc`, `memcpy`…, casts to pointers, `reinterpret_cast`,
  `const_cast`, `goto`, `union`, arithmetic on pointers and iterators, `[]` on a
  raw pointer.

Others are checked when the program runs, and throw `stde::SafetyError` with the
file and line: indexes, null pointers and empty optionals that are dereferenced,
`front()`, `back()` and `pop` on an empty container. Variables without an
initialiser, and the numbers and pointers among the fields of a safe class, start
at zero.

`safe` is written before a function, class, struct, namespace, lambda body or
block. `unsafe` cancels it in the same places.

This is not a proof like the one Rust gives. cxxe follows local variables, not
the members of objects nor what the functions you call do with their arguments,
and `safe` code can call ordinary C++. The exact rules are in the
[specification](specification.md#safe-code).

## own

`own` in front of a variable, a field or a parameter gives its value a single
owner: it can be read, changed, moved and referred to, never copied. It works in
ordinary code, without `safe`.

```cpp
#include <numeric>

int total(const std::vector<int>& v) { return std::accumulate(v.begin(), v.end(), 0); }
std::vector<int> doubled(own std::vector<int> v) {    // takes the vector, not a copy
    for (int& x : v) x *= 2;
    return v;                                         // moved out
}

int main() {
    own std::vector<int> data = {1, 2, 3};
    data.push_back(4);
    std::cout << total(data) << "\n";                 // prints 10
    std::vector<int> result = doubled(std::move(data));
    std::cout << result.back() << "\n";               // prints 8
}
```

```cpp error
void f(std::vector<int> v);
void g() {
    own std::vector<int> data = {1, 2, 3};
    f(data);                // the parameter would be a copy
}
```

```cpp error
void f(std::vector<int> v);
void g() {
    own std::vector<int> data = {1, 2, 3};
    f(std::move(data));
    data.push_back(1);      // used after being moved
}
```

A class with an `own` field can be moved, not copied:

```cpp
struct Image {
    std::string name;
    own std::vector<unsigned char> pixels;
};

int main() {
    Image a{name="cat", pixels={1, 2, 3}};
    Image b = std::move(a);          // Image b = a; would be an error
    std::cout << b.pixels.size() << "\n"; // prints 3
}
```

The [specification](specification.md#own) lists what counts as a copy.

## try and Result

A function that can fail returns a [`stde::Result`](stdlib.md#result): a value or
an error. `try` in front of a call gives the value, or returns the error to the
caller.

```cpp
#include <result>
#include <text>

stde::Result<int> parse_port(const std::string& text) {
    int port = stde::parse<int>(text) ?? 0;
    if (port < 1 || port > 65535) return stde::error($"'{text}' is not a port");
    return port;
}

stde::Result<std::string> address(const std::string& host, const std::string& port) {
    int number = try parse_port(port);       // on error, returns it from address()
    return $"{host}:{number}";
}

int main() {
    std::cout << address("localhost", "80").value() << "\n";   // prints localhost:80
    auto wrong = address("localhost", "web");
    if (!wrong) std::cout << wrong.error() << "\n";            // prints 'web' is not a port
    std::cout << (parse_port("x") ?? 8080) << "\n";            // prints 8080
}
```

- `try` is the whole value of a statement: `T x = try f();`, `x = try f();`,
  `return try f();`, or `try f();` when the value does not matter.
- It also works on `std::optional`, in a function that returns one, and on
  `std::expected`.
- The compiler warns when a `Result` is ignored.
- `try { … } catch` keeps its C++ meaning, and exceptions still exist: use a
  `Result` for the failures that the caller must think about.

## Tasks

`spawn` runs a call or a block on another thread, and gives a `stde::Task`.

```cpp
long long sum(const std::vector<int>& v, int from, int to) {
    long long total = 0;
    for (int i = from; i < to; ++i) total += v[i];
    return total;
}

int main() {
    std::vector<int> v(1000, 2);
    auto half = spawn sum(v, 0, 500);           // the arguments are copied
    auto other = spawn { return sum(v, 500, 1000); }; // a block uses the variables themselves
    std::cout << half.get() + other.get() << "\n"; // prints 2000
}
```

`get()` waits, and gives the result or throws what the task threw. A task never
outlives its `Task` object: the destructor waits. There is nothing to join or to
detach.

Three constructs cover the usual cases:

```cpp
std::string load(const std::string& name) { return "<" + name + ">"; }

int main() {
    std::string a, b;
    parallel {                                  // waits for the tasks started inside
        spawn { a = load("map"); }
        spawn { b = load("player"); }
    }
    std::cout << a << b << "\n";                // prints <map><player>

    std::vector<double> values(10000, 4.0);
    parallel for (auto& value : values) value = std::sqrt(value);
    parallel for (int i = 0; i < 10; ++i) values[i] = i;
    std::cout << values[3] << values[5000] << "\n"; // prints 32

    std::mutex mutex;
    std::vector<int> found;
    parallel for (int i = 0; i < 100; ++i) {
        if (i % 10) continue;
        lock (mutex) { found.push_back(i); }    // one thread at a time
    }
    std::cout << found.size() << "\n";          // prints 10
}
```

- `spawn f(x)` evaluates and copies the arguments right away. Pass `std::ref(x)`
  to let the task modify `x`; objects that cannot be copied, such as mutexes, are
  passed by reference.
- `spawn { … }` uses the surrounding variables by reference, except the
  variables of the enclosing `for` headers, which are copied. `spawn [x, &y] { … }`
  chooses, like a lambda.
- Tasks share a pool of threads: starting thousands of them is fine, and a task
  can wait for others.
- In [safe code](#safe-code), a variable modified by several threads without
  `lock` or `std::atomic` is an error.

[`<task>`](stdlib.md#task) adds `parallel_map`, `parallel_reduce` and
`parallel_sort`; [`<channel>`](stdlib.md#channel) passes values between tasks;
[`<guarded>`](stdlib.md#guarded) ties data to its lock.

## GPU loops

`gpu for` runs a loop on the graphics card. It is written like `parallel for`, and
works with the cards of every vendor, without any SDK or option.

```cpp
@gpu float brightness(float r, float g, float b) {        // can be called on the GPU
    return 0.2f * r + 0.7f * g + 0.1f * b;
}

int main() {
    std::vector<float> pixels(1'000'000 * 3, 0.5f), grey(1'000'000);
    float gain = 2;
    gpu for (int i = 0; i < 1'000'000; ++i) {
        grey[i] = gain * brightness(pixels[3 * i], pixels[3 * i + 1], pixels[3 * i + 2]);
    }
    std::cout << grey[42] << "\n";                        // prints 1

    float total = 0, highest = 0;
    gpu for (float value : grey) {
        total += value;                                   // combined by all the turns
        highest = std::max(highest, value);
    }
    std::cout << total << " " << highest << "\n";         // prints 1e+06 1

    std::vector<int> table(100 * 100);
    gpu for (int y = 0; y < 100; ++y) gpu for (int x = 0; x < 100; ++x) table[y * 100 + x] = x * y;
    std::cout << table[99 * 100 + 99] << "\n";            // prints 9801
}
```

The loop uses the variables around it: numbers, structs made of numbers, and
containers whose elements are next to each other (`std::vector`, `std::array`, C
arrays, `std::span`…). The containers are copied to the card before the loop, and
back after it. When several loops use the same data, a
[`stde::GpuArray`](stdlib.md#gpu) keeps it on the card between them.

All the turns run at the same time. A variable declared outside can therefore only be
combined, always by the same operation: `total += x`, `count++`, `product *= x`,
`best = std::min(best, x)`, `flags |= x`… Anything else is an error, as well as
what a card cannot do:

```cpp error
int main() {
    std::vector<int> v(10);
    int last = 0;
    gpu for (int i = 0; i < 10; ++i) last = v[i];   // which turn would be the last?
}
```

| In a `gpu for` | |
|---|---|
| Yes | `if`, `for`, `while`, `match` on values, `continue`, variables, arrays, structs, `<cmath>`, `std::min`, `max`, `clamp`, `swap`, `@gpu` functions and operators, `stde::atomic_add` |
| No | `break` or `return` out of the loop, exceptions, `new`, pointers, text, printing, lambdas, functions without `@gpu` |

Without a graphics card, or when it cannot run a loop, the threads of the processor
run it: the program works everywhere. `CXXE_GPU_LOG=1` prints where each loop
runs, and why. The usual reason is `double`, which many cards do not have: in
C++, `x * 0.1` is a `double` even if `x` is a `float`. Write `0.1f`.

A graphics card is worth it for many turns that compute a lot. Copying the data takes
time: for a simple sum over a vector, `parallel for` is often faster.

## Custom decorators

A decorator wraps functions. `func` is the decorated function.

```cpp
void @log(const std::string& name, int level = 1) -> func(...) {
    std::cout << std::string(level, '>') << " " << name << "\n";
    func(...);
    std::cout << "done\n";
}

@log("adding", level=2)
int add(int a, int b) { return a + b; }

int main() {
    int sum = add(1, 2);
    // prints >> adding
    // prints done
    std::cout << sum << "\n"; // prints 3
}
```

- `func(...)` accepts any signature and forwards the arguments.
  `func(int a)` is for functions with exactly these parameters, which the
  decorator can then use and change.
- A `void` decorator keeps the result of the function. To compute the result,
  give the decorator a return type, or `auto`, and use `return`.
- Several decorators can be stacked: the first one written is the outermost.
- They apply to functions and methods that have a body: static, virtual,
  `const`, templates, defined in or out of the class.
- They can be templates and belong to namespaces.

```cpp
namespace tools {
    template <class Error>
    auto @retry(int attempts) -> func(...) {
        for (int i = 1; i < attempts; ++i) {
            try { return func(...); } catch (const Error&) {}
        }
        return func(...);
    }
}

int calls = 0;

@tools::retry<std::runtime_error>(3)
int unstable() {
    if (++calls < 3) throw std::runtime_error("again");
    return calls;
}

int @twice() -> func(int x) { return func(x) + func(x); }
@twice int next(int x) { return x + 1; }

int main() {
    std::cout << unstable() << "\n"; // prints 3
    std::cout << next(4) << "\n";    // prints 10
}
```

## Reflection

`@register` makes a class known by name at run time; `@exposed` does the same
for its public fields, properties, methods and operators.

```cpp
@register class Enemy {
public:
    @exposed int health = 10;
    @exposed int hit(int damage, int times = 1) { health -= damage * times; return health; }
    virtual ~Enemy() = default;
};
@register class Boss : public Enemy {
public:
    @exposed std::string title = "boss";
};

int main() {
    std::string type = "Boss";                          // read from a file, typed by the user…
    std::unique_ptr<Enemy> enemy = stde::factory_unique<Enemy>(type);

    enemy->get_member("health") = 50;                   // write
    int health = enemy->get_member("health");           // read
    std::cout << health << "\n";                        // prints 50
    std::cout << enemy->get_member("hit")(5, 2).as<int>() << "\n"; // prints 40
    std::cout << enemy->get_member("title").as<std::string>() << "\n"; // prints boss
}
```

| | |
|---|---|
| `stde::factory_new("A")` | new object, converted to the pointer it is assigned to |
| `new stde::factory_find("A")()` | the same, in the style of `new A()` |
| `stde::factory_unique<Base>("A")` | the same in a `std::unique_ptr<Base>` |
| `object.get_member("x")` | member of the real class of the object, inherited ones included |
| `stde::is_registered("A")` | |
| `stde::class_names()` | names of all the registered classes |
| `stde::member_names("A")` | names of the exposed members |

Names include the namespace: `"game::Boss"`. Values are converted (`int` to
`double`…). An unknown class or member, a wrong type, a `const` field or a null
object throws `std::runtime_error`. A class needs a default constructor to be
created by name. Class templates cannot be registered.

## Enums

Enums can be converted to and from their names, without any declaration.

```cpp
enum class Color { Red, Green = 4, Blue };

int main() {
    std::cout << stde::enum_to_string(Color::Green) << "\n";                   // prints Green
    Color blue = stde::string_to_enum<Color>("Blue");
    Color other = stde::enum_parse<Color>("Pink") ?? Color::Red;
    std::cout << (int)blue << (int)other << stde::enum_count<Color>() << "\n"; // prints 503
    for (Color c : stde::enum_values<Color>()) std::cout << (int)c << " "; // prints 0 4 5
}
```

| | |
|---|---|
| `enum_to_string(value)` | name; throws for a value that has none |
| `string_to_enum<E>(name)` | value; throws for an unknown name |
| `enum_parse<E>(name)` | `std::optional<E>` |
| `enum_names<E>()`, `enum_values<E>()`, `enum_count<E>()` | in declaration order |
| `enum_has_value(value)`, `enum_has_name<E>(name)` | |
| `get_enum_info<E>()` | the whole description |

All are in `stde::`. cxxe registers the enums it sees in a file that uses these
functions. `@register` on the enum does it explicitly, for example when the
functions are only called from another file.

## Serialization

`@serializable` makes a class convertible to and from JSON.

```cpp
#include <json>

enum class Mode { Easy, Hard };

@serializable struct Settings {
    int width = 800;
    Mode mode = Mode::Easy;
    std::vector<std::string> recent;
};

int main() {
    Settings settings;
    settings.mode = Mode::Hard;
    settings.recent = {"a", "b"};
    std::cout << stde::to_json(settings) << "\n"; // prints {"width":800,"mode":"Hard","recent":["a","b"]}

    auto loaded = stde::from_json<Settings>(stde::Json::parse("{\"width\": 1024}"));
    std::cout << loaded.width << stde::enum_to_string(loaded.mode) << "\n"; // prints 1024Easy
}
```

All the non-static fields are included, private and inherited ones too (the base
class must be `@serializable`). See [`<json>`](stdlib.md#json) for the
supported types.

## Lifecycle decorators

They document the evolution of an API, on any declaration.

```cpp
@deprecated("use load_v2") int load() { return 1; }  // the C++ compiler warns when it is used
@since("1.2") int load_v2() { return 2; }            // documentation, shown by the editor
@experimental("the result may change") int fast_load() { return 3; }

struct Point {
    @deprecated int abscissa = 0;
    @since("2.0") int x = 0;
};
```

Using an `@experimental` element also gives a warning, unless
`CXXE_ALLOW_EXPERIMENTAL` is defined (`-DCXXE_ALLOW_EXPERIMENTAL`).

## Headers

Put declarations that use these features in a `.hppe` file (or `.he`) and
include it from `.cppe` files. cxxe translates `player.hppe` to `player.hpp`, and
`player.he` to `player.h`. Both names can be used in `#include`. Properties, named arguments and decorators then work across files.

```cpp skip
// player.hppe
#pragma once
class Player {
public:
    int score = 0;
    property score { get { return score; } set { score = value < 0 ? 0 : value; } }
    void move(int dx, int dy = 0);
};

// main.cppe
#include "player.hppe"

int main() {
    Player p;
    p.score = -5;
    p.move(dy=2, dx=1);
}
```

`cxxe build` and the CMake functions translate the headers automatically.

## Notes

- `dynamic` is a reserved type name, except where the code declares something
  called `dynamic`. The other words (`property`, `match`, `defer`, `as`…) are
  only special where they start one of these constructs, and remain usable as
  names.
- The code of a macro (`#define`) is not translated.
- cxxe does not evaluate `#if`: both branches are read.
- The generated code needs C++17 or later.
- Signals (`signal: variable { … }`) were abandoned. Use a property with an
  [`<event>`](stdlib.md#event).

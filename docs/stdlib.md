# Standard library

Headers shipped with cxxe, on top of the C++ standard library. Everything is in
the namespace `stde`. They are found without any `-I` option.

| Header | |
|---|---|
| [`<json>`](#json) | JSON values, files, `@serializable` classes |
| [`<text>`](#text) | split, join, trim, parse… |
| [`<file>`](#file) | read and write whole files |
| [`<event>`](#event) | call functions when something happens |
| [`<task>`](#task) | work on several threads |
| [`<channel>`](#channel) | pass values between tasks |
| [`<guarded>`](#guarded) | data that can only be used while locked |
| [`<ioutput>`](#ioutput) | redirect everything a program prints |
| [`<dynamic_list>`](#dynamic_list) | list of values of different types |
| [`<stopwatch>`](#stopwatch) | measure time |

They are ordinary C++17 headers and can also be included from `.cpp` files, with
`Compiler/stde` in the include path. `<json>` and `<dynamic_list>` also need the
[runtime](cli.md#runtime).

## json

```cpp
#include <json>

int main() {
    stde::Json json = stde::Json::parse("{\"name\": \"Ann\", \"scores\": [1, 2.5]}");
    std::cout << json["name"].as_string() << " " << json["scores"][1].as_double() << "\n"; // prints Ann 2.5

    json["level"] = 3;                 // adds the key
    json["scores"].push(4);
    json["tags"] = stde::Json::array({"a", nullptr, true});
    std::cout << json.dump() << "\n";  // prints {"name":"Ann","scores":[1,2.5,4],"level":3,"tags":["a",null,true]}
}
```

| `stde::Json` | |
|---|---|
| `Json::parse(text)` | throws `stde::JsonError` with the line and column |
| `Json::try_parse(text)` | `std::optional<Json>` |
| `Json::object({{"a", 1}})`, `Json::array({1, 2})` | build a value |
| `dump()`, `dump(2)` | text on one line, or indented |
| `json["key"]`, `json[0]` | element; the key is added when the object is not `const` |
| `find("key")` | pointer to the value, or `nullptr` |
| `contains`, `erase`, `push`, `size` | |
| `as_bool`, `as_integer`, `as_double`, `as_string`, `as_array`, `as_object` | typed value; throw `JsonError` on another type |
| `get<T>()` | any type `from_json` supports |
| `is_null`, `is_bool`, `is_integer`, `is_number`, `is_string`, `is_array`, `is_object` | |

Objects keep the order of their keys.

`stde::to_json(value)` and `stde::from_json<T>(json)` convert:

- numbers, `bool`, strings, enums (by name);
- `std::vector`, `list`, `deque`, `set`, `array`, C arrays;
- maps with string keys, `std::pair`;
- `std::optional`, `std::unique_ptr`, `std::shared_ptr` (`null` when empty);
- [`@serializable`](features.md#serialization) classes.

When reading a class, unknown keys are ignored and missing ones keep the default
of the field. `stde::read_json(json, object)` updates an existing object. Errors
give the path of the field.

For another type, specialize `stde::JsonConverter`:

```cpp
#include <json>

struct Color { int r, g, b; };

template <> struct stde::JsonConverter<Color> {
    static Json write(const Color& c) { return Json::array({c.r, c.g, c.b}); }
    static void read(const Json& json, Color& c) {
        c = {json[0].get<int>(), json[1].get<int>(), json[2].get<int>()};
    }
};

int main() {
    std::cout << stde::to_json(std::vector<Color>{{1, 2, 3}}) << "\n"; // prints [[1,2,3]]
}
```

## text

```cpp
#include <text>

int main() {
    for (const auto& part : stde::split("a,b,c", ",")) std::cout << part << ";";
    std::cout << stde::join(std::vector<int>{1, 2, 3}, " + ") << "\n"; // prints a;b;c;1 + 2 + 3
    std::cout << stde::parse<int>(" 42 ") ?? 0 << "\n";                // prints 42
    std::cout << stde::parse<int>("4x") ?? -1 << "\n";                 // prints -1
}
```

| | |
|---|---|
| `split(text, separator)` | pieces, empty ones included |
| `split_words(text)`, `split_lines(text)` | |
| `join(range, separator)` | any elements that can be printed |
| `trim`, `trim_start`, `trim_end` | a `std::string_view` of the text; optional second argument: characters to remove |
| `starts_with`, `ends_with`, `contains` | |
| `replace_all(text, from, to)`, `repeat(text, n)` | |
| `to_lower`, `to_upper` | ASCII letters |
| `parse<T>(text)` | `std::optional` number; the whole text must be a number that fits |

## file

```cpp
#include <file>

int main() {
    const auto path = std::filesystem::temp_directory_path() / "cxxe-doc.txt";
    defer std::filesystem::remove(path);
    stde::write_text(path, "one\ntwo\n");
    stde::append_text(path, "three");
    std::cout << stde::read_lines(path).size() << "\n";              // prints 3
    std::cout << stde::try_read_text("missing.txt") ?? "nothing" << "\n"; // prints nothing
}
```

`read_text`, `read_lines`, `write_text` and `append_text` throw
`std::runtime_error` with the path and the reason. `try_read_text` returns a
`std::optional`.

## event

```cpp
#include <event>

class Player {
public:
    stde::Event<int> on_score;
    int score = 0;
    property score {
        get { return score; }
        set { score = value; on_score(score); }
    }
};

int main() {
    Player player;
    auto connection = player.on_score.subscribe([](int score) { std::cout << $"score {score}\n"; });
    player.score += 10;        // prints score 10
    connection.disconnect();
    player.score = 0;          // nobody is called
}
```

The subscription ends when the `stde::Connection` is destroyed: keep it as long
as needed, or call `connection.detach()` to keep the subscription for the life
of the event. Subscribers may subscribe or disconnect while the event is
calling them. An event is not thread-safe.

## task

Included automatically by the files that use [`spawn` and `parallel`](features.md#tasks).

```cpp
#include <task>

int main() {
    std::vector<int> numbers = {3, 1, 2};
    auto squares = stde::parallel_map(numbers, [](int n) { return n * n; });
    std::cout << squares[0] << squares[1] << squares[2] << "\n";                   // prints 914
    std::cout << stde::parallel_reduce(numbers, 0, std::plus<>()) << "\n";          // prints 6
    stde::parallel_sort(numbers.begin(), numbers.end());
    std::cout << numbers.front() << "\n";                                          // prints 1
}
```

| | |
|---|---|
| `Task<T>` | `get()` (once), `wait()`, `ready()`, `valid()`; can be moved, not copied |
| `spawn(function, arguments…)` | what the keyword calls; usable from C++ files |
| `TaskGroup` | `add(task)`, `wait()`: what `parallel { }` uses |
| `parallel_map(range, f)` | vector of the results, in order |
| `parallel_reduce(range, identity, op)` | combines the elements; `op` must be associative |
| `parallel_sort(first, last, less)` | |
| `parallel_chunks(count, f)` | calls `f(first, last)` on parts of `0..count` |
| `parallel_width()` | number of tasks that run at once |
| `blocking(f)` | runs `f`, which waits for something external, and lets the pool use another thread meanwhile |

## channel

```cpp
#include <channel>

int main() {
    stde::Channel<int> numbers(10);          // at most 10 values waiting
    auto producer = spawn {
        for (int i = 1; i <= 100; ++i) numbers.send(i);
        numbers.close();
    };
    int total = 0;
    for (int n : numbers) total += n;        // until it is closed and empty
    std::cout << total << "\n";              // prints 5050
}
```

`send` waits while the channel is full, and returns `false` when it is closed.
`receive` waits for a value and returns a `std::optional`, empty once the channel
is closed and empty; `try_receive` does not wait. `Channel<T>()` has no limit.
Any number of tasks can use the same channel; copies refer to the same one.

## guarded

```cpp
#include <guarded>

int main() {
    stde::Guarded<std::vector<int>> list;
    parallel for (int i = 0; i < 100; ++i) list.lock()->push_back(i);
    {
        auto items = list.lock();            // locked until the end of the block
        items->push_back(100);
    }
    std::cout << list.with([](auto& items) { return items.size(); }) << "\n"; // prints 101
}
```

The data cannot be reached without the lock. `try_lock()` returns an empty
optional when another thread has it. Do not call `lock()` twice in the same
statement: the second call would wait for the first.

## ioutput

Redirects `std::cout`, `printf`, `std::print`, and what C libraries and child
processes write on the standard output.

```cpp
#include <ioutput>

class Console : public stde::IOutput {
public:
    std::string content;
    void write(std::string_view text) override { content += text; }
};

int main() {
    Console console;
    {
        stde::OutputRedirection redirection(console);
        std::printf("a");
        std::cout << "b";
    } // the normal output is back
    std::cout << "received " << console.content << "\n"; // prints received ab

    std::string text = stde::capture_output([] { std::puts("hello"); });
    std::cout << text.size() << "\n"; // prints 6
}
```

| | |
|---|---|
| `IOutput` | interface: `write(std::string_view)`, and optionally `flush()` |
| `StringOutput` | keeps the text (`str()`, `clear()`) |
| `FileOutput(path, append)` | writes to a file |
| `CallbackOutput(function)` | calls a function |
| `TeeOutput{&a, &b}` | several outputs |
| `OutputRedirection(output, stream)` | redirects `OutputStream::Out` (default) or `OutputStream::Err` until destroyed |
| `redirection.flush()` | waits until everything printed has been received |
| `redirection.original()` | `FILE*` of the real output |
| `capture_output(function)` | everything the function prints |

`write` is called from another thread: protect the data it shares with the rest
of the program, or read it after `flush()` or the end of the redirection.

## dynamic_list

```cpp
#include <dynamic_list>

int main() {
    stde::DynamicList list = {42, "hello", 3.5, 8};
    list.push(std::string("world"));
    int total = 0;
    for (int n : list.of<int>()) total += n;                   // only the ints
    std::cout << total << " " << list.at<double>(2) << "\n";   // prints 50 3.5
    list.remove<int>();
    std::cout << list.size() << "\n";                          // prints 3
}
```

`push`, `pop`, `insert`, `erase`, `clear`, `size`, `empty`, `[]`, `at(i)`,
`at<T>(i)`, `of<T>()` (copies), `each<T>(function)` (references), `count<T>()`,
`contains<T>()`, `remove<T>()`. The elements are [`dynamic`](features.md#dynamic)
values: loop over them with `match`.

## stopwatch

```cpp
#include <stopwatch>

int main() {
    stde::Stopwatch watch;                                  // starts now
    double seconds = stde::measure([] { /* work */ });
    double frame = watch.restart();                         // seconds since the start
    return seconds >= 0 && frame >= 0 && watch.milliseconds() >= 0 ? 0 : 1;
}
```

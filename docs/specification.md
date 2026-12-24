# Specification

The exact behaviour of C++Extended: what each construct accepts, what it
evaluates and when, and what happens in the cases the
[language reference](features.md) does not mention. Anything not described here
behaves as in the C++ standard chosen for the project, C++17 or later.

Terms used below:

- **error**: cxxe refuses the file, with a message `file:line:column: error: …`;
- **C++ error**: the C++ compiler refuses the generated code; its message refers
  to the `.cppe` file;
- **throws**: an exception at run time;
- **undefined**: as in C++, anything may happen.

## Translation

1. A file is read as UTF-8 or any encoding that contains ASCII. A byte order
   mark is kept. Comments, strings and whitespace come out unchanged.
2. A file without any construct of the language comes out byte for byte. In the
   others, only the constructs are rewritten. The generated file starts with a
   `#line` directive.
3. When a construct needs it, `#include "cxxe_runtime.hpp"` is added before the
   first `#include` of the file.
4. Included headers are read to know the classes, functions, enums and
   decorators they declare. `"x"` is searched next to the file, then in the `-I`
   directories; `<x>` in the `-I` directories only. When `x.hpp` or `x.h` does not
   exist, `x.hppe` or `x.he` is used. A missing `.hppe` or `.he` is an error, any
   other missing `"x"` a warning, and a missing `<x>` is ignored.
5. The preprocessor does not run before cxxe. Both branches of an `#if` are read,
   macros are not expanded, and the content of a `#define` is left alone.
6. Translation stops at the first error.

### Words

`dynamic` is a type name everywhere, unless the file declares an enumerator or a
variable called `dynamic`. The other words are only special in these places, and
are ordinary names elsewhere:

| Word | Special when |
|---|---|
| `property` | it starts a member declaration: `property name {`, `property Type name {` |
| `get`, `set`, `value` | inside a property |
| `func` | inside a decorator, and after `->` in its declaration |
| `match` | it starts a statement or an operand and is followed by an expression and `{` |
| `defer` | it starts a statement and is followed by `{` or by a statement that does something |
| `safe`, `unsafe` | in front of a block, or of a declaration that has its own type |
| `own` | in front of the declaration of a variable, field or parameter: `own Type name` |
| `try` | in front of an expression; `try {` and `try :` are those of C++ |
| `spawn` | it starts an operand and is followed by a call or a block |
| `parallel` | it starts a statement and is followed by `for (` or `{` |
| `gpu` | it starts a statement and is followed by `for (` |
| `lock` | it starts a statement: `lock (…) {` |
| `as` | between the value of a `match` and its `{` |

## Named arguments

- `name = value` is a named argument when it is a whole argument, `name` is an
  identifier, and the function called has a parameter with this name. Otherwise it
  is the C++ assignment.
- Positional arguments come first. A positional argument after a named one, an
  unknown name, a parameter given twice or a missing argument is an error.
- **Order of evaluation**: the call is rewritten with the arguments in the order of
  the parameters. They are evaluated as in any C++ call: each exactly once, in an
  unspecified order. Do not rely on the order in which they are written.
- A parameter that is left out before a named one receives a copy of its default
  expression, which is evaluated at each call, in the scope of the call.
- **Overloads**: only those that have all the names and enough parameters are
  considered. When several fit, C++ chooses among those with the same order of
  parameters; if their orders differ, the first one declared is used.
- The names are those of the declarations cxxe sees. When a declaration and the
  definition use different names, both are accepted.
- Aggregates: the fields are the parameters, in the order of their declaration. A
  field that is left out takes its default initialiser, or `{}`.

```cpp
int next_id() { static int id = 0; return ++id; }
int show(int a = next_id(), int b = 2) { return a * 10 + b; }

int main() {
    std::cout << show(b=5) << "\n"; // prints 15
    std::cout << show(b=5) << "\n"; // prints 25
}
```

## Properties

| Written | Does |
|---|---|
| `o.x` | `get`, or reads the variable when there is no `get` |
| `o.x = v` | `set(v)`; the value of the expression is then `get` |
| `o.x += v` (any compound operator) | `set(get() + v)` |
| `++o.x`, `--o.x` | `set(get() + 1)`; gives the new value through `get` |
| `o.x++`, `o.x--` | the same; gives the value read before |

- The object is evaluated once, before the right-hand side.
- **`get` returns a copy.** `o.items.push_back(1)`, where `items` is a property,
  modifies a temporary: the property does not change. Read it, modify the copy,
  and assign it back, or give the class a method.
- `get` is `const`: it can be used on constant objects, and cannot modify the
  object (except `mutable` variables). `set` receives its value by value; use
  `std::move(value)` to avoid a copy.
- There is no address of a property, no reference to it, and it cannot be bound to
  a non-constant reference: C++ error.
- In the class and its derived classes, the bare name is the variable; `this->x`,
  or `x` on another object, uses the accessors. A constructor initialiser
  `: x(1)` and a default value set the variable, without calling `set`.
- Copying, moving and comparing objects use the variables, not the accessors.
- `get` and `set` may be recursive only through other objects: inside them the
  name is the variable.
- The access of the property is that of the place where it is written. The variable
  can be private and the property public: declare them in different sections.
- The accessors are methods called `get_x` and `set_x`: these names are taken. They
  are not virtual.
- Without `set`, any write is an error (a C++ error when cxxe does not know the
  type of the object).

```cpp
struct Meter {
    int level = 0;
    property level {
        get { return level; }
        set { level = value > 10 ? 10 : value; }
    }
};

int main() {
    Meter m;
    int given = (m.level = 50);
    std::cout << given << m.level++ << m.level << "\n"; // prints 101010
}
```

## defer

- The code runs when the block that contains the `defer` ends: at its closing
  brace, or when it is left by `return`, `break`, `continue`, `goto` or an
  exception. A `defer` that was not reached does not run.
- Deferred statements and destructors of local variables run together in the
  reverse order of their appearance.
- Variables are used by reference: the code sees their value at the end.
- The value of `return` is computed before the deferred code runs, which therefore
  cannot change it (unless a reference is returned).
- An exception thrown by the deferred code propagates, except while another
  exception is leaving the block: `std::terminate` is called.
- `return` in the deferred code, and `break`, `continue` or `goto` that would leave
  it, are errors.
- In `if (x) defer f();` the block is the `if`: `f` runs at once.

```cpp
int main() {
    int x = 1;
    {
        defer std::cout << x << "\n"; // prints 2
        x = 2;
    }
}
```

## Interpolated strings

- `$"…"` is an expression of type `std::string`. There is no `$` form for raw or
  wide strings, nor for characters.
- Expressions are evaluated once each, from left to right.
- `{{` and `}}` give one brace. A single `}`, or `{}`, is an error. Escape
  sequences are those of C++.
- Without a format, a value is written as by `std::ostream`, except `bool`, which
  gives `true` or `false`. Floating-point numbers use 6 significant digits. The
  result does not depend on the global locale.
- A format follows a `:` that is outside of any bracket: `{value:format}`. It is
  `[[fill]align][sign][#][0][width][.precision][type]`, as in `std::format`,
  with the types `d x X o b B` for integers, `e E f F g G %` for numbers and `s` for
  the rest. Dynamic widths (`{:{w}}`), `L` and the formats of dates are not
  supported. An invalid format, or one that does not apply to the value, throws
  `std::invalid_argument`.
- Numbers are aligned to the right and the rest to the left by default. Widths
  count bytes, not characters.

## dynamic

- Holds one value of any copyable type, or nothing. The type held is the decayed
  type of the value given: `dynamic("a")` holds a `const char*`, which must remain
  valid; use `std::string("a")` to keep the text.
- Copying a `dynamic` copies its value. Assigning replaces the value and its type.
- `as<T>()` requires exactly `T`: an `int` is not a `long`. Another type throws
  `std::bad_any_cast`. `to<T>()` converts between arithmetic types as a
  `static_cast`, and to `std::string`; it does not read numbers in a text.
- `+ - * /` on numbers follow C++: the division of two integers is an integer.
  `bool` and `char` become `int`. `+` also joins two texts. Anything else throws
  `std::runtime_error`, as does the division of integers by zero.
- `==` compares numbers by value (`dynamic(1) == 1.0`), texts by content, and
  otherwise two values of the same type that has `==`. Values of different kinds
  are not equal. `<`, `>`, `<=`, `>=` are for two numbers or two texts and throw
  otherwise.
- `if (value)` tells whether it holds something: `dynamic(0)` is true.
- `<<` writes the value; nothing gives `null`, and a type that cannot be written,
  its name between angle brackets.

## match

- The value is evaluated once. The cases are tried in order; the first that fits
  is executed, then the `match` ends. Several cases may fit: only the first counts.
- Without a case that fits, a statement does nothing, and an expression throws
  `std::runtime_error`.
- In an expression, and in a statement of safe code, these are errors when there is
  no `default`: a missing enumerator when every case is an enumerator of one visible
  enum, a missing `true` or `false`, and a missing alternative when every case is a
  type and the subject a `std::variant`. A case with a guard handles nothing. An enum
  with two names for one value is not verified.
- `default` must be last. A case that does nothing is written `case 1: ;`. Two
  patterns in a row, `case 1: case 2:`, are an error, since they do not mean the
  same as in a `switch`: write `case 1, 2:`.
- Values are compared with `==`; comparing types that have no `==` is a C++ error. Ranges include both ends; a reversed range is empty.
- Type patterns, according to the subject:

| Subject | `T` fits when |
|---|---|
| `dynamic`, `std::any` | it holds exactly a `T` |
| `std::variant` | the alternative held is `T`; a `T` that is not an alternative is a C++ error |
| reference or pointer to a polymorphic class | the object is a `T` or derives from it |
| anything else | its type is `T`: decided by the compiler |

- In a type case, the name of the subject designates the value with this type.
  Modifying it modifies the subject. In other cases it is the subject itself.
- The name is the variable matched, or the one given by `as`. An expression without
  `as` has no name.
- With several types, `A, B:`, the case is compiled once for each: its code must be
  valid for all of them.
- The guard `if (…)` is evaluated only when the pattern fits, with the name already
  bound.
- `break`, `continue` and `return` in a statement act on the enclosing loop and
  function. The braces of a case are optional: each case is a scope.
- The type of an expression is the common type of its cases
  (`std::common_type`), texts giving `std::string`. A case may be `throw …`.

## Null safety

- `p?->m` evaluates `p` once. When it is null, nothing after the `?->` is
  evaluated, including the arguments of a call and the right-hand side of an
  assignment.
- `p` can be a raw or smart pointer, or anything that converts to `bool` and has
  `->`.
- The value when `p` is null is `T()`, where `T` is the type of the member without
  reference; that type then needs a default constructor. A call that returns `void`
  gives nothing.
- In a chain `a?->b?->c`, the first null gives the result of the whole chain.
- When it is used as a value, `p?->m` is a copy of the member.
- `a ?? b`: when `a` is null or empty, `b`; otherwise the value of `a`:
  dereferenced for a `std::optional`, the pointer itself for a pointer, the
  `dynamic` itself. After a `?->` chain, `b` is used only if a link was null, not
  when the member is `0`.
- `b` is evaluated only when it is used. `??` is right-associative and its
  precedence is between `+` and `<<`.

```cpp
int called = 0;
int count() { return ++called; }
struct Box { int n = 0; };

int main() {
    Box* none = nullptr;
    none?->n = count();
    std::cout << called << "\n";                  // prints 0
    std::optional<int> zero = 0;
    std::cout << (zero ?? 5) << "\n";             // prints 0
}
```

## Custom decorators

- The decorated function keeps its name, type and attributes. Recursive calls go
  through the decorator, and so do calls through a pointer to the function.
- The arguments of a decorator are evaluated **at each call** of the function, not
  once at the start of the program.
- `@a @b void f()` executes `a` around `b` around `f`.
- `func(...)` can be called any number of times. It forwards the parameters: an
  argument that cannot be copied is moved, so only call it once with those.
- Around a function that returns a value, a `void` decorator returns the result of
  the last `func(...)`. If it was not called, the result is a value-initialised
  object (a C++ error when there is none).
- A decorator with `func(int a)` can only be applied to a function whose parameters
  have the same types. Its body can read and change `a` before calling `func`.
- A decorator that returns a value replaces the result of the function; it is
  converted to its return type.
- The name is searched from the scope of the function outwards.
- The number of arguments and template arguments is checked by cxxe. Applying a
  decorator to a declaration, constructor, destructor, operator, lambda or variable
  is an error.

```cpp
int uses = 0;
void @tag(int n) -> func(...) { std::cout << n; func(...); }
@tag(++uses) void f() { std::cout << "f"; }

int main() {
    f();
    f();
    std::cout << "\n"; // prints 1f2f
}
```

## Reflection

- Registration happens before the first use of the registry, whatever the order in
  which the files of the program are initialised.
- The name of a class is its qualified name. Two classes with the same name in one
  program are an error of the program: the first registered is kept.
- `factory_new` creates the object with its default constructor and `new`: the
  caller owns it. Converting the result to a pointer of another class throws
  `std::runtime_error`, and destroys the object.
- `get_member` looks in the real class of the object when it is polymorphic, then in
  its registered bases. Reading, writing and calling happen when the result is used.
- Writing converts between arithmetic types and between texts. A value that cannot
  be converted throws. Properties are read and written through their accessors.
- A call chooses the overload by the number of arguments; missing ones take their
  default values. Arguments are converted like written values.
- `@exposed` on a member that is not public is an error.

## Enums

- An enum is described from its declaration: its enumerators in order, including
  those with the same value. `enum_to_string` gives the first name of a value.
- A combination of flags has no name: `enum_to_string` throws
  `std::runtime_error`, `enum_has_value` returns `false`.
- `string_to_enum` is case-sensitive and takes the bare name (`"Red"`).

## Serialization

- Fields are written in the order of their declaration, those of the bases first.
  References, static members and computed properties are not. Fields are read and
  written directly, without calling accessors.
- Reading: an unknown key is ignored; a missing key leaves the field as the default
  constructor made it; a value of the wrong type, or a number that does not fit,
  throws `stde::JsonError` with the path of the field. The object must be
  default-constructible.
- An infinite or undefined number is written `null`.

## Safe code

`safe` applies to the text of the function, class, namespace or block that follows
it, including nested ones; not to the functions it calls. The innermost of `safe`
and `unsafe` wins.

### Errors at translation

- Forbidden: `new`, `delete`, `malloc`, `calloc`, `realloc`, `free`, `alloca`,
  `memcpy`, `memmove`, `memset`, `strcpy`, `strncpy`, `strcat`, `strncat`,
  `sprintf`, `vsprintf`, `gets`, `va_arg`, `setjmp`, `longjmp`, `goto`, `asm`,
  `union`, `reinterpret_cast`, `const_cast`, `static_cast` to a pointer or a
  reference, C casts to a pointer.
- **Moves.** After `std::move(x)` or `std::forward<T>(x)`, the variable `x` cannot be
  used until it is assigned, or refilled by `clear`, `reset`, `assign`, `emplace`,
  `swap` or `resize`. This holds even if the move is only in one of the branches that
  lead there. Numbers, raw pointers and views are copied by a move: they stay usable.
  After `std::move(p)` of a parameter `T&& p`, its members can still be used.
- **Borrows.** A variable declared as a reference, a pointer, an iterator, a
  `std::string_view`, a `std::span`, a lambda with reference captures or a task
  borrows the local variables it is made from. It becomes unusable when one of them
  is moved, destroyed, or modified in a way that may free what is referred to:
  assigned, or passed to a non-`const` method or to a function that takes it by
  non-`const` reference. Assigning an element (`v[0] = 1`) and the methods of the
  standard library that only read do not count. The error is at the first use that
  follows, so a borrow ends with its last use. Changing another member of the object
  is allowed.
- A container cannot be modified in this way inside a range-for that goes through it.
- A function cannot return a reference, a pointer, a view or a lambda that borrows
  one of its variables or parameters passed by value. The address of a local variable
  cannot be stored in a member, a global variable, or an object received by
  reference.
- In a `spawn { }` block or a `parallel for`, a variable declared outside cannot be
  modified, unless it is a `std::atomic`, the code is in a `lock`, or it is an
  element whose index uses a variable of the loop.

What is not verified: aliases created by functions whose arguments are references,
the members of objects used by several methods, and everything done by the
functions called.

### Checks at run time

A failed check throws `stde::SafetyError`, which derives from
`std::runtime_error`. In a `noexcept` function, the program ends.

| Expression | Verified |
|---|---|
| `c[i]` | `0 <= i < size` for C arrays and classes with `size()`; not for maps, whose `[]` adds the key |
| `*p`, `p->x` | not null, for raw, unique and shared pointers; not empty, for `std::optional` |
| `c.front()`, `back()`, `top()`, `pop()`, `pop_back()`, `pop_front()` | the container is not empty |

C++ errors: `p[i]` on a raw pointer, `+ - ++ --` on pointers and iterators,
dereferencing an iterator, and a `string_view` or `span` made from a temporary.

Local variables without an initialiser are initialised with `{}`, and so are the
fields of a safe class that are numbers or pointers.

## own

`own` is written first in the declaration of a local or global variable, a field, or
a parameter of a function or lambda, including in the header of `for` and `if`. It
applies to all the names that the declaration introduces. It is an error on a function
and in a union.

### Copies

The following uses of an `own` variable `x` are errors:

| Use | |
|---|---|
| `auto y = x;`, `T y = x;`, `T y(x);`, `T y{x};` | when `T` is the type of `x` |
| `y = x;` | when `y` has the type of `x` |
| `f(x)` | when the function visible to cxxe takes the parameter by value |
| `v.push_back(x)`, `push`, `insert`, `emplace`, `assign`, `send`…; `std::make_pair(x)`, `make_tuple`, `make_optional`, `async`, `bind` | these keep a copy |
| `{x, y}`, `T{x, y}` | elements of a list, unless a visible constructor takes a reference |
| `[x]`, `[y = x]`, `[=]` using `x` | captures |
| `spawn f(x)` | a task copies its arguments |
| `return x;` | for a field, a global variable or a reference, if the function returns by value |
| `case … => x;` in a `match` expression, `c ? x : y` where one of these uses is an error | |

These are allowed:

- any operation on `x` or through it: `x.f()`, `x[i]`, `*x`, `x + 1`, `x = …`,
  `&x`, `$"{x}"`;
- references, pointers and views: `T& y = x;`, `T* y = &x;`,
  `std::span<int> y = x;`. A reference made directly from `x` cannot be used to copy it
  either;
- moves: `std::move(x)`, `return x;` and `throw x;` for a local variable or a
  parameter;
- conversions to another type: `long y = x;` for an `own int x`;
- for numbers and raw pointers, passing them to a function, returning them and casting
  them: this reads the value.

When the type that receives `x` is written under another name (`using`, `decltype`),
the decision is made by the C++ compiler, with a `static_assert`.

A class with an `own` field, unless it is static or a reference, has a last member
that makes it move-only; it takes no space and an aggregate stays an aggregate. As in
any C++ class, declaring a destructor removes the automatic move: declare
`A(A&&) = default;` too.

### Moves and borrows

The rules on [moves and borrows](#errors-at-translation) of safe code apply to the
`own` local variables and parameters of any function, whether or not it is safe:
using one after it was moved, using a reference, iterator or view after the `own`
variable it comes from was modified, moved or destroyed, or returning such a
reference. Outside of safe code, a pointer obtained by `get()` or from a method that
cxxe does not know is not suspected.

What is not verified: copies made inside the functions that receive a reference, by a
function of a C++ library whose declaration cxxe did not read, by a macro, or through a
pointer to the variable.

## try

`try e` must be the whole initialiser or assigned value of a statement, the operand
of `return`, or a statement of its own. `e` is a `stde::Result`, a `std::optional`,
a `std::expected`, or a type with the same members (`operator bool`, `operator*`,
`error()`, and a static `failure(error)` to return it).

1. `e` is evaluated once, before the left side of the statement.
2. If it holds an error, the function returns: the error, converted to the type of
   error of the function's result; or `std::nullopt` for an optional. Destructors and
   `defer` run as for any `return`.
3. Otherwise the statement uses the value, moved out of `e` when `e` is a temporary
   object.

In a lambda, the type of the result must be written: `[] -> stde::Result<int> { … }`.
A `Result` cannot be propagated from a function that returns an optional, nor the
reverse.

## Tasks

### spawn

- `spawn f(a, b)`: the arguments are evaluated in the current thread, before
  `spawn` returns, and copied or moved into the task. `f` receives them as
  temporaries: a parameter `T&` needs `std::ref`. An argument that cannot be copied
  is passed by reference if it is a variable. The object of a method call
  (`spawn o.f()`) is used by reference.
- `spawn { … }` captures by reference, except the variables declared by value in the
  headers of the enclosing `for` loops, which are copied. `return` gives the result
  of the task.
- The result is a `stde::Task<T>`, with `T` the decayed type returned. As a
  statement of its own, `spawn` is only allowed in a `parallel` block.
- `get()` waits and moves the result out: calling it again throws
  `std::logic_error`. If the task threw, `get()` throws the same exception. An
  exception that nobody asks for is lost.
- The destructor of a `Task`, and assigning to it, wait for the end of its work. The
  end of a task happens before `get()`, `wait()` or the destructor returns: what it
  wrote can then be read.
- Tasks run on a pool of as many threads as the processor runs at once. They start
  in the order of their creation, but there is no guarantee on when. A task that has
  not started when it is waited for runs in the waiting thread; `thread_local`
  variables and thread identifiers are therefore not reliable in a task. The threads
  that wait for a task or a channel are replaced, so that such waits cannot block the
  pool; other waits should be in `stde::blocking`.

### parallel

- `parallel { … }` runs its statements in the current thread. At its end, it waits
  for all the tasks started by the `spawn` statements written in it, then throws the
  first error, in the order of their creation. If an exception leaves the block, it
  waits first.
- `parallel for` accepts `for (T i = a; i < b; i += s)`, with `<`, `<=`, `>`, `>=` or
  `!=` and `++`, `--`, `+=`, `-=` on an integer, or `for (T x : range)`. Another form
  is an error. The bounds, the step and the range are evaluated once.
- The turns are executed in any order, on several threads, including the current
  one. Each turn has its own loop variable. The loop ends when all the turns have.
- `continue` ends a turn. `break`, `return` and `goto` out of the block or loop are
  errors.
- After an exception, the turns that have not started may be skipped; the exception
  is thrown at the end of the loop.

### lock

- `lock (a, b) { … }` locks the mutexes, without a risk of deadlock between them, and
  unlocks them when the block is left in any way. The mutexes are anything with
  `lock`, `try_lock` and `unlock`.
- `spawn`, `parallel` and `lock` do not make shared data safe by themselves: two
  threads using a variable that one of them modifies is undefined, as in C++.
  [Safe code](#safe-code) detects the common cases.

## GPU loops

### gpu for

- `gpu for` accepts the headers of [`parallel for`](#parallel). Two or three of them
  in a row, `gpu for (…) gpu for (…) body`, make a single loop over all the
  combinations; the bounds of one cannot depend on the variable of another.
- The device is chosen by the first loop that runs: a graphics card if there is one,
  a separate one rather than one integrated in the processor. The body is then
  translated for it, once for each loop and device.
- The loop runs on the threads of the processor, like a `parallel for`, when there is
  no card, or when the card lacks something that the loop uses: `double`, integers of
  64 bits, enough memory bindings. This is decided before anything is modified. If
  the card fails while it runs the loop, `stde::GpuError` is thrown.
- `gpu for` returns when all the turns are over, and their results can be read.
- The variables of the program are read once, before the loop. Those that can be used
  are numbers, enums, trivially copyable structs, and containers of these that
  `std::data` and `std::size` accept. Only the elements of containers can be
  modified. A container that is `const` is not copied back. Two containers that share
  a part of their memory send the loop to the processor.
- Two turns that use the same element, one of which modifies it, are undefined, as with
  threads. `stde::atomic_add`, `atomic_min` and `atomic_max` are allowed.
- An index out of the bounds of a container is undefined, as in C++. A `gpu for` is
  therefore an error in [safe code](#safe-code), except in `unsafe`.
- Integers give the same results as in C++. For `float` and `double`, `+ - * /` and
  `sqrt` are those of the card; the other functions of `<cmath>` are less precise
  than on the processor. `NaN` and infinities are respected.

### Reductions

- A number declared outside of the loop can be modified by statements that all have the
  same form: `x += v`, `x -= v`, `++x`, `x++`, `--x`, `x--` (a sum); `x *= v`; `x &= v`;
  `x |= v`; `x ^= v`; `x = std::min(x, v)`; `x = std::max(x, v)`. Its value cannot be
  used in the loop.
- Each turn starts with the neutral value of the operation. The results of the turns are
  combined together, then with the value that the variable had. The order is not
  specified: the sum of `float` values can vary slightly from one device to another.

### @gpu

- `@gpu` applies to a function or operator with its body, outside of a class, whose
  parameters are numbers, structs, or references to containers. It remains an ordinary
  function for the rest of the program.
- Its parameters and `return` follow the rules of C++. It can call other `@gpu`
  functions declared before it, but not itself: a recursive call sends the loop to
  the processor.
- The global variables that it reads have the value that they had when the loop started.
- `match` chooses values, not types. As an expression, it needs a `default`, or all the
  values of an enum.

# Bootstrap of cxxe

An experiment: some parts of the compiler, rewritten in C++Extended. It shows
that the language can carry real code, in the program where a mistake would be
the most visible. The C compiler stays the reference; this branch is not meant
to be merged yet.

| C++Extended | Replaces | Uses |
|---|---|---|
| `Src/Lexer.cppe` | `Lexer/Lexer.c` | `safe`, properties, `match`, named arguments, decorators, interpolated strings |
| `Src/IrDump.cppe` | `Ir/IrDump.c` | `safe`, interpolated strings, `??`, `match` |
| `Src/RuntimeExport.cppe` | `Runtime/RuntimeExport.c` | `safe`, `match` on strings with guards, `??` |
| `Src/CompareLexers.cppe` | (test tool) | `parallel for`, `<guarded>`, `defer`, `@serializable`, `<json>`, `<stopwatch>`, `<file>` |

The other files are those of `Compiler/Src`, unchanged: both languages are linked
together, through the same C headers.

## Build and test

```sh
cmake -S Compiler/Bootstrap -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

1. `cxxe`, the C compiler, is built and translates the files above.
2. They are compiled and linked with the rest of the C sources: `cxxe-bootstrap`.
3. `same_tokens`: both lexers read the repository and must give the same tokens.
4. `same_compiler`: both compilers process every C++Extended file of the
   repository, the sources of the bootstrap included, and must write the same
   C++, errors and intermediate representation. `cxxe-bootstrap` therefore gives
   the C++ it was built from: compiling itself again would change nothing.

The test suite of the language accepts the new compiler too, and
`compare_lexers` any folder:

```sh
python3 Tests/run_tests.py --cxxe build/cxxe-bootstrap
build/compare_lexers /usr/include
```

## What it shows

- **Same result.** No difference on 9,547 files and 15 million tokens
  (`/usr/include` and several open source projects), nor on 20,000 files of
  random fragments (unfinished strings, stray brackets, null bytes).
- **Memory.** `Lexer.c` handles sizes, copies and `realloc` by hand. In
  `Lexer.cppe` the scanner is a `safe class`: no pointer, and every access to the
  source is checked. What must handle C memory is outside `safe`, in the last
  forty lines.
- **Cost.** 4.5 s instead of 3.6 s for these 15 million tokens: about 25 % more in
  the lexer, checks included.

## Defects of the language found by writing it

All are fixed on `main`, with a test:

- a decorator on an `extern "C"` function gave invalid C++;
- the fields of `typedef struct { … } Name;` could not be named: `Name{x=1}`;
- g++ warned about a dangling reference on a checked index (`-Wdangling-reference`).

## Next steps

Good candidates, from the simplest: `Core/Path.c`, `Sema/MatchArms.c`,
`Driver/Migrate.c`. One obstacle first: errors leave the C code with `longjmp`,
which must not cross C++ objects. The parser and the analyses can only follow once
these errors have become exceptions.

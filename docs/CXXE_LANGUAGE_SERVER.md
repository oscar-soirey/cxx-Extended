# Language server

`cxxe-language-server` brings C++Extended to any editor that supports the
[Language Server Protocol](https://microsoft.github.io/language-server-protocol/).
It talks over its standard input and output.

It is built from the modules of the compiler, so its errors are exactly those of
`cxxe`. For the errors of C++ itself, it can compile the generated code with g++
or clang++ on save, and shows the result in the `.cppe` file.

## Features

- Errors while typing; C++ errors on save.
- Completion: members, properties, `Type::`, argument names (`name=`),
  decorators, `stde::` functions. Help on the parameters of a call.
- Hover, go to definition (also in headers), references, renaming (including
  the argument names at the calls), outline, workspace symbols, links on
  `#include`.
- Semantic highlighting.
- `cxxe/generatedCpp`: the C++ generated for an open document. It is a request
  specific to this server: `{textDocument: {uri}}` gives `{ok, text}`.

It is not a complete C++ analysis like clangd: it knows the declarations of the
project files, not the whole standard library.

## Building

```sh
cmake -S Tools/Ls -B build-ls && cmake --build build-ls
```

`Tools/Ls/build.sh` (Linux, macOS) and `Tools\Ls\Build.bat` (Windows, MinGW)
also copy the server into the VS Code extension.

## Using it in an editor

Start `cxxe-language-server` for the files `.cppe` and `.hppe`. Settings are
passed in `initializationOptions`:

| Option | |
|---|---|
| `compilerPath` | path of `cxxe`; the standard headers are next to it |
| `includePaths` | include directories |
| `cppCompiler` | compiler of the check on save, for example `g++`; empty disables it |
| `cppStandard` | `c++20` by default |
| `cppCheck` | `onSave` or `off` |

For Neovim 0.11 and later:

```lua
vim.filetype.add({ extension = { cppe = "cxxe", hppe = "cxxe" } })
vim.lsp.config("cxxe", {
  cmd = { "cxxe-language-server" },
  filetypes = { "cxxe" },
  root_markers = { "CMakeLists.txt", ".git" },
  init_options = { compilerPath = vim.fn.exepath("cxxe"), cppCompiler = "g++" },
})
vim.lsp.enable("cxxe")
```

## Code

The sources are in `Tools/Ls/Src`: `Main.c` (requests), `Analysis.c` (documents
and errors), `Symbols.c` and `Index.c` (declarations of the project),
`Requests.c` (answers), `Protocol.c` and `Json.c`. The tests drive the server as
an editor does: `python3 Tests/language-server/run_lsp_tests.py`.

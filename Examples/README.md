# Examples

Run any of them with `cxxe run`:

```sh
cxxe run Examples/hello.cppe
```

| File | Shows |
|---|---|
| [`hello.cppe`](hello.cppe) | named arguments, `$"…"` strings, `match` expression, `defer` |
| [`dynamic.cppe`](dynamic.cppe) | `dynamic` values and `match` on types |
| [`game.cppe`](game.cppe) | properties, `<event>`, `?->` and `??` |
| [`decorators.cppe`](decorators.cppe) | custom, generic and stacked decorators |
| [`reflection.cppe`](reflection.cppe) | `@register`, `@exposed`, objects created by name, enums |
| [`settings.cppe`](settings.cppe) | `@serializable`, `<json>`, `<file>` |
| [`safe.cppe`](safe.cppe) | `safe` and `unsafe` code |
| [`ownership.cppe`](ownership.cppe) | `own`, `<result>` and `try`, `<checked>`, complete `match` |
| [`gpu.cppe`](gpu.cppe) | `gpu for`, `@gpu`, `stde::GpuArray`, a reduction |

[`CMake/example`](../CMake/example) is a complete CMake project with headers
and a library.

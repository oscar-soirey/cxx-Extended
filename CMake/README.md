# CMake integration

`CXXE.cmake` provides `cxxe_add_executable` and `cxxe_add_library`, which accept
`.cppe` and `.hppe` files. See the
[documentation](../docs/cli.md#cmake), the comments at the top of
[`CXXE.cmake`](CXXE.cmake), and the project in [`example/`](example):

```sh
cd CMake/example
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=../CXXEToolchain.cmake -DCXXE_EXECUTABLE=/path/to/cxxe
cmake --build build
```

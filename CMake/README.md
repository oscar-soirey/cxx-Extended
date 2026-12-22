# CMake integration

One line lets a target contain `.cppe`, `.hppe` and `.he` files:

```cmake
list(APPEND CMAKE_MODULE_PATH "/path/to/cxxe/CMake")
include(CXXE)
add_executable(app src/main.cppe src/util.cpp)
cxxe_enable(app)
```

See the [documentation](../docs/cli.md#cmake), the
[migration guide](../docs/migration.md), the comments of
[`CXXE.cmake`](CXXE.cmake), and the project in [`example/`](example):

```sh
cd CMake/example
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=../CXXEToolchain.cmake -DCXXE_EXECUTABLE=/path/to/cxxe
cmake --build build
```

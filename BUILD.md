# Building

Vita3K uses CMake and a C++20 compiler. See [building.md](building.md) for platform prerequisites and dependency setup.

Clone with submodules and configure from the source root. For the tested Linux configuration, install Qt 6.11.3 and the dependencies described in building.md. Set the Qt prefix to your installation path.

```sh
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.11.3/gcc_64 \
  -DSDL_X11_XTEST=OFF -DUSE_DISCORD_RICH_PRESENCE=OFF
cmake --build build/release --target renderer shader -j2
```

The renderer and shader targets compiled in this configuration. A full application build and hardware testing are separate steps. To build the application, run `cmake --build build/release --target vita3k -j2`.

The upstream presets can be listed with `cmake --list-presets`.

# isère hello world

A starting point for your own [isère](https://github.com/jeeyo/isere) app: HTTP endpoints written in JavaScript, built into firmware for a microcontroller board (or into a Linux binary while you develop).

```
CMakeLists.txt        your project: includes isère, builds the app into firmware
isere_import.cmake    finds isère and sets up the board's toolchain (copied from isère, keep it identical)
app/index.js          the handler: every request that isn't a file in app/
app/config.json       config, the handler's env
isere/                isère, as a git submodule
```

## Get the code

Create your repository with **Use this template** on GitHub, then clone it and check out isère with only the submodules it needs. Don't use `git submodule update --recursive`: it would also pull submodules no board here needs, the largest being a microcontroller SDK and its own submodules.

```sh
git submodule update --init isere
git -C isere submodule update --init 3rdparty/FreeRTOS 3rdparty/quickjs 3rdparty/jerryscript 3rdparty/mbedtls 3rdparty/lwip
```

isère can also live elsewhere: set `ISERE_PATH` (as `-DISERE_PATH=...` or an environment variable). Without a submodule or `ISERE_PATH`, `isere_import.cmake` fetches isère from GitHub at `ISERE_FETCH_FROM_GIT_TAG` (default `main`).

## Build and run on your computer (Linux)

```sh
cmake -B build                       # QuickJS by default; -DJS_RUNTIME=jerryscript for the other engine
cmake --build build
./build/hello_world &
curl http://127.0.0.1:8080/          # hello from isère
```

## Build for a board

The board is chosen when the build directory is created, because it decides the compiler. Use a new build directory per board.

```sh
cmake -B build-k64f -DISERE_BOARD=frdm-k64f -DJS_RUNTIME=jerryscript
cmake --build build-k64f             # build-k64f/hello_world.elf and .bin
```

| Board | `ISERE_BOARD` | Engine | Notes |
|---|---|---|---|
| NXP FRDM-K64F | `frdm-k64f` | `jerryscript` (QuickJS does not fit its 256 KB of RAM) | Needs `arm-none-eabi-gcc`: on `PATH`, in `ARM_TOOLCHAIN_PATH`, or unpacked from Arm's release into a `.toolchain/` folder here. Also needs `3rdparty/lwip`. |
| Linux | `linux` (default) | either | For development and tests. |

Flash the FRDM-K64F through its OpenSDA USB port with OpenOCD:

```sh
openocd -f interface/cmsis-dap.cfg -c "transport select swd" -f target/kx.cfg \
  -c init -c "kinetis mdm halt" -c "program build-k64f/hello_world.elf verify" -c "reset run" -c shutdown
```

The board gets its address by DHCP over Ethernet and prints `isere: ip A.B.C.D` on its UART (115200 baud, the OpenSDA virtual COM port).

## Writing the app

- `app/index.js` answers every request except isère's own `/__version` and `/__metrics` and the other files in `app/`, which are served as they are. It branches on the path itself. `app/config.json` reaches it as `env`.
- Other `*.js` files at the top of `app/` are modules `index.js` imports. A handler exports a Workers-style `fetch(request, env)` or a Lambda-style `handler(event, context)`; `isere.call(module, request)` hands a request to another module's handler.
- More directories can be added: `isere_add_app(hello_world APP_DIRS app more)`. Later directories are laid over earlier ones: a file of the same name replaces the earlier one, and `config.json` keys merge.

A larger example, JWT verification against a cached JWKS, is in `isere/examples/jwks`. isère's [README](https://github.com/jeeyo/isere#readme), [PORTING.md](https://github.com/jeeyo/isere/blob/main/PORTING.md) and [BENCHMARK.md](https://github.com/jeeyo/isere/blob/main/BENCHMARK.md) cover the rest.

## Updating isère

```sh
git -C isere fetch && git -C isere checkout <tag-or-commit>
git -C isere submodule update --init 3rdparty/FreeRTOS 3rdparty/quickjs 3rdparty/jerryscript 3rdparty/mbedtls 3rdparty/lwip
cmp isere_import.cmake isere/cmake/isere_import.cmake || cp isere/cmake/isere_import.cmake .
git commit -am "Update isère"
```

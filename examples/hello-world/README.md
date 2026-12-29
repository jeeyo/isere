# isère hello world

A starting point for your own [isère](https://github.com/jeeyo/isere) app: HTTP endpoints written in JavaScript, built into firmware for a microcontroller board (or into a Linux binary while you develop).

```
CMakeLists.txt        your project: includes isère, builds the app into firmware
isere.json            the app's name, description, version and env
jsconfig.json         types for the editor, from isere/types
app/index.js          the handler: every request that isn't a file in app/
AGENTS.md             for coding agents: what this app is (isère itself is in isere/AGENTS.md)
.github/              CI, and Dependabot, which proposes isère updates as pull requests
isere/                isère, as a git submodule: the runtime, its build and its guides
```

Create your repository with **Use this template** on GitHub, clone it, and check out isère with only the submodules it needs (not `--recursive`, which pulls SDKs no board here needs):

```sh
git submodule update --init isere
git -C isere submodule update --init 3rdparty/FreeRTOS 3rdparty/quickjs 3rdparty/jerryscript 3rdparty/mbedtls 3rdparty/lwip
```

Then build it and ask (on Linux; in Docker on a Mac):

```sh
cmake -B build && cmake --build build
./build/hello_world &
curl http://127.0.0.1:8080/          # hello from isère
```

Everything else is in the isère you just checked out, so it always matches the version your app is pinned to:

- [`isere/AGENTS.md`](https://github.com/jeeyo/isere/blob/main/AGENTS.md): writing an app, the JavaScript available, memory, testing, updating isère
- [`isere/portable/<board>/AGENTS.md`](https://github.com/jeeyo/isere/tree/main/portable): building for a board, flashing it, reading its log
- [`isere/examples/jwks`](https://github.com/jeeyo/isere/tree/main/examples/jwks): a larger app, JWT verification against a cached JWKS

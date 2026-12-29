# isère hello world

A starting point for your own [isère](https://github.com/jeeyo/isere) app: HTTP endpoints written in JavaScript, built into firmware for a microcontroller board (or into a Linux binary while you develop).

```
CMakeLists.txt        your project: includes isère, builds the app into firmware
isere.json            the app's name, description, version and env
jsconfig.json         types for the editor, from isère
package.json          the isère version, from npm: the runtime, its build and its guides
app/index.js          the handler: every request that isn't a file in app/
AGENTS.md             for coding agents: what this app is (isère itself is in node_modules/@jeeyo/isere/AGENTS.md)
.github/              CI, and Dependabot, which proposes isère updates as pull requests
```

Create your repository with **Use this template** on GitHub, clone it, and install isère (Node 22 or later):

```sh
npm install
```

Then build it and ask (on Linux; in Docker on a Mac):

```sh
cmake -B build && cmake --build build
./build/hello_world &
curl http://127.0.0.1:8080/          # hello from isère
```

Everything else is in the isère you just installed (`node_modules/@jeeyo/isere`), so it always matches the version your app uses:

- [`AGENTS.md`](https://github.com/jeeyo/isere/blob/main/AGENTS.md): writing an app, the JavaScript available, memory, testing, updating isère
- [`portable/<board>/AGENTS.md`](https://github.com/jeeyo/isere/tree/main/portable): building for a board, flashing it, reading its log
- [`examples/jwks`](https://github.com/jeeyo/isere/tree/main/examples/jwks): a larger app, JWT verification against a cached JWKS

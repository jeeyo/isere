# hello-world

This repository is an [isère](https://github.com/jeeyo/isere) app. **Run `npm install`, then read `node_modules/@jeeyo/isere/AGENTS.md` first**: it is how every isère app works (layout, `isere.json`, handlers, the JavaScript available, memory on a board, building, testing, updating isère), and it comes with the isère version this app has installed. This file covers only what is particular to this app; replace it with your own app's when you start from the template.

## What it is

The starting point for a new app: one endpoint that greets.

| | |
|---|---|
| `GET /` | `<greeting> from isère`, as `text/plain` |
| anything else | 404 |

## Files

```
app/index.js          the handler: GET / and a 404 for everything else
isere.json            name hello-world, env.greeting ("hello")
jsconfig.json         types for the editor, from isère
package.json          the isère version (package-lock.json pins it)
CMakeLists.txt        builds the target hello_world (Linux: build/hello_world; board: build-k64f/hello_world.elf)
.github/workflows/    CI: runs the app on Linux with both engines and asks for the greeting, builds the FRDM-K64F firmware
```

## Checking a change

```sh
npm install
cmake -B build -DISERE_JS_ENGINE=jerryscript && cmake --build build -j
./build/hello_world &
curl http://127.0.0.1:8080/        # hello from isère
```

When you make this template your own app: rename the target in `CMakeLists.txt` and the name in `isere.json`, describe the app here (what it is, its endpoints, its files, its config, how to test it), and leave everything that is true of every isère app to `node_modules/@jeeyo/isere/AGENTS.md`.

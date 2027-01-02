# Patches to third-party libraries

Fixes isère needs in a library it takes as a submodule, kept here until upstream has them. `cmake/isere.cmake` applies `patches/<library>/*.patch` to `3rdparty/<library>` at configure time, in name order. A patch that is already applied is skipped, so the submodule shows as modified in `git status`. That is expected; don't commit it.

To change a library: edit it in `3rdparty/<library>`, then `git -C 3rdparty/<library> diff > patches/<library>/NNNN-what-it-fixes.patch`. When the submodule is bumped to a commit that includes a fix, delete its patch.

| Patch | What it fixes |
|---|---|
| `jerryscript/0001-release-async-promise-on-abort.patch` | An async function aborted (by the handler deadline) after it has resumed from an `await` kept a reference to its own promise, so the promise and everything its `.then` reactions hold (about 240 B per request in isère) were never freed. `opfunc_resume_executable_object` takes that reference before resuming. It is handed over at `VM_OC_ASYNC_EXIT`, which an abort unwinds past. |
| `jerryscript/0002-avoid-large-repeat-temporary.patch` | Builds a large `String.prototype.repeat()` result directly in its final storage, avoiding a temporary buffer as large as the result. |
| `quickjs/0001-carry-request-context-in-promise-reactions.patch` | Carries the isère request or cron ID from the point a promise reaction is registered to the job that executes it, including native `await` continuations. |
| `quickjs/0002-smaller-heap-options.patch` | Two build options for boards, off by default: `JS_ARENA_SIZE` sets the size of the arenas QuickJS groups small blocks in (4 KiB, of which an app leaves dozens partly empty), and `ISERE_NO_FUNCTION_SOURCE` drops the source text it keeps of every function for `toString()`. |

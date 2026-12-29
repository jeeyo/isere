// What an isère app can use, for editors and TypeScript: the globals of src/prelude.js,
// 'isere:sockets' and 'isere:postgres'. An app gets it by extending jsconfig.app.json, next to
// this file. AGENTS.md describes the behaviour; keep the two and tests/types in step.
//
// Needs TypeScript 5.7 or later.

/// <reference path="./globals.d.ts" />
/// <reference path="./sockets.d.ts" />
/// <reference path="./postgres.d.ts" />

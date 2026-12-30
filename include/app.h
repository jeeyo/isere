#ifndef ISERE_APP_H_
#define ISERE_APP_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>

#include "cron_match.h"

// The application served by isère, embedded at build time from one or more app
// directories (see tools/bundle_app.cmake): index.js handles every request, the
// other top-level *.js files are modules it imports, and every other file is
// served as it is at its path.

typedef struct {
  const char *name;         // file name, also the import specifier ("./jwt.js" -> "jwt.js")
  const char *source;
  uint32_t source_len;
} isere_app_module_t;

typedef enum {
  ISERE_ROUTE_JS = 0,       // index.js, for every path that isn't a static file
  ISERE_ROUTE_STATIC,       // a file served as is, without touching a JS engine
} isere_route_kind_t;

// What httpd matches a request against, generated from the app's files: one route
// per static file, then index.js last with path "*". There is no routing table to
// write; apps branch on the path in index.js.
typedef struct {
  const char *method;       // "GET" for static files (HEAD too), "*" for index.js
  const char *path;         // a static file's exact path, or "*"
  isere_route_kind_t kind;
  int module;               // ISERE_ROUTE_JS: index into modules
  const char *content_type; // ISERE_ROUTE_STATIC
  const char *data;         // ISERE_ROUTE_STATIC
  uint32_t data_len;
} isere_app_route_t;

typedef struct {
  const isere_app_module_t *modules;
  uint32_t num_modules;
  const isere_app_route_t *routes;
  uint32_t num_routes;
  const char *config;       // JSON object: "env" in isere.json
  uint32_t config_len;
  const char *prelude;      // src/prelude.js, shared by both engines
  uint32_t prelude_len;
  const isere_app_module_t *prelude_parts;  // src/prelude/*.js, compiled on first use
  uint32_t num_prelude_parts;
  // the static files again, in flash; JS reads slices with isere.asset(name).read(offset,
  // length), so only what it reads enters the JS heap
  const isere_app_module_t *assets;
  uint32_t num_assets;
  // from isere.json at the project's root (name defaults to the CMake target)
  const char *name;
  const char *description;
  const char *version;
  // CA certificates for TLS (PEM, NUL-terminated; ca_pem_len excludes the NUL), from
  // isere_add_app(... CA_FILE <pem>); NULL without one
  const char *ca_pem;
  uint32_t ca_pem_len;
  // "triggers": { "crons": [...] } in isere.json
  const isere_cron_t *crons;
  uint32_t num_crons;
} isere_app_t;

extern const isere_app_t isere_app;

// the asset with this name, or NULL
const isere_app_module_t *isere_app_asset(const char *name, size_t name_len);

// the build this firmware was made from, served at /__version; each app generates it
// (cmake/build_info.c.in), so it can differ between apps built from one isère core
extern const char isere_build_id[];

#ifdef __cplusplus
}
#endif

#endif /* ISERE_APP_H_ */

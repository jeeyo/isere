# Embeds isère's application into C:
#   cmake -DAPP_DIRS="dir1|dir2" [-DMANIFEST=isere.json] [-DAPP_TARGET=name] [-DCA_FILE=roots.pem]
#         [-DLIB_DIR=lib] -DPRELUDE=file -DOUTPUT=app_bundle.c -P bundle_app.cmake
#
# The manifest, isere.json at the project's root (not in an app directory), describes the app:
#   { "name": "my-app", "description": "...", "version": "1.0.0", "env": { ... },
#     "triggers": { "crons": ["*/5 * * * *"] } }
# all optional: name defaults to the target, env (the handler's env) to {}. The crons are read
# by tools/cron.cmake; at their times isère calls the default export's scheduled(). "nodes", the
# devices that share them, is cmake/nodes.cmake's.
#
# Every file in an app directory is served or run; what a file is follows from where it is:
#   index.js             the handler: every request that isn't a static file or a built-in
#                        (/__version, /__metrics) goes to its default export's fetch()
#   *.js (at the top)    modules index.js and each other import, by file name ("./jwt.js")
#   everything else      static files, served as they are at their path (app/a/b.txt at
#                        /a/b.txt, GET and HEAD only) and readable from JS with isere.asset();
#                        an index.html is also served at its directory (app/index.html at /,
#                        app/docs/index.html at /docs/)
# Names starting with "." are left out (.gitignore, .DS_Store, .claude/), except .well-known/.
#
# isère's own libraries (LIB_DIR/<name>.js) are modules imported as 'isere:<name>', embedded
# only when a module of the app imports them: import postgres from 'isere:postgres'.
#
# With several directories, later ones are laid over earlier ones: a file of the same name
# replaces the earlier one. That lets a test app add endpoints to an example by replacing
# its index.js.

cmake_minimum_required(VERSION 3.19)

include("${CMAKE_CURRENT_LIST_DIR}/cron.cmake")

# the list arrives |-separated, since ; doesn't survive the custom command
string(REPLACE "|" ";" APP_DIRS "${APP_DIRS}")

function(c_bytes file out_var)
  file(READ "${file}" hex HEX)
  string(LENGTH "${hex}" hex_len)
  math(EXPR n "${hex_len} / 2")
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
  # one NUL after the data, so engines that want a terminated source get one; lengths exclude it
  set(${out_var} "${bytes}0x00" PARENT_SCOPE)
  set(${out_var}_LEN ${n} PARENT_SCOPE)
endfunction()

function(c_string value out_var)
  string(REPLACE "\\" "\\\\" value "${value}")
  string(REPLACE "\"" "\\\"" value "${value}")
  string(REPLACE "\n" "\\n" value "${value}")
  string(REPLACE "\r" "\\r" value "${value}")
  set(${out_var} "\"${value}\"" PARENT_SCOPE)
endfunction()

function(content_type name out_var)
  string(REGEX MATCH "\\.[^./]+$" ext "${name}")
  string(TOLOWER "${ext}" ext)
  # (a CMake list splits at ;, so text types get their charset after the lookup)
  set(types
    .html text/html .htm text/html .txt text/plain .md text/markdown
    .css text/css .js text/javascript .mjs text/javascript
    .json "application/json" .xml "application/xml" .webmanifest "application/manifest+json"
    .svg "image/svg+xml" .png "image/png" .jpg "image/jpeg" .jpeg "image/jpeg" .gif "image/gif"
    .webp "image/webp" .ico "image/x-icon" .wasm "application/wasm" .pdf "application/pdf"
    .woff "font/woff" .woff2 "font/woff2")
  set(type "application/octet-stream")
  if(ext)
    list(FIND types "${ext}" i)
    if(i GREATER_EQUAL 0)
      math(EXPR i "${i} + 1")
      list(GET types ${i} type)
    endif()
  endif()
  if(type MATCHES "^text/")
    string(APPEND type "; charset=utf-8")
  endif()
  set(${out_var} "${type}" PARENT_SCOPE)
endfunction()

# name -> source path, for modules and static files; later directories replace earlier ones
set(module_names "")
set(module_paths "")
set(file_names "")
set(file_paths "")
# the manifest: name, description, version and env
set(app_name "${APP_TARGET}")
set(app_description "")
set(app_version "")
set(config "{}")
set(cron_entries "")
set(num_crons 0)

# "triggers": { "crons": [...] } into cron_entries and num_crons
macro(read_triggers)
  string(JSON n_triggers LENGTH "${manifest}" triggers)
  string(JSON crons_type ERROR_VARIABLE err TYPE "${manifest}" triggers crons)
  if(err OR NOT crons_type STREQUAL "ARRAY" OR NOT n_triggers EQUAL 1)
    message(FATAL_ERROR "${MANIFEST}: \"triggers\" takes only \"crons\", an array: { \"crons\": [\"*/5 * * * *\"] }")
  endif()
  string(JSON num_crons LENGTH "${manifest}" triggers crons)
  if(num_crons GREATER 32)
    message(FATAL_ERROR "${MANIFEST}: ${num_crons} crons, and isère takes at most 32")
  endif()
  set(cron_i 0)
  set(cron_seen "")
  while(cron_i LESS num_crons)
    string(JSON cron_type TYPE "${manifest}" triggers crons ${cron_i})
    string(JSON cron GET "${manifest}" triggers crons ${cron_i})
    if(NOT cron_type STREQUAL "STRING")
      message(FATAL_ERROR "${MANIFEST}: a cron must be a string, not ${cron}")
    endif()
    isere_cron_compile("${cron}" cron_entry cron_error)
    if(cron_error)
      message(FATAL_ERROR "${MANIFEST}: the cron \"${cron}\" is wrong: ${cron_error}")
    endif()
    if(cron IN_LIST cron_seen)
      message(FATAL_ERROR "${MANIFEST}: the cron \"${cron}\" is there twice")
    endif()
    list(APPEND cron_seen "${cron}")
    string(APPEND cron_entries "  ${cron_entry},\n")
    math(EXPR cron_i "${cron_i} + 1")
  endwhile()
endmacro()

if(MANIFEST)
  file(READ "${MANIFEST}" manifest)
  string(JSON type ERROR_VARIABLE err TYPE "${manifest}")
  if(err OR NOT type STREQUAL "OBJECT")
    message(FATAL_ERROR "${MANIFEST} must hold a JSON object: ${err}")
  endif()
  string(JSON n LENGTH "${manifest}")
  if(n GREATER 0)
    math(EXPR last "${n} - 1")
    foreach(i RANGE ${last})
      string(JSON key MEMBER "${manifest}" ${i})
      string(JSON type TYPE "${manifest}" "${key}")
      if(key STREQUAL "env")
        if(NOT type STREQUAL "OBJECT")
          message(FATAL_ERROR "${MANIFEST}: \"env\" must be an object")
        endif()
        string(JSON config GET "${manifest}" env)
      elseif(key STREQUAL "triggers")
        read_triggers()
      elseif(key STREQUAL "nodes")
        # read by cmake/nodes.cmake, since they decide what is built
      elseif(key MATCHES "^(name|description|version)$")
        if(NOT type STREQUAL "STRING")
          message(FATAL_ERROR "${MANIFEST}: \"${key}\" must be a string")
        endif()
        string(JSON app_${key} GET "${manifest}" "${key}")
      else()
        message(FATAL_ERROR "${MANIFEST}: unknown key \"${key}\" (isere.json takes name, description, version, env, triggers and nodes)")
      endif()
    endforeach()
  endif()
endif()
# name and version go into /__version's JSON as they are, so they are kept to plain characters
if(NOT app_name MATCHES "^[A-Za-z0-9._@/-]*$")
  message(FATAL_ERROR "${MANIFEST}: \"name\" may only use letters, digits and . _ - @ /")
endif()
if(NOT app_version MATCHES "^[A-Za-z0-9.+_-]*$")
  message(FATAL_ERROR "${MANIFEST}: \"version\" may only use letters, digits and . + _ -")
endif()

foreach(dir IN LISTS APP_DIRS)
  if(NOT IS_DIRECTORY "${dir}")
    message(FATAL_ERROR "app directory ${dir} does not exist")
  endif()
  file(GLOB_RECURSE files RELATIVE "${dir}" LIST_DIRECTORIES false "${dir}/*")
  list(SORT files)
  foreach(rel IN LISTS files)
    # leave out dotfiles and dot-directories, except .well-known
    string(REPLACE "/.well-known/" "/" check "/${rel}")
    if(check MATCHES "/\\.")
      continue()
    endif()

    if(rel MATCHES "^[^/]+\\.js$")
      list(FIND module_names "${rel}" i)
      if(i GREATER_EQUAL 0)
        list(REMOVE_AT module_names ${i})
        list(REMOVE_AT module_paths ${i})
      endif()
      list(APPEND module_names "${rel}")
      list(APPEND module_paths "${dir}/${rel}")
    else()
      list(FIND file_names "${rel}" i)
      if(i GREATER_EQUAL 0)
        list(REMOVE_AT file_names ${i})
        list(REMOVE_AT file_paths ${i})
      endif()
      list(APPEND file_names "${rel}")
      list(APPEND file_paths "${dir}/${rel}")
    endif()
  endforeach()
endforeach()

list(FIND module_names "index.js" index_module)
if(index_module LESS 0)
  message(FATAL_ERROR "no app directory has an index.js, the handler for every request: ${APP_DIRS}")
endif()

# isère's libraries that the app's modules import by name; index.js's place in the list stays
if(LIB_DIR)
  set(app_paths ${module_paths})
  file(GLOB libs "${LIB_DIR}/*.js")
  list(SORT libs)
  foreach(lib IN LISTS libs)
    get_filename_component(lib_name "${lib}" NAME_WE)
    foreach(path IN LISTS app_paths)
      file(READ "${path}" source)
      if(source MATCHES "(from|import)[ \t\r\n]*['\"]${lib_name}['\"]")
        message(FATAL_ERROR "${path}: isère's ${lib_name} is imported as 'isere:${lib_name}'")
      endif()
      if(source MATCHES "(from|import)[ \t\r\n]*['\"]isere:${lib_name}['\"]")
        list(APPEND module_names "isere:${lib_name}")
        list(APPEND module_paths "${lib}")
        break()
      endif()
    endforeach()
  endforeach()
endif()

# a run without a handler would only fail when it is due
if(num_crons GREATER 0)
  set(has_scheduled OFF)
  foreach(path IN LISTS module_paths)
    file(READ "${path}" source)
    if(source MATCHES "scheduled")
      set(has_scheduled ON)
    endif()
  endforeach()
  if(NOT has_scheduled)
    message(FATAL_ERROR "${MANIFEST} has crons, but index.js has no scheduled(controller, env, ctx) for them to call")
  endif()
else()
  set(cron_entries "  { NULL, 0, 0, 0, 0, 0, 0, 0, 0 },\n")
endif()

set(arrays "")
set(module_entries "")
list(LENGTH module_names num_modules)
math(EXPR last "${num_modules} - 1")
foreach(i RANGE ${last})
  list(GET module_names ${i} name)
  list(GET module_paths ${i} path)
  c_bytes("${path}" bytes)
  string(APPEND arrays "static const char __module_${i}[] = { ${bytes} };\n")
  c_string("${name}" name)
  string(APPEND module_entries "  { ${name}, __module_${i}, ${bytes_LEN} },\n")
endforeach()

# each static file is stored once and listed twice: as an asset for isere.asset(), and as a
# route that serves it (an index.html as two: its own path and its directory's); index.js
# comes last and takes every other path
set(asset_entries "")
set(route_entries "")
set(num_routes 1)
list(LENGTH file_names num_files)
if(num_files GREATER 0)
  math(EXPR last "${num_files} - 1")
  foreach(i RANGE ${last})
    list(GET file_names ${i} name)
    list(GET file_paths ${i} path)
    c_bytes("${path}" bytes)
    string(APPEND arrays "static const char __file_${i}[] = { ${bytes} };\n")
    content_type("${name}" type)
    c_string("${type}" type)
    set(urls "/${name}")
    if(name MATCHES "(^|/)index\\.html$")
      string(REGEX REPLACE "index\\.html$" "" dir_url "/${name}")
      list(APPEND urls "${dir_url}")
    endif()
    c_string("${name}" name)
    string(APPEND asset_entries "  { ${name}, __file_${i}, ${bytes_LEN} },\n")
    foreach(url IN LISTS urls)
      c_string("${url}" url)
      string(APPEND route_entries "  { \"GET\", ${url}, ISERE_ROUTE_STATIC, -1, ${type}, __file_${i}, ${bytes_LEN} },\n")
      math(EXPR num_routes "${num_routes} + 1")
    endforeach()
  endforeach()
else()
  set(asset_entries "  { NULL, NULL, 0 },\n")
endif()
string(APPEND route_entries "  { \"*\", \"*\", ISERE_ROUTE_JS, ${index_module}, NULL, NULL, 0 },\n")

file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/config.json.tmp" "${config}")
c_bytes("${CMAKE_CURRENT_BINARY_DIR}/config.json.tmp" config_bytes)
file(REMOVE "${CMAKE_CURRENT_BINARY_DIR}/config.json.tmp")
c_bytes("${PRELUDE}" prelude_bytes)

# the prelude's lazily loaded parts: src/prelude/<name>.js
get_filename_component(prelude_dir "${PRELUDE}" DIRECTORY)
file(GLOB part_files RELATIVE "${prelude_dir}/prelude" "${prelude_dir}/prelude/*.js")
list(SORT part_files)
set(part_entries "")
set(part_index 0)
foreach(part IN LISTS part_files)
  c_bytes("${prelude_dir}/prelude/${part}" bytes)
  string(APPEND arrays "static const char __part_${part_index}[] = { ${bytes} };\n")
  string(REGEX REPLACE "\\.js$" "" part_name "${part}")
  string(APPEND part_entries "  { \"${part_name}\", __part_${part_index}, ${bytes_LEN} },\n")
  math(EXPR part_index "${part_index} + 1")
endforeach()
if(part_index EQUAL 0)
  set(part_entries "  { NULL, NULL, 0 },\n")
endif()

# CA certificates for TLS, in flash in place of a file (boards have no file system)
if(CA_FILE)
  file(READ "${CA_FILE}" ca_text)
  string(FIND "${ca_text}" "-----BEGIN CERTIFICATE-----" ca_begin)
  if(ca_begin LESS 0)
    message(FATAL_ERROR "CA_FILE ${CA_FILE} has no PEM certificate (-----BEGIN CERTIFICATE-----)")
  endif()
  c_bytes("${CA_FILE}" ca_bytes)
  string(APPEND arrays "static const char __ca_pem[] = { ${ca_bytes} };\n")
  set(ca_entry "__ca_pem, ${ca_bytes_LEN}")
else()
  set(ca_entry "NULL, 0")
endif()

c_string("${app_name}" app_name_c)
c_string("${app_description}" app_description_c)
c_string("${app_version}" app_version_c)

file(WRITE "${OUTPUT}.tmp" "/* generated by tools/bundle_app.cmake from: ${APP_DIRS} ${MANIFEST} */
#include <stddef.h>
#include \"app.h\"

${arrays}
static const char __config[] = { ${config_bytes} };
static const char __prelude[] = { ${prelude_bytes} };

static const isere_app_module_t __modules[] = {
${module_entries}};

static const isere_app_route_t __routes[] = {
${route_entries}};

static const isere_app_module_t __prelude_parts[] = {
${part_entries}};

static const isere_app_module_t __assets[] = {
${asset_entries}};

static const isere_cron_t __crons[] = {
${cron_entries}};

const isere_app_t isere_app = {
  __modules, ${num_modules},
  __routes, ${num_routes},
  __config, ${config_bytes_LEN},
  __prelude, ${prelude_bytes_LEN},
  __prelude_parts, ${part_index},
  __assets, ${num_files},
  ${app_name_c}, ${app_description_c}, ${app_version_c},
  ${ca_entry},
  __crons, ${num_crons},
};
")
# only touch the output when it changes, so unrelated edits don't rebuild it
file(COPY_FILE "${OUTPUT}.tmp" "${OUTPUT}" ONLY_IF_DIFFERENT)
file(REMOVE "${OUTPUT}.tmp")

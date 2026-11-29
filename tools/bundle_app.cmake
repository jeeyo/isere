# Embeds isère's application into C: cmake -DAPP_DIRS="dir1|dir2" -DPRELUDE=file -DOUTPUT=app_bundle.c -P bundle_app.cmake
#
# An app directory has no manifest. What a file is follows from where it is:
#   index.js             the handler: every request that isn't a static file or a built-in
#                        (/__version, /__metrics) goes to its default export's fetch()
#   *.js (at the top)    modules index.js and each other import, by file name ("./jwt.js")
#   config.json          optional; its object becomes the handler's env (not served)
#   everything else      static files, served as they are at their path (app/a/b.txt at
#                        /a/b.txt, GET and HEAD only) and readable from JS with isere.asset()
# Names starting with "." are left out (.gitignore, .DS_Store, .claude/), except .well-known/.
#
# With several directories, later ones are laid over earlier ones: a file of the same name
# replaces the earlier one, and config.json keys are merged, later ones winning. That lets
# a test app add endpoints to an example by replacing its index.js.

cmake_minimum_required(VERSION 3.19)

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
  set(${out_var} "\"${value}\"" PARENT_SCOPE)
endfunction()

function(content_type name out_var)
  string(REGEX MATCH "\\.[^./]+$" ext "${name}")
  string(TOLOWER "${ext}" ext)
  set(types
    .html "text/html; charset=utf-8" .htm "text/html; charset=utf-8"
    .txt "text/plain; charset=utf-8" .md "text/markdown; charset=utf-8"
    .css "text/css; charset=utf-8" .js "text/javascript; charset=utf-8" .mjs "text/javascript; charset=utf-8"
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
  set(${out_var} "${type}" PARENT_SCOPE)
endfunction()

# name -> source path, for modules and static files; later directories replace earlier ones
set(module_names "")
set(module_paths "")
set(file_names "")
set(file_paths "")
set(config "{}")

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

    if(rel STREQUAL "config.json")
      file(READ "${dir}/config.json" json)
      string(JSON type ERROR_VARIABLE err TYPE "${json}")
      if(err OR NOT type STREQUAL "OBJECT")
        message(FATAL_ERROR "${dir}/config.json must hold a JSON object")
      endif()
      string(JSON n LENGTH "${json}")
      if(n GREATER 0)
        math(EXPR last "${n} - 1")
        foreach(i RANGE ${last})
          string(JSON key MEMBER "${json}" ${i})
          string(JSON value GET "${json}" "${key}")
          string(JSON type TYPE "${json}" "${key}")
          if(type STREQUAL "STRING")
            # GET unquotes strings; SET wants JSON
            string(REPLACE "\\" "\\\\" value "${value}")
            string(REPLACE "\"" "\\\"" value "${value}")
            set(value "\"${value}\"")
          endif()
          string(JSON config SET "${config}" "${key}" "${value}")
        endforeach()
      endif()
    elseif(rel MATCHES "^[^/]+\\.js$")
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
# route that serves it; index.js comes last and takes every other path
set(asset_entries "")
set(route_entries "")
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
    c_string("/${name}" url)
    c_string("${name}" name)
    string(APPEND asset_entries "  { ${name}, __file_${i}, ${bytes_LEN} },\n")
    string(APPEND route_entries "  { \"GET\", ${url}, ISERE_ROUTE_STATIC, -1, ${type}, __file_${i}, ${bytes_LEN} },\n")
  endforeach()
else()
  set(asset_entries "  { NULL, NULL, 0 },\n")
endif()
string(APPEND route_entries "  { \"*\", \"*\", ISERE_ROUTE_JS, ${index_module}, NULL, NULL, 0 },\n")
math(EXPR num_routes "${num_files} + 1")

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

file(WRITE "${OUTPUT}.tmp" "/* generated by tools/bundle_app.cmake from: ${APP_DIRS} */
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

const isere_app_t isere_app = {
  __modules, ${num_modules},
  __routes, ${num_routes},
  __config, ${config_bytes_LEN},
  __prelude, ${prelude_bytes_LEN},
  __prelude_parts, ${part_index},
  __assets, ${num_files},
};
")
# only touch the output when it changes, so unrelated edits don't rebuild it
file(COPY_FILE "${OUTPUT}.tmp" "${OUTPUT}" ONLY_IF_DIFFERENT)
file(REMOVE "${OUTPUT}.tmp")

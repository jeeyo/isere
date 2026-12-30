// include/storage.h against a model of what it should hold: random writes, removes and
// reopenings. On a simulated device (DEVICE_SIM) the power also goes, at any write or erase;
// afterwards the storage must open again with what it had, or with the change under way.
//
// Usage: storage-files <directory> [seed] [rounds]
//        storage-device-<cache size> <flash|block> <write size> <sector size> <sectors> [seed] [rounds]

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "storage.h"
#ifdef DEVICE_SIM
#include "device_sim.h"
#endif

static unsigned seed = 1, round_;

#define CHECK(cond) do { if (!(cond)) { \
  fprintf(stderr, "%s:%d: seed %u round %u: %s\n", __FILE__, __LINE__, seed, round_, #cond); abort(); } } while (0)

unsigned rnd(unsigned n)
{
  static unsigned long long state;
  if (state == 0) state = 0x9e3779b97f4a7c15ull * (seed + 1);
  state ^= state << 13;
  state ^= state >> 7;
  state ^= state << 17;
  return (unsigned)((state >> 20) % n);
}

// ---------------------------------------------------------------------------
// what the storage should hold

#define NAMES 12
#define MAX_LEN 9000
typedef struct { int exists; size_t len; uint8_t data[MAX_LEN]; } file_t;
static file_t model[NAMES], change;
static size_t max_len;

static const char *name_of(unsigned i)
{
  static char names[NAMES][ISERE_STORAGE_NAME_MAX + 1];
  // one of the greatest length
  if (names[i][0] == '\0') snprintf(names[i], sizeof(names[i]), i == 0 ? "%031u" : "log-%u.x_Y", i);
  return names[i];
}

static int holds(unsigned i, const file_t *f)
{
  size_t len = 0;
  int rv = isere_storage_size(name_of(i), &len);
  if (!f->exists) {
    CHECK(rv == ISERE_STORAGE_OK || rv == ISERE_STORAGE_NOT_FOUND);
    return rv == ISERE_STORAGE_NOT_FOUND;
  }
  if (rv != ISERE_STORAGE_OK || len != f->len) return 0;
  static uint8_t buf[MAX_LEN];
  CHECK(isere_storage_read(name_of(i), 0, buf, len) == ISERE_STORAGE_OK);
  return memcmp(buf, f->data, len) == 0;
}

static unsigned listed;
static void on_file(void *arg, const char *name)
{
  unsigned i = 0;
  while (i < NAMES && strcmp(name_of(i), name) != 0) i++;
  CHECK(i < NAMES && model[i].exists && !(listed & 1u << i));
  listed |= 1u << i;
}

static void check_all(void)
{
  unsigned n = 0;
  for (unsigned i = 0; i < NAMES; i++) {
    CHECK(holds(i, &model[i]));
    n += model[i].exists;
  }
  listed = 0;
  CHECK(isere_storage_list(on_file, NULL) == ISERE_STORAGE_OK);
  CHECK((unsigned)__builtin_popcount(listed) == n);
}

static void check_errors(void)
{
  size_t len;
  uint8_t c;
  isere_storage_part_t part = { "x", 1 };
  static const char *const bad[] = { "", ".", "..", ".new", "a/b", "a b", "é", "01234567890123456789012345678901" };
  for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
    CHECK(isere_storage_write(bad[i], &part, 1) == ISERE_STORAGE_INVALID);
    CHECK(isere_storage_size(bad[i], &len) == ISERE_STORAGE_INVALID);
    CHECK(isere_storage_read(bad[i], 0, &c, 1) == ISERE_STORAGE_INVALID);
    CHECK(isere_storage_remove(bad[i]) == ISERE_STORAGE_INVALID);
  }
  CHECK(isere_storage_open() == ISERE_STORAGE_BUSY);
  CHECK(isere_storage_size("absent", &len) == ISERE_STORAGE_NOT_FOUND);
  CHECK(isere_storage_read("absent", 0, &c, 1) == ISERE_STORAGE_NOT_FOUND);
  CHECK(isere_storage_remove("absent") == ISERE_STORAGE_OK);

  CHECK(isere_storage_write("three", (isere_storage_part_t[]){ { "a", 1 }, { NULL, 0 }, { "bc", 2 } }, 3) == 0);
  char abc[4] = "";
  CHECK(isere_storage_read("three", 0, abc, 3) == 0 && strcmp(abc, "abc") == 0);
  CHECK(isere_storage_read("three", 2, &c, 1) == 0 && c == 'c');
  CHECK(isere_storage_read("three", 3, &c, 0) == 0);
  CHECK(isere_storage_read("three", 3, &c, 1) == ISERE_STORAGE_INVALID);
  CHECK(isere_storage_read("three", 1, abc, 3) == ISERE_STORAGE_INVALID);
  CHECK(isere_storage_read("three", (size_t)-1, abc, 2) == ISERE_STORAGE_INVALID);
  CHECK(isere_storage_write("three", NULL, 0) == 0);
  CHECK(isere_storage_size("three", &len) == 0 && len == 0);
  CHECK(isere_storage_remove("three") == 0);

  isere_storage_close();
  CHECK(isere_storage_write("three", &part, 1) == ISERE_STORAGE_INVALID);
  CHECK(isere_storage_sync() == ISERE_STORAGE_INVALID);
  CHECK(isere_storage_list(on_file, NULL) == ISERE_STORAGE_INVALID);
  CHECK(isere_storage_open() == ISERE_STORAGE_OK);
}

#ifdef DEVICE_SIM
static unsigned long cuts, read_errors;
static unsigned filled;
#endif
static unsigned long full;

static void one_round(void)
{
  unsigned i = rnd(NAMES);
  change.exists = rnd(4) != 0;
  change.len = 0;
  if (change.exists) {
    // mostly small, as a log's entries are
    change.len = rnd(rnd(4) == 0 ? (unsigned)max_len : 200);
    for (size_t b = 0; b < change.len; b++) change.data[b] = (uint8_t)rnd(256);
  }
#ifdef DEVICE_SIM
  int bad_read = rnd(10) == 0;
  if (bad_read) sim_read_error_in = 1 + (int)rnd(30);
  else if (rnd(3) == 0) sim_cut_in = 1 + (int)rnd(rnd(2) ? 4 : 40);
#endif

  int rv;
  if (change.exists) {
    size_t half = change.len / 2;
    isere_storage_part_t parts[] = { { change.data, half }, { change.data + half, change.len - half } };
    rv = isere_storage_write(name_of(i), parts, 2);
  } else {
    rv = isere_storage_remove(name_of(i));
  }
  if (rv == ISERE_STORAGE_OK) rv = isere_storage_sync();

#ifdef DEVICE_SIM
  if (sim_off) {
    cuts++;
    if (rv == ISERE_STORAGE_OK) model[i] = change;    // confirmed, so it must be there
    int failed = sim_off == ISERE_BLOCK_DEVICE_FAILED;
    sim_power_on();
    if (failed) {
      // the device is back, but nothing touches it until the storage is opened again
      size_t len;
      uint8_t c;
      isere_storage_part_t part = { "x", 1 };
      CHECK(isere_storage_write("log", &part, 1) == ISERE_STORAGE_IO);
      CHECK(isere_storage_size(name_of(i), &len) == ISERE_STORAGE_IO);
      CHECK(isere_storage_read(name_of(i), 0, &c, 1) == ISERE_STORAGE_IO);
      CHECK(isere_storage_remove(name_of(i)) == ISERE_STORAGE_IO);
      CHECK(isere_storage_list(on_file, NULL) == ISERE_STORAGE_IO);
      CHECK(isere_storage_sync() == ISERE_STORAGE_IO);
    }
    isere_storage_close();
    // it may go again while the storage opens
    if (rnd(4) == 0) {
      sim_cut_in = 1 + (int)rnd(3);
      if (isere_storage_open() == ISERE_STORAGE_OK) isere_storage_close();
      sim_power_on();
    }
    CHECK(isere_storage_open() == ISERE_STORAGE_OK);
    if (!holds(i, &model[i])) model[i] = change;
    check_all();
    return;
  }
  sim_cut_in = 0;
  if (bad_read && sim_read_error_in == 0) {
    // it must not pass for older content: the change was made, or it says that it wasn't
    read_errors++;
    if (rv == ISERE_STORAGE_OK) model[i] = change;
    else CHECK(rv == ISERE_STORAGE_IO);
    isere_storage_close();
    sim_read_error_in = 1 + (int)rnd(20);
    int opened = isere_storage_open();
    int hit = sim_read_error_in == 0;
    sim_read_error_in = 0;
    if (opened != ISERE_STORAGE_OK) {
      CHECK(hit && opened == ISERE_STORAGE_IO);
      CHECK(isere_storage_open() == ISERE_STORAGE_OK);
    }
    if (!holds(i, &model[i])) model[i] = change;
    check_all();
    return;
  }
  sim_read_error_in = 0;
#endif
  if (rv == ISERE_STORAGE_NO_SPACE) {
    full++;             // and the file is as it was
    CHECK(holds(i, &model[i]));
    unsigned k = rnd(NAMES);
    CHECK(isere_storage_remove(name_of(k)) == ISERE_STORAGE_OK);
    model[k].exists = 0;
  } else {
    CHECK(rv == ISERE_STORAGE_OK);
    model[i] = change;
  }
  if (rnd(20) == 0) {
    isere_storage_close();
    CHECK(isere_storage_open() == ISERE_STORAGE_OK);
  }
  if (rnd(10) == 0) check_all(); else CHECK(holds(i, &model[i]));
}

#ifdef DEVICE_SIM
static void in_use(int block, uint32_t w, uint32_t s, uint32_t n)
{
  isere_storage_part_t part = { "x", 1 };
  sim_new(block, w, s, n, SIM_ERASED);
  CHECK(isere_storage_open() == ISERE_STORAGE_OK);
  CHECK(isere_storage_write("kept", &part, 1) == ISERE_STORAGE_OK);
  isere_storage_close();
}

// The area gets another size after it was used, on a device where it starts in the same place,
// so that the mark isn't where isère looks for it. The power went at any time before.
static void other_size(int block, uint32_t w, uint32_t s, uint32_t n)
{
  size_t total = (size_t)s * n * 2;
  uint8_t *copy = malloc(total);
  for (unsigned i = 0; i < 60; i++) {
    sim_new(block, w, s, 2 * n, SIM_ERASED);
    sim_size = s * n;
    CHECK(isere_storage_open() == ISERE_STORAGE_OK);
    // more and more of the first two sectors, until littlefs starts one anew
    for (unsigned k = 0, cut_at = rnd(300); k < 300 && !sim_off; k++) {
      uint8_t data[100];
      for (unsigned b = 0; b < sizeof(data); b++) data[b] = (uint8_t)rnd(256);
      if (k == cut_at) sim_cut_in = 1 + (int)rnd(20);
      isere_storage_write("kept", &(isere_storage_part_t){ data, sizeof(data) }, 1);
    }
    isere_storage_close();
    sim_power_on();
    memcpy(copy, sim_data, total);
    sim_size = s * 2 * n;
    CHECK(isere_storage_open() == ISERE_STORAGE_LAYOUT);
    sim_size = s * (n + 1);
    CHECK(isere_storage_open() == ISERE_STORAGE_LAYOUT);
    if (n > 5) {
      sim_size = s * (n - 1);
      CHECK(isere_storage_open() == ISERE_STORAGE_LAYOUT);
    }
    sim_size = s * 2 * n;
    sim.sector_size = 2 * s;
    CHECK(isere_storage_open() == ISERE_STORAGE_LAYOUT);
    sim.sector_size = s;
    sim_size = s * n;
    CHECK(memcmp(copy, sim_data, total) == 0);
    CHECK(isere_storage_open() == ISERE_STORAGE_OK);
    isere_storage_close();
  }
  free(copy);
}

// a driver or setting that doesn't fit says what is wrong
static void bad_sizes(int block, uint32_t w, uint32_t s, uint32_t n)
{
  sim_new(block, w, s, n, SIM_ERASED);
  sim.write_size = 0;
  CHECK(isere_storage_open() == ISERE_STORAGE_WRITE_SIZE);
  sim.write_size = 2 * ISERE_STORAGE_CACHE_SIZE;
  CHECK(isere_storage_open() == ISERE_STORAGE_WRITE_SIZE);
  sim.write_size = ISERE_STORAGE_CACHE_SIZE;
  sim.sector_size = 2 * ISERE_STORAGE_CACHE_SIZE;
  CHECK(isere_storage_open() == ISERE_STORAGE_SECTOR_SIZE);
  sim.write_size = w;
  sim.sector_size = s + ISERE_STORAGE_CACHE_SIZE / 2;
  CHECK(isere_storage_open() == ISERE_STORAGE_SECTOR_SIZE);
  sim.sector_size = s;
  sim_size = 4 * s;
  CHECK(isere_storage_open() == ISERE_STORAGE_SECTORS);
  sim_size = n * s - s / 2;
  CHECK(isere_storage_open() == ISERE_STORAGE_SECTORS);
}

static void first_use(int block, uint32_t w, uint32_t s, uint32_t n)
{
  size_t len, total = (size_t)s * n;
  isere_storage_part_t part = { "x", 1 };
  uint8_t *copy = malloc(total);
  if (block) {
    // a device that holds something is left as it is, wherever that is
    for (unsigned i = 0; i < 40; i++) {
      sim_new(1, w, s, n, i == 0 ? SIM_GARBAGE : i % 2 ? SIM_ERASED : SIM_ZERO);
      // but for the place of the mark that a setup is under way
      size_t slot = total - s + 2 * (w < 20 ? (20 + w - 1) / w * w : w), where;
      do { where = rnd((unsigned)total); } while (where >= slot && where < slot + (w < 20 ? 32 : w));
      if (i > 0) sim_data[where] ^= 0x10;
      memcpy(copy, sim_data, total);
      CHECK(isere_storage_open() == ISERE_STORAGE_FOREIGN);
      CHECK(memcmp(copy, sim_data, total) == 0);
    }
  }
  sim_new(block, w, s, n, SIM_ERASED);
  sim_absent = 1;
  CHECK(isere_storage_open() == ISERE_STORAGE_NO_DEVICE);
  CHECK(isere_storage_write("kept", &part, 1) == ISERE_STORAGE_INVALID);
  sim_absent = 0;
  CHECK(isere_storage_open() == ISERE_STORAGE_OK);
  isere_storage_close();

  // the power goes at each step of the first open, on a blank device and on old firmware
  for (int again = 0; again < 10; again++) {
    for (int at = 1, done = 0; !done; at++) {
      sim_new(block, w, s, n, again % 2 == 0 ? SIM_ERASED : block ? SIM_ZERO : SIM_GARBAGE);
      sim_cut_in = at;
      done = isere_storage_open() == ISERE_STORAGE_OK && !sim_off;
      isere_storage_close();
      sim_power_on();
      CHECK(isere_storage_open() == ISERE_STORAGE_OK);
      CHECK(isere_storage_write("kept", &part, 1) == ISERE_STORAGE_OK);
      isere_storage_close();
      CHECK(isere_storage_open() == ISERE_STORAGE_OK);
      CHECK(isere_storage_size("kept", &len) == ISERE_STORAGE_OK && len == 1);
      isere_storage_close();
    }
  }
  in_use(block, w, s, n);

  // storage in use is never formatted: not with one copy of the mark gone, ...
  memset(sim_data + total - s, 0, w);
  CHECK(isere_storage_open() == ISERE_STORAGE_OK);
  CHECK(isere_storage_size("kept", &len) == ISERE_STORAGE_OK);
  isere_storage_close();
  // ... with another size (also other_size()), ...
  memcpy(copy, sim_data, total);
  sim_size = total - s;
  sim_skip = s;           // the area ends in the same place
  CHECK(isere_storage_open() == (n > 5 ? ISERE_STORAGE_LAYOUT : ISERE_STORAGE_SECTORS));
  sim_skip = 0;
  sim_size = total;
  CHECK(memcmp(copy, sim_data, total) == 0);
  // ... or damaged
  for (int how = 0; how < 3; how++) {
    for (size_t i = 0; i < 2 * s; i++) sim_data[i] = how == 0 ? 0xff : how == 1 ? 0 : rnd(256);
    memcpy(copy, sim_data, total);
    CHECK(isere_storage_open() == ISERE_STORAGE_DAMAGED);
    CHECK(memcmp(copy, sim_data, total) == 0);
  }
  free(copy);
}

// Fills the storage with small files, which littlefs keeps in its directory. When that has no
// room any more, everything still holds and works.
static void fill(int block, uint32_t w, uint32_t s, uint32_t n)
{
  enum { MOST = 500 };
  if (s * n > 256 * 1024) return;   // takes more files than littlefs handles quickly
  static const unsigned sizes[] = { 1, 90, 160, 250 };
  for (unsigned k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
    sim_new(block, w, s, n, SIM_ERASED);
    CHECK(isere_storage_open() == ISERE_STORAGE_OK);
    uint8_t data[250], back[250];
    isere_storage_part_t part = { data, sizes[k] };
    char name[ISERE_STORAGE_NAME_MAX + 1];
    unsigned files = 0, refused = 0;
    while (files < MOST && refused < 10) {
      memset(data, (int)files, sizeof(data));
      snprintf(name, sizeof(name), "log-%016x", files);
      int rv = isere_storage_write(name, &part, 1);
      if (rv == ISERE_STORAGE_OK) {
        files++;
        continue;
      }
      CHECK(rv == ISERE_STORAGE_NO_SPACE);
      refused++;
      size_t len;
      CHECK(isere_storage_size(name, &len) == ISERE_STORAGE_NOT_FOUND);
    }
    filled += refused > 0;
    for (int again = 0; again < 2; again++) {
      for (unsigned i = 0; i < files; i++) {
        snprintf(name, sizeof(name), "log-%016x", i);
        memset(data, (int)i, sizeof(data));
        CHECK(isere_storage_read(name, 0, back, sizes[k]) == ISERE_STORAGE_OK && memcmp(back, data, sizes[k]) == 0);
      }
      isere_storage_close();
      CHECK(isere_storage_open() == ISERE_STORAGE_OK);
    }
    // removing makes room
    for (unsigned i = 0; i < files; i++) {
      snprintf(name, sizeof(name), "log-%016x", i);
      CHECK(isere_storage_remove(name) == ISERE_STORAGE_OK);
    }
    CHECK(isere_storage_write("log", &part, 1) == ISERE_STORAGE_OK);
    isere_storage_close();
  }
}
#endif

int main(int argc, char **argv)
{
#ifdef DEVICE_SIM
  if (argc < 5) return 2;
  int block = strcmp(argv[1], "block") == 0;
  uint32_t w = (uint32_t)atoi(argv[2]), s = (uint32_t)atoi(argv[3]), n = (uint32_t)atoi(argv[4]);
  argv += 4;
  argc -= 4;
#else
  if (argc < 2) return 2;
  setenv("ISERE_STORAGE_DIR", argv[1], 1);
  argv++;
  argc--;
#endif
  if (argc > 1) seed = (unsigned)atoi(argv[1]);
  unsigned rounds = argc > 2 ? (unsigned)atoi(argv[2]) : 20000;
  max_len = MAX_LEN;

#ifdef DEVICE_SIM
  bad_sizes(block, w, s, n);
  first_use(block, w, s, n);
  other_size(block, w, s, n);
  fill(block, w, s, n);
  sim_new(block, w, s, n, block ? SIM_ZERO : SIM_GARBAGE);
#endif
  CHECK(isere_storage_open() == ISERE_STORAGE_OK);
  check_all();
  check_errors();
  for (round_ = 1; round_ <= rounds; round_++) one_round();
  check_all();
  isere_storage_close();
#ifdef DEVICE_SIM
  printf("%u rounds, %lu power cuts, %lu read errors, full %lu times (and %u of 4 with small files), %.2f erases and %.1f writes per change\n", rounds, cuts, read_errors, full, filled,
    (double)sim_erases / rounds, (double)sim_writes / rounds);
#else
  printf("%u rounds\n", rounds);
#endif
  return 0;
}

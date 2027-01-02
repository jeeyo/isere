#include "device_sim.h"
#include "watchdog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

isere_block_device_t sim;
uint8_t *sim_data;
uint32_t sim_size, sim_skip;
int sim_cut_in, sim_off, sim_read_error_in, sim_absent;
unsigned long sim_writes, sim_erases;

// of a block device: which units aren't synced yet, and what they were before
static int block_device;
static size_t total, units;
static uint8_t *dirty, *old_data;

void sim_new(int block, uint32_t write_size, uint32_t sector_size, uint32_t sectors, int content)
{
  sim = (isere_block_device_t){ write_size, sector_size, (uint32_t)block };
  sim_size = sector_size * sectors;
  total = sim_size;
  block_device = block;
  units = total / write_size;
  free(sim_data); free(dirty); free(old_data);
  sim_data = malloc(total);
  old_data = malloc(total);
  dirty = calloc(units, 1);
  for (size_t i = 0; i < total; i++) {
    sim_data[i] = content == SIM_GARBAGE ? (uint8_t)rnd(256) : content == SIM_ZERO ? 0 : 0xff;
  }
  sim_skip = 0;
  sim_absent = 0;
  sim_power_on();
}

void sim_power_on(void)
{
  sim_cut_in = sim_off = sim_read_error_in = 0;
}

static int cut(void)
{
  if (sim_cut_in == 0 || --sim_cut_in != 0) return 0;
  // some devices tell that they are gone, others just don't take the data any more
  sim_off = rnd(2) ? ISERE_BLOCK_DEVICE_FAILED : ISERE_BLOCK_DEVICE_BAD_SECTOR;
  return 1;
}

static void lose_cache(void)
{
  size_t w = sim.write_size;
  for (size_t u = 0; u < units; u++) {
    if (dirty[u] && rnd(2)) {
      memcpy(sim_data + u * w, old_data + u * w, w);
    }
    dirty[u] = 0;
  }
}

static void touch(size_t u)
{
  if (dirty[u]) return;
  dirty[u] = 1;
  memcpy(old_data + u * sim.write_size, sim_data + u * sim.write_size, sim.write_size);
}

static size_t at(uint32_t offset, size_t len)
{
  if (offset % sim.write_size != 0 || len % sim.write_size != 0) abort();
  if (offset > sim_size || len > sim_size - offset || sim_skip + sim_size > total) abort();
  return offset + sim_skip;
}

int isere_block_device_init(isere_block_device_t *device)
{
  *device = sim;
  return sim_absent || sim_off ? ISERE_BLOCK_DEVICE_FAILED : 0;
}

int isere_block_device_read(uint32_t offset, void *buf, size_t len)
{
  size_t from = at(offset, len);
  if (sim_off) return sim_off;
  if (sim_read_error_in > 0 && --sim_read_error_in == 0) return ISERE_BLOCK_DEVICE_BAD_SECTOR;
  memcpy(buf, sim_data + from, len);
  return 0;
}

static void write_flash(size_t to, const uint8_t *buf, size_t len, size_t whole)
{
  for (size_t i = 0; i < len; i++) {
    if (sim_data[to + i] != 0xff) {
      fprintf(stderr, "wrote to flash that isn't erased, at %zu\n", to + i);
      abort();
    }
    if (i < whole) sim_data[to + i] = buf[i];
    else if (i < whole + sim.write_size) sim_data[to + i] = buf[i] | (uint8_t)rnd(256);  // some bits made it
  }
}

static void write_block(size_t to, const uint8_t *buf, size_t len, size_t whole)
{
  size_t w = sim.write_size;
  for (size_t i = 0; i < len; i += w) {
    size_t u = (to + i) / w;
    if (i > whole) continue;
    touch(u);
    memcpy(sim_data + to + i, buf + i, i < whole ? w : rnd((unsigned)w + 1));   // it may be torn
  }
}

int isere_block_device_write(uint32_t offset, const void *buf, size_t len)
{
  size_t to = at(offset, len);
  if ((uintptr_t)buf % 4 != 0 || len > ISERE_STORAGE_CACHE_SIZE) abort();
  if (sim_off) return sim_off;
  sim_writes++;
  size_t whole = len;
  if (cut()) whole = rnd((unsigned)(len / sim.write_size)) * sim.write_size;
  (block_device ? write_block : write_flash)(to, buf, len, whole);
  if (sim_off) lose_cache();
  return sim_off;
}

// src/watchdog.c: there is none here
void isere_watchdog_feed(void) {}

int isere_block_device_erase(uint32_t sector)
{
  size_t to = at(sector * sim.sector_size, sim.sector_size);
  if (block_device) abort();
  if (sim_off) return sim_off;
  sim_erases++;
  int off = cut();
  uint8_t *p = sim_data + to;
  if (off) {
    unsigned how = rnd(3);    // hardly begun, somewhere between, or nearly done
    for (size_t i = 0; i < sim.sector_size; i++) {
      if (how == 1 || rnd(100) < (how == 0 ? 2 : 98)) p[i] |= (uint8_t)rnd(256);
      if (how == 2 && rnd(100) < 98) p[i] = 0xff;
    }
    return sim_off;
  }
  memset(p, 0xff, sim.sector_size);
  return 0;
}

int isere_block_device_sync(void)
{
  if (sim_off) return sim_off;
  if (cut()) {
    lose_cache();
    return sim_off;
  }
  memset(dirty, 0, units);
  return 0;
}

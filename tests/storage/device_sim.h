#ifndef DEVICE_SIM_H_
#define DEVICE_SIM_H_

#include <stdint.h>

#include "block_device.h"

// Storage devices that behave like the worst real ones. All check that isère keeps to
// include/block_device.h, such as writing only erased sectors, and losing power leaves the
// write or erase under way half done.
//
// flash    a chip's flash: erased bytes are 0xff, writes clear bits
// block    a card or drive: it can't be erased, only overwritten, and what was written since the
//          last sync is in a cache, of which any part is lost with the power

extern isere_block_device_t sim;
extern uint8_t *sim_data;
extern uint32_t sim_size;         // of the area, ISERE_STORAGE_SIZE
extern uint32_t sim_skip;         // the area starts this far into the device
extern int sim_cut_in;            // writes, erases and syncs until the power goes, 0 = it stays
extern int sim_off;               // it went, and nothing works until sim_power_on()
extern int sim_read_error_in;     // reads until one fails, 0 = none does
extern int sim_absent;            // there is no device
extern unsigned long sim_writes, sim_erases;

enum { SIM_ERASED, SIM_ZERO, SIM_GARBAGE };
void sim_new(int block, uint32_t write_size, uint32_t sector_size, uint32_t sectors, int content);
void sim_power_on(void);
unsigned rnd(unsigned n);         // of the test

#endif /* DEVICE_SIM_H_ */

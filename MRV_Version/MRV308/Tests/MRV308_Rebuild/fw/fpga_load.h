#ifndef FPGA_LOAD_H
#define FPGA_LOAD_H
#include <stdint.h>
/* Passive Serial load of len bytes from external Flash; returns 0 and the CRC-32C of the
 * bytes actually clocked out. Success of the configuration itself must be checked by the
 * caller (FPGA MAGIC / BUILD_ID registers). */
int fpga_load_ps(uint32_t flash_off, uint32_t len, uint32_t *crc_out);
#endif

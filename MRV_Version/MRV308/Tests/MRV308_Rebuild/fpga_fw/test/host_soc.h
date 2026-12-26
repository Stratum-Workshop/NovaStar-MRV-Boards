/* MRV308_Rebuild soft-CPU firmware: host model interface used by test_fw.c */
#ifndef HOST_SOC_H
#define HOST_SOC_H
#include <stdint.h>
#include "soc.h"

#define CAP_N 256
typedef struct { uint8_t b[1600]; unsigned len; } cap_t;
extern cap_t    cap[CAP_N];           /* every frame the firmware sent, in order */
extern unsigned cap_n;

extern uint64_t hs_us;
extern uint32_t hs_rx_head, hs_rx_tail, hs_events, hs_local_ip, hs_fp_hi, hs_fp_lo, hs_net_ctrl, hs_fp_peer;
extern uint32_t hs_ptr[8][5];
extern uint32_t hs_mbx_rx_rd, hs_mbx_tx_wr;
extern unsigned hs_rx_drops;

void hs_reset(void);
void hs_cmd(unsigned code, unsigned data);        /* GD32 strobe -> command queue */
int  hs_inject(const uint8_t *frame, unsigned len); /* frame into the RX ring; 0 if dropped */
#endif

/* MRV308_Rebuild soft-CPU firmware: DHCP client (NET-01, NET-06), behaviour of rtl/dhcp_client.v */
#ifndef DHCP_H
#define DHCP_H
#include "net.h"
enum { D_INIT, D_SELECTING, D_REQUESTING, D_BOUND, D_RENEWING, D_REBINDING, D_INIT_REBOOT, D_STATIC };
void dhcp_reset(void);
void dhcp_rx(const frame_t *f, unsigned o, unsigned ulen, uint32_t src);
void dhcp_tick(void);
#endif

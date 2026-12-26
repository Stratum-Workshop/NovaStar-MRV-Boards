/* MRV308_Rebuild soft-CPU firmware: top-level glue (main.c) */
#ifndef FW_H
#define FW_H
#define EV_PING 0x04u
#define EV_DHCP 0x10u
void fw_event(unsigned set);   /* refresh the event levels, optionally set sticky bits */
int  mbx_level(void);
void fw_init(void);
void fw_step(void);            /* one main-loop pass */
#endif

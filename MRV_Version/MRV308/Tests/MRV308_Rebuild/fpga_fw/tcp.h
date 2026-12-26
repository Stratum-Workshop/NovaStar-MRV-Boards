/* MRV308_Rebuild soft-CPU firmware: 8-slot TCP, behaviour of rtl/tcp_engine.v (docs/03 §2.5) */
#ifndef TCP_H
#define TCP_H
#include "net.h"
enum { T_CLOSED, T_SYN_SENT, T_SYN_RCVD, T_ESTABLISHED, T_FIN_WAIT_1, T_FIN_WAIT_2, T_CLOSE_WAIT,
       T_CLOSING, T_LAST_ACK, T_TIME_WAIT, T_FASTPATH };
enum { TC_CLOSE = 1, TC_ABORT, TC_CONNECT, TC_ACK_EVENT, TC_SELECT, TC_FP_HANDOFF, TC_FP_RESUME };
#define TF_FIN 0x01u
#define TF_RST 0x02u
#define TF_TIMEOUT 0x04u
#define TF_CONN 0x10u
#define TF_CLOSED 0x20u
void tcp_reset(void);
void tcp_rx(const frame_t *f, unsigned o, unsigned n, uint32_t src, uint32_t l4sum);
void tcp_cmd(unsigned data);          /* CMD byte {slot[5:3], code[2:0]} */
void tcp_tick(void);                  /* 1 ms timers */
void tcp_output(void);
int  tcp_attention(void);             /* any slot flags set */
#endif

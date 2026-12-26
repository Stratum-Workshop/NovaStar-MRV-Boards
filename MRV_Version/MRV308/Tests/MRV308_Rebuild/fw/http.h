/* MRV308_Rebuild - HTTP/1.1 server on TCP slots 0..5 (WEB-01..06). */
#ifndef HTTP_H
#define HTTP_H
#include "netif.h"
#include "store.h"
#include "sntp.h"

void http_init(const config_t *cfg, const cal_t *cal, const sntp_t *ntp);
void http_poll(const slot_status_t st[NSLOTS]);
uint32_t http_ok_count(void);   /* 2xx responses sent completely since boot (trial confirmation) */

#endif

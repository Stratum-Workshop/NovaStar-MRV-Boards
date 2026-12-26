/* MRV308_Rebuild - analog calibration through the USART0 service console (MON-06/07/09).
 * STATUS: written offline 2026-12-03, not compiled. */
#ifndef CALIB_H
#define CALIB_H
#include <stdint.h>
#include "store.h"
#include "sntp.h"

/* Handles a console line starting with "cal". Returns 0 if the line was not a cal command. */
int calib_command(const char *line, cal_t *cal, const sntp_t *ntp);

/* Shared with telemetry: the conversions a stored calibration implies. */
uint32_t calib_vref_mv(const cal_t *cal);                         /* calibrated or nominal 1200 */
int32_t  calib_vin_mv(const cal_t *cal, uint32_t x_q16);          /* needs CAL_F_PA2 */
int32_t  calib_tmcu_cdeg(const cal_t *cal, int32_t v16_mv);       /* typical formula (+ offset) */

#endif

/* MRV308_Rebuild - the application's boot and main-loop steps (fw/main.c), split out so the
 * host test fw/test/test_main.c can drive them. main() is app_boot() then app_step() forever
 * (or app_console_step() forever when no FPGA image boots). */
#ifndef APP_H
#define APP_H

int  app_boot(void);          /* 0 = FPGA running and network configured; <0 = service console only */
void app_step(void);          /* one main-loop pass */
void app_console_step(void);  /* one pass of the console-only loop (docs/02 §4 step 11) */
int  app_active_slot(void);   /* manifest slot that booted, -1 = none */

#endif

/* MRV308_Rebuild - startup for the application slot at 0x08000D00 (behind the factory
 * bootloader and its 256-byte package header at 0x08000C00). STATUS: offline, not compiled. */
#include <stdint.h>
#include "gd32f330.h"

extern uint32_t _sidata, _sdata, _edata, _sbss, _ebss, _sstack_guard, _estack;
int main(void);
void SysTick_Handler(void);
void USART0_IRQHandler(void);

void Reset_Handler(void)
{
    uint32_t *s, *d;
    SCB_VTOR = 0x08000D00u;                         /* our vector table, as the factory app */
    for (s = &_sidata, d = &_sdata; d < &_edata; ) *d++ = *s++;
    for (d = &_sbss; d < &_ebss; ) *d++ = 0;
    /* paint the free RAM between .bss and the current stack for the high-water mark */
    {
        uint32_t sp; __asm volatile ("mov %0, sp" : "=r"(sp));
        for (d = &_sstack_guard; (uint32_t)(uintptr_t)d < sp - 64u; ) *d++ = 0xA5A5A5A5u;
    }
    (void)main();
    for (;;) { }
}

void Default_Handler(void) { for (;;) { } }        /* the watchdog resets a hung core */
void HardFault_Handler(void) { for (;;) { } }

#pragma GCC diagnostic ignored "-Woverride-init"           /* the USART0 entry deliberately overrides the range default */
__attribute__((section(".isr_vector"), used))
const void *const vectors[16 + 32] = {
    &_estack, (const void *)Reset_Handler, (const void *)Default_Handler, (const void *)HardFault_Handler,
    (const void *)Default_Handler, (const void *)Default_Handler, (const void *)Default_Handler, 0, 0, 0, 0,
    (const void *)Default_Handler, (const void *)Default_Handler, 0, (const void *)Default_Handler,
    (const void *)SysTick_Handler,
    /* peripheral IRQs: only USART0 RX (console ring, fw/hal.c); the rest -> Default_Handler */
    [16 ... 47] = (const void *)Default_Handler,
    [16 + USART0_IRQn] = (const void *)USART0_IRQHandler
};

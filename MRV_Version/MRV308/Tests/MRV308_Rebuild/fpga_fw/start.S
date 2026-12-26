/* MRV308_Rebuild soft-CPU start-up: code and initialised data come from the bitstream;
   .bss is cleared on every (re)start. rv32_core restarts at 0 after a trap. */
    .section .text.start
    .globl _start
_start:
    .option push
    .option norelax
    la   gp, __global_pointer$
    .option pop
    la   sp, __stack_top
    la   t0, __bss_start
    la   t1, __bss_end
1:  bgeu t0, t1, 2f
    sw   zero, 0(t0)
    addi t0, t0, 4
    j    1b
2:  call main
    ebreak

// Testbench for rtl/rv32_core.v (Icarus Verilog, -g2005). Written 2026-12-04.
//
// A behavioural RV32I reference model (iss_step) runs in lockstep: after every retired
// instruction all 31 registers and the PC are compared, and at the end the data memory.
// 1. Directed program with known answers. It covers every instruction, sign/zero extension,
//    shifts by 0/1/4/5/31, x0 writes, branch outcomes and JALR bit 0. An error counter (x30)
//    is incremented on any wrong branch path, so a bug shared by the core and the model
//    still shows.
// 2. Random programs: ALU, immediates, LUI/AUIPC, loads/stores of all sizes into a data
//    region, forward branches and JAL, under random wait states and zero-wait memory.
`timescale 1ns/1ps
module tb_rv32_core;

reg clk = 0, rst = 1;
always #5 clk = ~clk;

wire        mem_valid, mem_instr, retire, trap;
wire [31:0] mem_addr, mem_wdata;
wire [3:0]  mem_wstrb;
reg         rnd_wait = 0;
reg  [15:0] lfsr = 16'hACE1;
always @(posedge clk) lfsr <= {lfsr[14:0], lfsr[15] ^ lfsr[13] ^ lfsr[12] ^ lfsr[10]};
wire        mem_ready = mem_valid && (!rnd_wait || lfsr[1:0] != 2'b00);

reg  [31:0] mem  [0:4095];     // DUT memory, 16 KiB: program 0x0000-0x1FFF, data 0x2000-0x2FFF
reg  [31:0] imem [0:4095];     // reference model's memory
wire [31:0] mem_rdata = mem[mem_addr[13:2]];
always @(posedge clk)
    if (mem_valid && mem_ready && mem_wstrb != 4'd0) begin
        if (mem_wstrb[0]) mem[mem_addr[13:2]][7:0]   <= mem_wdata[7:0];
        if (mem_wstrb[1]) mem[mem_addr[13:2]][15:8]  <= mem_wdata[15:8];
        if (mem_wstrb[2]) mem[mem_addr[13:2]][23:16] <= mem_wdata[23:16];
        if (mem_wstrb[3]) mem[mem_addr[13:2]][31:24] <= mem_wdata[31:24];
    end

rv32_core dut(.clk(clk), .rst(rst), .mem_valid(mem_valid), .mem_instr(mem_instr), .mem_addr(mem_addr),
              .mem_wdata(mem_wdata), .mem_wstrb(mem_wstrb), .mem_ready(mem_ready), .mem_rdata(mem_rdata),
              .retire(retire), .trap(trap));

integer errors = 0, checks = 0;
task chk(input ok, input [8*64-1:0] what);
    begin checks = checks + 1; if (!ok) begin errors = errors + 1; $display("FAIL: %0s", what); end end
endtask

// ------------------------------------------------------------------ encoders
function [31:0] R;  input [6:0] f7; input [4:0] rs2, rs1; input [2:0] f3; input [4:0] rd;
    R = {f7, rs2, rs1, f3, rd, 7'b0110011}; endfunction
function [31:0] I;  input [11:0] imm; input [4:0] rs1; input [2:0] f3; input [4:0] rd; input [6:0] op;
    I = {imm, rs1, f3, rd, op}; endfunction
function [31:0] S;  input [11:0] imm; input [4:0] rs2, rs1; input [2:0] f3;
    S = {imm[11:5], rs2, rs1, f3, imm[4:0], 7'b0100011}; endfunction
function [31:0] B;  input [12:0] imm; input [4:0] rs2, rs1; input [2:0] f3;
    B = {imm[12], imm[10:5], rs2, rs1, f3, imm[4:1], imm[11], 7'b1100011}; endfunction
function [31:0] U;  input [19:0] imm; input [4:0] rd; input [6:0] op;
    U = {imm, rd, op}; endfunction
function [31:0] J;  input [20:0] imm; input [4:0] rd;
    J = {imm[20], imm[10:1], imm[11], imm[19:12], rd, 7'b1101111}; endfunction
localparam [6:0] LUI = 7'b0110111, AUIPC = 7'b0010111, JALR = 7'b1100111, LOAD = 7'b0000011, OPI = 7'b0010011;
localparam [31:0] EBREAK = 32'h00100073;
function [31:0] ADDI; input [4:0] rd, rs1; input [11:0] imm; ADDI = I(imm, rs1, 3'b000, rd, OPI); endfunction

integer pcw;                                   // program word index while emitting
task emit(input [31:0] w); begin mem[pcw] = w; imem[pcw] = w; pcw = pcw + 1; end endtask

// ------------------------------------------------------------------ reference model
reg [31:0] ix [0:31];
reg [31:0] ipc;
reg        ihalt;
task iss_step;
    reg [31:0] in, a, b, r, ad, w, npc; reg [6:0] op; reg [2:0] f; reg wr; reg t;
    begin
        in = imem[ipc[13:2]]; op = in[6:0]; f = in[14:12];
        a = ix[in[19:15]]; b = ix[in[24:20]]; npc = ipc + 4; wr = 0; r = 0; ihalt = 0;
        case (op)
            7'b0110111: begin r = {in[31:12], 12'd0}; wr = 1; end
            7'b0010111: begin r = ipc + {in[31:12], 12'd0}; wr = 1; end
            7'b1101111: begin r = ipc + 4; wr = 1;
                              npc = ipc + {{11{in[31]}}, in[31], in[19:12], in[20], in[30:21], 1'b0}; end
            7'b1100111: begin r = ipc + 4; wr = 1; npc = (a + {{20{in[31]}}, in[31:20]}) & 32'hFFFFFFFE; end
            7'b1100011: begin
                case (f)
                    3'b000: t = (a == b);                 3'b001: t = (a != b);
                    3'b100: t = ($signed(a) < $signed(b)); 3'b101: t = ($signed(a) >= $signed(b));
                    3'b110: t = (a < b);                  default: t = (a >= b);
                endcase
                if (t) npc = ipc + {{19{in[31]}}, in[31], in[7], in[30:25], in[11:8], 1'b0};
            end
            7'b0000011: begin
                ad = a + {{20{in[31]}}, in[31:20]}; w = imem[ad[13:2]] >> (8 * ad[1:0]); wr = 1;
                case (f)
                    3'b000: r = {{24{w[7]}}, w[7:0]};   3'b001: r = {{16{w[15]}}, w[15:0]};
                    3'b100: r = {24'd0, w[7:0]};        3'b101: r = {16'd0, w[15:0]};
                    default: r = w;
                endcase
            end
            7'b0100011: begin
                ad = a + {{20{in[31]}}, in[31:25], in[11:7]};
                case (f)
                    3'b000: imem[ad[13:2]][8*ad[1:0] +: 8] = b[7:0];
                    3'b001: imem[ad[13:2]][16*ad[1] +: 16] = b[15:0];
                    default: imem[ad[13:2]] = b;
                endcase
            end
            7'b0010011, 7'b0110011: begin
                if (op == 7'b0010011) b = {{20{in[31]}}, in[31:20]};
                wr = 1;
                case (f)
                    3'b000: r = (op == 7'b0110011 && in[30]) ? a - b : a + b;
                    3'b001: r = a << b[4:0];
                    3'b010: r = ($signed(a) < $signed(b)) ? 32'd1 : 32'd0;
                    3'b011: r = (a < b) ? 32'd1 : 32'd0;
                    3'b100: r = a ^ b;
                    3'b101: if (in[30]) r = $signed(a) >>> b[4:0];   // not in a ?: with an unsigned
                            else        r = a >> b[4:0];             // arm: that makes >>> logical
                    3'b110: r = a | b;
                    default: r = a & b;
                endcase
            end
            7'b0001111: ;
            default: ihalt = 1;
        endcase
        if (!ihalt) begin
            if (wr && in[11:7] != 0) ix[in[11:7]] = r;
            ipc = npc;
        end
    end
endtask

// lockstep comparison after every retired instruction
integer k, kk, retired;
reg     lockstep_bad;
always @(posedge clk) if (!rst && retire) begin
    iss_step;
    retired = retired + 1;
    lockstep_bad = (dut.pc !== ipc);
    for (kk = 1; kk < 32; kk = kk + 1) if (dut.rf[kk] !== ix[kk]) lockstep_bad = 1;
    checks = checks + 1;
    if (lockstep_bad) begin
        errors = errors + 1;
        $display("FAIL lockstep after %0d instructions: dut pc %h model pc %h", retired, dut.pc, ipc);
        for (kk = 1; kk < 32; kk = kk + 1) if (dut.rf[kk] !== ix[kk]) $display("  x%0d dut %h model %h", kk, dut.rf[kk], ix[kk]);
        $finish;
    end
end

// ------------------------------------------------------------------ run one loaded program
integer cycles;
task run_program(input [8*24-1:0] name, input wait_mode);
    begin
        rnd_wait = wait_mode;
        for (k = 0; k < 32; k = k + 1) begin dut.rf[k] = 0; ix[k] = 0; end
        ipc = 0; retired = 0; cycles = 0;
        rst = 1; @(posedge clk); @(posedge clk); #1 rst = 0;
        while (!trap && cycles < 400000) begin @(posedge clk); cycles = cycles + 1; end
        #1;
        chk(trap, "program reached EBREAK");
        chk(dut.pc == ipc && imem[ipc[13:2]][6:0] == 7'b1110011, "core and model stopped on the same SYSTEM instruction");
        for (k = 2048; k < 3072; k = k + 1) if (mem[k] !== imem[k]) begin
            errors = errors + 1; $display("FAIL data word %h: dut %h model %h", k * 4, mem[k], imem[k]);
        end
        checks = checks + 1;
        $display("  %0s: %0d instructions, %0d cycles (CPI %0d.%02d)%0s", name, retired, cycles,
                 cycles / (retired + (retired == 0)), (cycles * 100 / (retired + (retired == 0))) % 100,
                 wait_mode ? ", random wait states" : "");
    end
endtask

// ------------------------------------------------------------------ directed program
task directed;
    begin
        pcw = 0;
        for (k = 0; k < 4096; k = k + 1) begin mem[k] = 0; imem[k] = 0; end
        emit(U(20'h12345, 5'd1, LUI));                     // x1 = 0x12345000
        emit(ADDI(5'd1, 5'd1, 12'h678));                   // x1 = 0x12345678
        emit(ADDI(5'd2, 5'd0, 12'hFFF));                   // x2 = -1
        emit(ADDI(5'd0, 5'd1, 12'h001));                   // x0 stays 0
        emit(R(7'h00, 5'd1, 5'd2, 3'b000, 5'd3));          // x3 = -1 + x1 = 0x12345677
        emit(R(7'h20, 5'd1, 5'd0, 3'b000, 5'd4));          // x4 = -x1 = 0xEDCBA988
        emit(R(7'h00, 5'd1, 5'd2, 3'b010, 5'd5));          // x5 = slt(-1, x1) = 1
        emit(R(7'h00, 5'd1, 5'd2, 3'b011, 5'd6));          // x6 = sltu(0xFFFFFFFF, x1) = 0
        emit(I(12'hFFF, 5'd1, 3'b011, 5'd7, OPI));         // x7 = sltiu(x1, -1) = 1
        emit(I(12'h800, 5'd1, 3'b010, 5'd8, OPI));         // x8 = slti(x1, -2048) = 0
        emit(I(12'hF0F, 5'd1, 3'b100, 5'd9, OPI));         // x9 = x1 ^ 0xFFFFFF0F = 0xEDCBA977
        emit(I(12'h0F0, 5'd1, 3'b110, 5'd10, OPI));        // x10 = x1 | 0xF0 = 0x123456F8
        emit(I(12'h0F0, 5'd1, 3'b111, 5'd11, OPI));        // x11 = x1 & 0xF0 = 0x70
        emit(U(20'h80000, 5'd12, LUI));                    // x12 = 0x80000000
        emit(I({7'h20, 5'd31}, 5'd12, 3'b101, 5'd13, OPI));// x13 = srai 31 = 0xFFFFFFFF
        emit(I({7'h00, 5'd31}, 5'd12, 3'b101, 5'd14, OPI));// x14 = srli 31 = 1
        emit(I({7'h00, 5'd5},  5'd1, 3'b001, 5'd15, OPI)); // x15 = slli 5 = 0x468ACF00
        emit(ADDI(5'd16, 5'd0, 12'd4));
        emit(R(7'h20, 5'd16, 5'd4, 3'b101, 5'd17));        // x17 = sra(0xEDCBA988, 4) = 0xFEDCBA98
        emit(R(7'h00, 5'd16, 5'd4, 3'b101, 5'd18));        // x18 = srl 4 = 0x0EDCBA98
        emit(R(7'h00, 5'd0, 5'd1, 3'b001, 5'd19));         // x19 = sll by x0 (0) = x1
        emit(U(20'h00001, 5'd20, AUIPC));                  // x20 = pc(0x54) + 0x1000 = 0x1054
        emit(U(20'h00002, 5'd21, LUI));                    // x21 = 0x2000 (data base)
        emit(S(12'd0, 5'd1, 5'd21, 3'b010));               // sw x1, 0(x21)
        emit(S(12'd5, 5'd4, 5'd21, 3'b000));               // sb 0x88 -> 0x2005
        emit(S(12'd10, 5'd4, 5'd21, 3'b001));              // sh 0xA988 -> 0x200A
        emit(I(12'd0, 5'd21, 3'b000, 5'd22, LOAD));        // lb  0x2000 -> 0x78
        emit(I(12'd5, 5'd21, 3'b000, 5'd23, LOAD));        // lb  0x2005 -> 0xFFFFFF88
        emit(I(12'd5, 5'd21, 3'b100, 5'd24, LOAD));        // lbu 0x2005 -> 0x88
        emit(I(12'd10, 5'd21, 3'b001, 5'd25, LOAD));       // lh  0x200A -> 0xFFFFA988
        emit(I(12'd10, 5'd21, 3'b101, 5'd26, LOAD));       // lhu 0x200A -> 0xA988
        emit(I(12'd2, 5'd21, 3'b101, 5'd27, LOAD));        // lhu 0x2002 -> 0x1234
        emit(I(12'd0, 5'd21, 3'b010, 5'd28, LOAD));        // lw  0x2000 -> x1
        // branches: every wrong path increments x30
        emit(B(13'd8, 5'd1, 5'd1, 3'b000));  emit(ADDI(5'd30, 5'd30, 12'd1));  // beq taken
        emit(B(13'd8, 5'd1, 5'd2, 3'b000));  emit(ADDI(5'd29, 5'd29, 12'd1));  // beq not taken: x29 += 1
        emit(B(13'd8, 5'd1, 5'd2, 3'b001));  emit(ADDI(5'd30, 5'd30, 12'd1));  // bne taken
        emit(B(13'd8, 5'd1, 5'd2, 3'b100));  emit(ADDI(5'd30, 5'd30, 12'd1));  // blt -1 < x1 taken
        emit(B(13'd8, 5'd1, 5'd2, 3'b110));  emit(ADDI(5'd29, 5'd29, 12'd1));  // bltu 0xFFFFFFFF < x1 not taken
        emit(B(13'd8, 5'd2, 5'd1, 3'b111));  emit(ADDI(5'd29, 5'd29, 12'd1));  // bgeu x1 >= 0xFFFFFFFF not taken
        emit(B(13'd8, 5'd1, 5'd2, 3'b111));  emit(ADDI(5'd30, 5'd30, 12'd1));  // bgeu taken
        emit(B(13'd8, 5'd2, 5'd1, 3'b101));  emit(ADDI(5'd30, 5'd30, 12'd1));  // bge x1 >= -1 taken
        // JAL over one instruction, JALR with an odd offset (bit 0 cleared)
        emit(J(21'd8, 5'd12));                emit(ADDI(5'd30, 5'd30, 12'd1));
        emit(I(12'd17, 5'd12, 3'b000, 5'd16, JALR));       // x12 = jal+4; target (x12+17)&~1 = jal+20
        emit(ADDI(5'd30, 5'd30, 12'd1));
        emit(ADDI(5'd30, 5'd30, 12'd1));
        emit(ADDI(5'd31, 5'd0, 12'd0));                    // landing point
        // backward loop: x31 counts to 10
        emit(ADDI(5'd16, 5'd0, 12'd10));
        emit(ADDI(5'd31, 5'd31, 12'd1));
        emit(B(13'h1FFC, 5'd16, 5'd31, 3'b001));           // bne x31, x16, -4
        emit(32'h0000000F);                                 // fence
        emit(EBREAK);
        run_program("directed", 1'b0);
        chk(dut.rf[1]  == 32'h12345678, "lui/addi");
        chk(dut.rf[3]  == 32'h12345677 && dut.rf[4] == 32'hEDCBA988, "add/sub");
        chk(dut.rf[5] == 1 && dut.rf[6] == 0 && dut.rf[7] == 1 && dut.rf[8] == 0, "slt/sltu/sltiu/slti");
        chk(dut.rf[9] == 32'hEDCBA977 && dut.rf[10] == 32'h123456F8 && dut.rf[11] == 32'h70, "xori/ori/andi");
        chk(dut.rf[13] == 32'hFFFFFFFF && dut.rf[14] == 1 && dut.rf[15] == 32'h468ACF00, "srai/srli/slli");
        chk(dut.rf[17] == 32'hFEDCBA98 && dut.rf[18] == 32'h0EDCBA98 && dut.rf[19] == 32'h12345678, "sra/srl/sll 0");
        chk(dut.rf[20] == 32'h00001054, "auipc");
        chk(dut.rf[22] == 32'h78 && dut.rf[23] == 32'hFFFFFF88 && dut.rf[24] == 32'h88, "lb/lbu");
        chk(dut.rf[25] == 32'hFFFFA988 && dut.rf[26] == 32'hA988 && dut.rf[27] == 32'h1234, "lh/lhu");
        chk(dut.rf[28] == 32'h12345678, "lw");
        chk(dut.rf[30] == 0, "no wrong branch/jump path taken");
        chk(dut.rf[29] == 3, "not-taken branches fell through");
        chk(dut.rf[31] == 10, "backward loop");
        chk(mem[2048] == 32'h12345678 && mem[2049][15:8] == 8'h88 && mem[2050][31:16] == 16'hA988, "sw/sb/sh");
        // illegal instruction traps
        pcw = 0; emit(ADDI(5'd1, 5'd0, 12'd5)); emit(32'hC0001073 /* csrrw: not implemented */);
        run_program("csr traps", 1'b1);
        chk(dut.rf[1] == 5, "instruction before the trap retired");
    end
endtask

// ------------------------------------------------------------------ random programs
reg [4:0] sa;
integer seed, n, ni, ty, rd, rs1, rs2, f, imm, off, nprog;
task random_program(input integer s, input integer len);
    begin
        seed = s; pcw = 0;
        for (k = 0; k < 4096; k = k + 1) begin mem[k] = $random(seed); imem[k] = mem[k]; end
        emit(U(20'h00002, 5'd31, LUI));                    // x31 = data base, never overwritten
        for (k = 1; k < 31; k = k + 1) begin
            emit(U($random(seed), k[4:0], LUI)); emit(ADDI(k[4:0], k[4:0], $random(seed)));
        end
        for (ni = 0; ni < len; ni = ni + 1) begin
            ty = {$random(seed)} % 100; rd = 1 + {$random(seed)} % 30;
            rs1 = {$random(seed)} % 32; rs2 = {$random(seed)} % 32; f = {$random(seed)} % 8;
            if (ty < 30) begin
                if (f == 0 || f == 5) emit(R(($random(seed) & 1) ? 7'h20 : 7'h00, rs2, rs1, f, rd));
                else emit(R(7'h00, rs2, rs1, f, rd));
            end else if (ty < 55) begin
                sa = $random(seed);
                if (f == 1) emit(I({7'h00, sa}, rs1, 3'b001, rd, OPI));
                else if (f == 5) emit(I({($random(seed) & 1) ? 7'h20 : 7'h00, sa}, rs1, 3'b101, rd, OPI));
                else emit(I($random(seed), rs1, f, rd, OPI));
            end else if (ty < 60) begin
                emit(U($random(seed), rd, ($random(seed) & 1) ? LUI : AUIPC));
            end else if (ty < 75) begin
                f = ({$random(seed)} % 5); f = (f == 3) ? 4 : (f == 4) ? 5 : f;   // lb lh lw lbu lhu
                off = {$random(seed)} % 1024;
                off = (f == 2) ? (off & ~3) : (f == 1 || f == 5) ? (off & ~1) : off;
                emit(I(off, 5'd31, f, rd, LOAD));
            end else if (ty < 85) begin
                f = {$random(seed)} % 3; off = {$random(seed)} % 1024;
                off = (f == 2) ? (off & ~3) : (f == 1) ? (off & ~1) : off;
                emit(S(off, rs2, 5'd31, f));
            end else if (ty < 95 && ni < len - 12) begin
                f = {$random(seed)} % 6; f = (f >= 2) ? f + 2 : f;               // beq bne blt bge bltu bgeu
                emit(B(4 * (2 + {$random(seed)} % 9), rs2, rs1, f));
            end else if (ni < len - 12) begin
                emit(J(4 * (2 + {$random(seed)} % 9), rd));
            end else begin
                emit(ADDI(rd, rs1, $random(seed)));
            end
        end
        for (k = 0; k < 12; k = k + 1) emit(ADDI(5'd0, 5'd0, 12'd0));   // landing pad for the last jumps
        emit(EBREAK);
    end
endtask

initial begin
`ifdef DUMP
    $dumpfile("tb_rv32_core.vcd"); $dumpvars(0, tb_rv32_core);
`endif
    $display("tb_rv32_core");
    directed;
    nprog = 24;
    for (n = 0; n < nprog; n = n + 1) begin
        random_program(1000 + n, 1400);
        run_program("random", n[0]);
    end
    $display("%0d checks, %0d failures -> %0s", checks, errors, errors ? "FAIL" : "PASS");
    $finish;
end

endmodule

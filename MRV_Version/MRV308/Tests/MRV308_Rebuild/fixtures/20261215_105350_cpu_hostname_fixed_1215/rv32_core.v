// MRV308_Rebuild soft CPU for the slow path (docs/01 §8.5). Verilog-2001.
//
// RV32I, multi-cycle, area first:
//   * register file: one 32 x 32 array with ONE synchronous read port and one write port, so
//     HqFPGA can map it to a single EBR; rs1 and rs2 are read one after the other
//   * one 33-bit adder shared by ADD/SUB, SLT(U), branch compare and load/store/JALR address
//   * a second adder for PC + immediate, an incrementer for PC + 4
//   * shifts are serial: 4 bits per cycle, then 1 bit per cycle (at most 10 cycles)
//   * no interrupts, no CSRs, no misaligned-access support (the firmware is built for aligned
//     accesses); FENCE is a no-op; ECALL, EBREAK and any illegal encoding stop the core with
//     trap = 1 until reset
// Cycles per instruction (zero-wait memory): ALU/LUI/AUIPC/JAL/JALR/branch 3, store 4, load 5
// (since 2026-12-05, see ls_off), shift 4..13.
//
// Memory bus (one transfer at a time): mem_valid with stable mem_addr/mem_wdata/mem_wstrb;
// the slave completes the transfer in a cycle where mem_ready = 1 (it may do so in the first
// cycle). mem_wstrb = 0 is a read; mem_rdata is sampled when mem_ready = 1. mem_addr is the
// byte address; slaves use mem_addr[31:2] and the strobes.
//
// STATUS: written 2026-12-04. Testbench tb/tb_rv32_core.v (directed + random programs
// checked against a reference model).
// 2026-12-05 LE cut: the separate load/store address, store data and shift registers are gone;
// load/store computes its address into op_a (mem_addr = FETCH ? pc : op_a) and shifts run in
// op_a. tb_rv32_core PASS (24306 checks), tb_mrv_soc PASS (39 checks). Not yet on hardware.
module rv32_core #(
    parameter [31:0] RESET_PC = 32'h0000_0000
)(
    input  wire        clk,
    input  wire        rst,
    output wire        mem_valid,
    output wire        mem_instr,            // 1 = instruction fetch
    output wire [31:0] mem_addr,
    output wire [31:0] mem_daddr,            // = mem_addr of every data access (op_a), no mux
    output wire [31:0] mem_wdata,
    output wire [3:0]  mem_wstrb,
    input  wire        mem_ready,
    input  wire [31:0] mem_rdata,
    output reg         retire = 0,           // one pulse per completed instruction (debug/test)
    output reg         trap = 0              // ECALL/EBREAK/illegal: stopped
);

localparam [2:0] S_FETCH = 3'd0, S_A = 3'd1, S_EXEC = 3'd2, S_MEM = 3'd3, S_SHIFT = 3'd4, S_TRAP = 3'd5;
localparam [6:0] OP_LUI = 7'b0110111, OP_AUIPC = 7'b0010111, OP_JAL = 7'b1101111, OP_JALR = 7'b1100111,
                 OP_BRANCH = 7'b1100011, OP_LOAD = 7'b0000011, OP_STORE = 7'b0100011,
                 OP_IMM = 7'b0010011, OP_OP = 7'b0110011, OP_FENCE = 7'b0001111;

reg [2:0]  state = S_FETCH;
reg [31:0] pc = RESET_PC;
reg [31:0] ir = 0;
reg [31:0] op_a = 0;

// ------------------------------------------------------------------ register file
reg  [31:0] rf [0:31];
reg  [31:0] rf_q = 0;
wire [4:0]  rf_ra = (state == S_FETCH) ? mem_rdata[19:15] : ir[24:20];   // rs1 while fetching, else rs2
reg         wb_en;
reg  [31:0] wb_data;
always @(posedge clk) begin
    rf_q <= rf[rf_ra];
    if (wb_en && ir[11:7] != 5'd0) rf[ir[11:7]] <= wb_data;
end

// ------------------------------------------------------------------ decode
wire [6:0]  opcode = ir[6:0];
wire [2:0]  f3     = ir[14:12];
wire        f7b5   = ir[30];
wire [31:0] imm_i  = {{20{ir[31]}}, ir[31:20]};
wire [31:0] imm_s  = {{20{ir[31]}}, ir[31:25], ir[11:7]};
wire [31:0] imm_b  = {{19{ir[31]}}, ir[31], ir[7], ir[30:25], ir[11:8], 1'b0};
wire [31:0] imm_u  = {ir[31:12], 12'd0};
wire [31:0] imm_j  = {{11{ir[31]}}, ir[31], ir[19:12], ir[20], ir[30:21], 1'b0};
wire [31:0] op_b   = (ir[24:20] == 5'd0) ? 32'd0 : rf_q;     // rs2, valid in S_EXEC

wire is_op   = (opcode == OP_OP);
wire is_imm  = (opcode == OP_IMM);
wire is_shift = (is_op || is_imm) && (f3 == 3'b001 || f3 == 3'b101);

// ------------------------------------------------------------------ shared adder
// Timing closure 2026-12-06: the operand select, the immediate, the subtract flag and the
// legality check depend on ir only, so they are registered in S_A (ir is stable from S_FETCH on)
// and S_EXEC starts the adder / branch compare / next-state logic from flip-flops.
reg         r_bop = 1'b0, r_sub = 1'b0, r_legal = 1'b0;
reg  [31:0] r_imm = 32'd0;
wire [31:0] alu_b  = r_bop ? op_b : r_imm;
wire        do_sub = r_sub;
wire        do_sub_d = (opcode == OP_BRANCH) || ((is_op || is_imm) && (f3 == 3'b010 || f3 == 3'b011)) ||
                       (is_op && f3 == 3'b000 && f7b5);
wire [32:0] add33  = {1'b0, op_a} + {1'b0, do_sub ? ~alu_b : alu_b} + {32'd0, do_sub};
wire [31:0] sum    = add33[31:0];
wire        ltu    = !add33[32];                              // borrow: a < b unsigned
wire        lt     = (op_a[31] != alu_b[31]) ? op_a[31] : add33[31];
wire        eq     = (op_a == alu_b);

wire [31:0] pc4    = pc + 32'd4;
wire [31:0] pc_imm = pc + ((opcode == OP_JAL) ? imm_j : (opcode == OP_AUIPC) ? imm_u : imm_b);

reg taken;
always @* begin
    case (f3)
        3'b000: taken = eq;   3'b001: taken = !eq;
        3'b100: taken = lt;   3'b101: taken = !lt;
        3'b110: taken = ltu;  3'b111: taken = !ltu;
        default: taken = 1'b0;
    endcase
end

reg [31:0] alu_r;
always @* begin
    case (f3)
        3'b000: alu_r = sum;
        3'b010: alu_r = {31'd0, lt};
        3'b011: alu_r = {31'd0, ltu};
        3'b100: alu_r = op_a ^ alu_b;
        3'b110: alu_r = op_a | alu_b;
        default: alu_r = op_a & alu_b;                         // 3'b111 (shifts never get here)
    endcase
end

wire legal_branch = (f3 != 3'b010) && (f3 != 3'b011);
wire legal_load   = (f3 == 3'b000) || (f3 == 3'b001) || (f3 == 3'b010) || (f3 == 3'b100) || (f3 == 3'b101);
wire legal_store  = (f3 == 3'b000) || (f3 == 3'b001) || (f3 == 3'b010);
wire legal_op     = (ir[31:25] == 7'd0) || (ir[31:25] == 7'b0100000 && (f3 == 3'b000 || f3 == 3'b101));
wire legal_shimm  = (f3 == 3'b001) ? (ir[31:25] == 7'd0)
                  : (f3 == 3'b101) ? (ir[31:25] == 7'd0 || ir[31:25] == 7'b0100000) : 1'b1;
reg legal;
always @* begin
    case (opcode)
        OP_LUI, OP_AUIPC, OP_JAL, OP_FENCE: legal = 1'b1;
        OP_JALR:   legal = (f3 == 3'b000);
        OP_BRANCH: legal = legal_branch;
        OP_LOAD:   legal = legal_load;
        OP_STORE:  legal = legal_store;
        OP_IMM:    legal = legal_shimm;
        OP_OP:     legal = legal_op;
        default:   legal = 1'b0;                              // includes SYSTEM (ECALL/EBREAK/CSR)
    endcase
end

// ------------------------------------------------------------------ load/store unit
// LE cut 2026-12-05 #4: no address / store-data registers. op_a holds the effective address
// in S_MEM; the store data is formed from rf_q, which keeps reading rs2 (ir does not change
// and a store writes no register); the strobes are registered from the address in S_EXEC.
reg  [3:0]  ls_wstrb = 0;
reg         ls_load = 0;
// Timing closure 2026-12-05: a load writes the raw memory word into op_a and finishes through
// S_SHIFT with sh_cnt = 0, where it is aligned and extended (ls_off = byte offset), so the
// memory read data no longer runs through the load formatter into the register-file write.
// ls_load is cleared when a shift starts, so S_SHIFT tells a load from a shift by it.
reg  [1:0]  ls_off = 0;
wire [1:0]  ba = sum[1:0];
reg  [31:0] st_data; reg [3:0] st_strb;
always @* begin
    case (f3[1:0])
        2'b00:   begin st_data = {4{op_b[7:0]}};  st_strb = 4'b0001 << ba; end
        2'b01:   begin st_data = {2{op_b[15:0]}}; st_strb = ba[1] ? 4'b1100 : 4'b0011; end
        default: begin st_data = op_b;            st_strb = 4'b1111; end
    endcase
end
wire [31:0] ld_word = op_a >> {ls_off, 3'b000};
reg  [31:0] ld_data;
always @* begin
    case (f3)
        3'b000:  ld_data = {{24{ld_word[7]}}, ld_word[7:0]};
        3'b001:  ld_data = {{16{ld_word[15]}}, ld_word[15:0]};
        3'b100:  ld_data = {24'd0, ld_word[7:0]};
        3'b101:  ld_data = {16'd0, ld_word[15:0]};
        default: ld_data = op_a;
    endcase
end

// Reset also cancels the bus request. Otherwise a slave may leave a ready pulse
// pending while the core is held reset and acknowledge stale data on release.
assign mem_valid = !rst && ((state == S_FETCH) || (state == S_MEM));
assign mem_instr = (state == S_FETCH);
assign mem_addr  = (state == S_FETCH) ? pc : op_a;
assign mem_daddr = op_a;
assign mem_wdata = st_data;
assign mem_wstrb = (state == S_MEM) ? ls_wstrb : 4'd0;

// ------------------------------------------------------------------ serial shifter (in op_a)
reg [4:0]  sh_cnt = 0;
reg        sh_left = 0, sh_arith = 0;

// ------------------------------------------------------------------ write-back (combinational)
always @* begin
    wb_en = 1'b0; wb_data = alu_r;
    case (state)
        S_EXEC: if (r_legal) case (opcode)
            OP_LUI:   begin wb_en = 1'b1; wb_data = imm_u; end
            OP_AUIPC: begin wb_en = 1'b1; wb_data = pc_imm; end
            OP_JAL, OP_JALR: begin wb_en = 1'b1; wb_data = pc4; end
            OP_IMM, OP_OP: begin wb_en = !is_shift; wb_data = alu_r; end
            default: ;
        endcase
        S_SHIFT: if (sh_cnt == 5'd0) begin wb_en = 1'b1; wb_data = ls_load ? ld_data : op_a; end
        default: ;
    endcase
end

// ------------------------------------------------------------------ control
always @(posedge clk) begin
    retire <= 1'b0;
    if (rst) begin
        state <= S_FETCH; pc <= RESET_PC; trap <= 1'b0;
    end else begin
        case (state)
        S_FETCH: if (mem_ready) begin ir <= mem_rdata; state <= S_A; end
        S_A: begin
            op_a  <= (ir[19:15] == 5'd0) ? 32'd0 : rf_q;    // rs1; rs2 is being read now
            r_bop   <= is_op || (opcode == OP_BRANCH);
            r_imm   <= (opcode == OP_STORE) ? imm_s : imm_i;
            r_sub   <= do_sub_d;
            r_legal <= legal;
            state <= S_EXEC;
        end
        S_EXEC: begin
            if (!r_legal) begin
                trap <= 1'b1; state <= S_TRAP;
            end else begin
                state <= S_FETCH; pc <= pc4; retire <= 1'b1;
                case (opcode)
                    OP_JAL:    pc <= pc_imm;
                    OP_JALR:   pc <= {sum[31:1], 1'b0};
                    OP_BRANCH: if (taken) pc <= pc_imm;
                    OP_LOAD, OP_STORE: begin
                        op_a <= sum; ls_load <= (opcode == OP_LOAD); ls_off <= ba;
                        ls_wstrb <= (opcode == OP_STORE) ? st_strb : 4'd0;
                        state <= S_MEM; pc <= pc; retire <= 1'b0;
                    end
                    OP_IMM, OP_OP: if (is_shift) begin
                        sh_left <= (f3 == 3'b001); sh_arith <= f7b5;     // op_a = rs1 already
                        ls_load <= 1'b0;
                        sh_cnt <= is_op ? op_b[4:0] : ir[24:20];
                        state <= S_SHIFT; pc <= pc; retire <= 1'b0;
                    end
                    default: ;
                endcase
            end
        end
        S_MEM: if (mem_ready) begin
            if (ls_load) begin op_a <= mem_rdata; sh_cnt <= 5'd0; state <= S_SHIFT; end  // finish in S_SHIFT
            else begin state <= S_FETCH; pc <= pc4; retire <= 1'b1; end
        end
        S_SHIFT: begin
            if (sh_cnt == 5'd0) begin
                state <= S_FETCH; pc <= pc4; retire <= 1'b1;
            end else if (sh_cnt >= 5'd4) begin
                sh_cnt <= sh_cnt - 5'd4;
                op_a <= sh_left ? {op_a[27:0], 4'd0} : {{4{sh_arith & op_a[31]}}, op_a[31:4]};
            end else begin
                sh_cnt <= sh_cnt - 5'd1;
                op_a <= sh_left ? {op_a[30:0], 1'b0} : {sh_arith & op_a[31], op_a[31:1]};
            end
        end
        default: ;                                            // S_TRAP: stay until reset
        endcase
    end
end

endmodule

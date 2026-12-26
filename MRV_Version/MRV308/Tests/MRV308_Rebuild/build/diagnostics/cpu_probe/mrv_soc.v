// MRV308_Rebuild soft-CPU subsystem (docs/01 §8.5, §8.7). Verilog-2001.
//
// STATUS: written 2026-12-04. Simulated only as described in tb/tb_mrv_soc.v; not on hardware.
//
// rv32_core + code/data RAM + the RAMs and pointers the slow-path firmware (fpga_fw/) works on:
//   * RX frame ring (4 KiB, written in rx_clk from the fast-path output, with the RFC 1071 sum
//     of every frame from byte 14 on), replacing the 2 KiB RX async FIFO;
//   * TX frame buffers (2 x 2 KiB, read in tx_clk towards the fast-path slow input),
//     replacing the TX async FIFO;
//   * the GD32 register window (SPI 0x0000-0x07FF), TCP rings (8 x 512 B RX + 512 B TX),
//     UDP mailbox (512 B each way), all shared with the SPI slave;
//   * a command queue of GD32 strobe writes, and "pending" bits that hide the effect of a
//     command from the GD32 until the firmware has applied it.
// The CPU memory map is in fpga_fw/soc.h (authoritative for the firmware) and docs/01 §8.7.
//
// SPI read contract (mrv308_rebuild_top): for a bus_rd at cycle 0, spi_word / spi_fbyte are
// valid during cycle 1 (RAM output plus registered override fields).
module mrv_soc #(
    // code/data RAM = bank A (4096 words, 16 KiB) + bank B (2^RAM_B_AW words) above it.
    // Two power-of-two banks, because HqFPGA rounds a 6144-deep RAM up to 8192 (measured
    // 2026-12-05: 8 EBR per byte lane instead of 6). RAM_B_AW = 11: 8 KiB, 24 KiB in all.
    parameter RAM_B_AW = 11,
    parameter INIT0 = "fw_lane0.hex", parameter INIT1 = "fw_lane1.hex",
    parameter INIT2 = "fw_lane2.hex", parameter INIT3 = "fw_lane3.hex",
    parameter INITB0 = "fw_lane0b.hex", parameter INITB1 = "fw_lane1b.hex",
    parameter INITB2 = "fw_lane2b.hex", parameter INITB3 = "fw_lane3b.hex"
)(
    input  wire        clk,                       // core_clk
    input  wire        rst,
    input  wire [47:0] uptime_us,
    // SPI register bus (spi_regs_slave, same clock)
    input  wire [15:0] bus_addr,
    input  wire        bus_rd,
    input  wire        bus_pop,
    input  wire        bus_wr,
    input  wire [7:0]  bus_wdata,
    output wire [31:0] spi_word,                  // window word, cycle after bus_rd
    output wire [7:0]  spi_fbyte,                 // FIFO-region byte, cycle after bus_rd
    // to/from the top
    output reg  [7:0]  net_ctrl = 0,
    output reg  [31:0] local_ip = 0,
    output reg  [47:0] fp_seen_mac = 0,
    output reg         fp_seen_valid = 0,
    input  wire [31:0] fp_peer_ip,
    output wire [7:0]  ev_cpu,                    // b0 TCP attention, b1 mailbox, b2 ping*, b4 DHCP*
    input  wire        ev_clear,
    input  wire [7:0]  ev_clear_mask,
    output reg  [15:0] cpu_restarts = 0,
    output reg [31:0] last_trap_pc = 0,
    output reg [31:0] last_trap_ir = 0,
    output reg [31:0] boot_fetch_word = 0,
    input wire debug_hold,
    input wire [12:0] probe_addr,
    output wire [31:0] probe_word,
    // RX stream (rx_clk), fast-path output
    input  wire        rx_clk,
    input  wire        rx_rst,
    input  wire [7:0]  rx_tdata,
    input  wire        rx_tvalid,
    input  wire        rx_tlast,
    input  wire        rx_tuser,
    output reg         rx_drop = 0,               // pulse: frame lost, ring full or > 1522 B
    // TX stream (tx_clk), fast-path slow input
    input  wire        tx_clk,
    input  wire        tx_rst,
    output wire [7:0]  tx_tdata,
    output wire        tx_tvalid,
    output wire        tx_tlast,
    input  wire        tx_tready
);

// ============================================================================ CPU, restart on trap
wire        mem_valid, mem_instr, trap, retire;
wire [31:0] debug_pc, debug_ir;
wire [31:0] mem_addr, mem_daddr, mem_wdata;
wire [3:0]  mem_wstrb;
reg         mem_ready = 0;
reg  [31:0] mem_rdata;
reg  [3:0]  trap_hold = 0;
wire        cpu_rst = rst || debug_hold || (trap_hold != 0);
always @(posedge clk) begin
    if (rst) trap_hold <= 0;
    else if (trap && trap_hold == 0) begin
        trap_hold <= 4'd15; cpu_restarts <= cpu_restarts + 16'd1;
        last_trap_pc <= debug_pc; last_trap_ir <= debug_ir;
    end
    else if (trap_hold != 0) trap_hold <= trap_hold - 4'd1;
end
rv32_core cpu(.clk(clk), .rst(cpu_rst), .mem_valid(mem_valid), .mem_instr(mem_instr), .mem_addr(mem_addr),
              .mem_daddr(mem_daddr), .mem_wdata(mem_wdata), .mem_wstrb(mem_wstrb), .mem_ready(mem_ready), .mem_rdata(mem_rdata),
              .retire(retire), .trap(trap), .debug_pc(debug_pc), .debug_ir(debug_ir));
always @(posedge clk) begin
    if (!cpu_rst && mem_valid && mem_instr && mem_ready && mem_addr == 0)
        boot_fetch_word <= mem_rdata;
end

// ============================================================================ SPI-side decode
wire sp_win   = (bus_addr[15:11] == 5'b00000);                  // 0x0000-0x07FF
wire sp_ring  = (bus_addr[15:11] == 5'b00010);                  // 0x1000-0x17FF, slot = [10:8]
wire sp_mbx   = (bus_addr[15:8]  == 8'h18);                     // 0x1800
wire [2:0] sp_slot = bus_addr[10:8];

function win_writable;                                          // GD32-writable window byte
    input [11:0] a;
    begin
        case (a[11:2])
            10'h040, 10'h04A, 10'h04B, 10'h04C, 10'h04D,        // MAC hi, static IP/mask/GW, boot count
            10'h120, 10'h121, 10'h122, 10'h123,                 // TCP CMD_IP, ports, FP_SND/RCV
            10'h140, 10'h141, 10'h142, 10'h143,                 // listeners, timeouts
            10'h180, 10'h185, 10'h186,                          // mailbox ports, TX header
            10'h1C0, 10'h1C1, 10'h1C2, 10'h1C3:                 // ping parameters
                win_writable = 1'b1;
            10'h041: win_writable = (a[1:0] != 2'd3);           // MAC lo, NET_CTRL; not HOSTNAME_LEN
            default: win_writable = 1'b0;
        endcase
    end
endfunction

// command queue codes (GD32 strobe writes the firmware must act on)
reg [3:0] sp_code;                                              // b3 = valid
always @* begin
    case (bus_addr[11:0])
        12'h490: sp_code = 4'h8;    // TX_COMMIT {slot}
        12'h491: sp_code = 4'h9;    // TCP CMD {slot, code}
        12'h610: sp_code = 4'hA;    // mailbox RX_DONE
        12'h61C: sp_code = 4'hB;    // mailbox TX_GO
        12'h710: sp_code = 4'hC;    // ping GO
        12'h711: sp_code = 4'hD;    // ping STOP
        12'h724: sp_code = 4'hE;    // ping RES_POP
        12'h106: sp_code = 4'hF;    // NET_CTRL written
        default: sp_code = 4'h0;
    endcase
end
wire sw_win  = bus_wr && sp_win && win_writable(bus_addr[11:0]);
wire sw_cmd  = bus_wr && sp_win && sp_code[3];

// ============================================================================ CPU-side decode
wire [3:0] c_reg = mem_addr[31:28];
wire c_code = (c_reg == 4'h0);
wire c_win  = (c_reg == 4'h1);
wire c_ring = (c_reg == 4'h2) && !mem_addr[13];
wire c_mbx  = (c_reg == 4'h2) &&  mem_addr[13];
wire c_rxb  = (c_reg == 4'h3) && !mem_addr[12];
wire c_txb  = (c_reg == 4'h3) &&  mem_addr[12];
wire c_io   = (c_reg == 4'h4);

wire sp_win_use  = (bus_rd && sp_win) || sw_win;
wire sp_ring_use = (bus_rd || bus_wr) && sp_ring;
wire sp_mbx_use  = (bus_rd || bus_wr) && sp_mbx;
// TCP ring pointers (distributed RAM, one slot per cycle; see below): SPI uses and CPU MMIO
wire st_commit   = bus_wr && sp_win && (bus_addr[11:0] == 12'h490);
wire sp_stat_rd  = bus_rd && sp_win && (bus_addr[11:6] == 6'b010000);           // 0x0400 + 8n
wire sp_ptr_use  = ((bus_rd || bus_wr || bus_pop) && sp_ring) || sp_stat_rd || st_commit;
wire c_ptr_acc   = c_io && (mem_addr[11:8] == 4'h1);                           // 0x4000_0100 + 32n + 4k
wire c_blocked = (c_win && sp_win_use) || (c_ring && sp_ring_use) || (c_mbx && sp_mbx_use) ||
                 (c_ptr_acc && sp_ptr_use);
wire c_go   = mem_valid && !mem_ready && !c_blocked;
wire c_we   = c_go && (mem_wstrb != 4'd0);
wire c_rd   = c_go && (mem_wstrb == 4'd0);

// ============================================================================ code/data RAM
// bank A: words 0..4095
reg [7:0] cr0 [0:4095], cr1 [0:4095], cr2 [0:4095], cr3 [0:4095];
reg [7:0] cq0, cq1, cq2, cq3;
initial begin $readmemh(INIT0, cr0); $readmemh(INIT1, cr1); $readmemh(INIT2, cr2); $readmemh(INIT3, cr3); end
wire [12:0] ca = debug_hold ? probe_addr : mem_addr[14:2];
wire probe_wr = debug_hold && bus_wr && bus_addr[15:2] == (16'h0048 >> 2);
wire [3:0] code_strb = probe_wr ? (4'b1000 >> bus_addr[1:0]) : mem_wstrb;
wire [31:0] code_wdata = probe_wr ? {4{bus_wdata}} : mem_wdata;
wire cwe = (probe_wr || (!debug_hold && c_we && c_code)) && !ca[12];
always @(posedge clk) begin
    if (cwe && code_strb[0]) cr0[ca[11:0]] <= code_wdata[7:0];
    if (cwe && code_strb[1]) cr1[ca[11:0]] <= code_wdata[15:8];
    if (cwe && code_strb[2]) cr2[ca[11:0]] <= code_wdata[23:16];
    if (cwe && code_strb[3]) cr3[ca[11:0]] <= code_wdata[31:24];
    cq0 <= cr0[ca[11:0]]; cq1 <= cr1[ca[11:0]]; cq2 <= cr2[ca[11:0]]; cq3 <= cr3[ca[11:0]];
end
// bank B: words 4096..4096 + 2^RAM_B_AW - 1
reg [7:0] cb0 [0:(1<<RAM_B_AW)-1], cb1 [0:(1<<RAM_B_AW)-1], cb2 [0:(1<<RAM_B_AW)-1], cb3 [0:(1<<RAM_B_AW)-1];
reg [7:0] cbq0, cbq1, cbq2, cbq3;
initial begin $readmemh(INITB0, cb0); $readmemh(INITB1, cb1); $readmemh(INITB2, cb2); $readmemh(INITB3, cb3); end
wire [RAM_B_AW-1:0] cba = ca[RAM_B_AW-1:0];
wire cwb = (probe_wr || (!debug_hold && c_we && c_code)) && ca[12];
always @(posedge clk) begin
    if (cwb && code_strb[0]) cb0[cba] <= code_wdata[7:0];
    if (cwb && code_strb[1]) cb1[cba] <= code_wdata[15:8];
    if (cwb && code_strb[2]) cb2[cba] <= code_wdata[23:16];
    if (cwb && code_strb[3]) cb3[cba] <= code_wdata[31:24];
    cbq0 <= cb0[cba]; cbq1 <= cb1[cba]; cbq2 <= cb2[cba]; cbq3 <= cb3[cba];
end

assign probe_word = probe_addr[12] ? {cbq3,cbq2,cbq1,cbq0} : {cq3,cq2,cq1,cq0};

// ============================================================================ window RAM (512 x 32)
// Stored so that a CPU lw returns the big-endian SPI word: SPI byte offset b is lane 3-b.
reg [7:0] wr0 [0:511], wr1 [0:511], wr2 [0:511], wr3 [0:511];
reg [7:0] wq0, wq1, wq2, wq3;
wire [8:0] wa  = sp_win_use ? bus_addr[10:2] : mem_addr[10:2];
wire [3:0] wwe = sw_win ? (4'b1000 >> bus_addr[1:0]) : ((c_we && c_win) ? mem_wstrb : 4'd0);
wire [31:0] wwd = sw_win ? {4{bus_wdata}} : mem_wdata;
always @(posedge clk) begin
    if (wwe[0]) wr0[wa] <= wwd[7:0];
    if (wwe[1]) wr1[wa] <= wwd[15:8];
    if (wwe[2]) wr2[wa] <= wwd[23:16];
    if (wwe[3]) wr3[wa] <= wwd[31:24];
    wq0 <= wr0[wa]; wq1 <= wr1[wa]; wq2 <= wr2[wa]; wq3 <= wr3[wa];
end
wire [31:0] wq = {wq3, wq2, wq1, wq0};

// ============================================================================ TCP ring pointers
// Per slot: RX_WR (firmware), RX_RD (GD32 pops), TX_WR (GD32 pushes), TX_CM (latched by
// TX_COMMIT), TX_UNA (firmware). 10-bit byte counters; rings are 512 B.
// LE cut 2026-12-05 #3: the five 8 x 10 arrays are distributed RAMs (RAM16X4D) instead of 400
// flip-flops. All five are read (asynchronously) and written at ONE slot index p_slot per cycle:
// the SPI side when it uses a pointer this cycle (ring byte, pop, push, slot status read,
// TX_COMMIT), otherwise the CPU (pointer MMIO). A CPU pointer access in a cycle the SPI side
// uses them is stalled for that cycle (c_blocked). During reset the arrays are cleared, one slot
// per cycle (rst lasts far longer than 8 cycles). rx_ne keeps "RX ring not empty" per slot for
// the event line, updated whenever RX_WR or RX_RD of a slot is written.
reg  [9:0]  pt_rx_wr [0:7], pt_rx_rd [0:7], pt_tx_wr [0:7], pt_tx_cm [0:7], pt_tx_una [0:7];
reg  [7:0]  rx_ne = 0;
reg         ne_we = 1'b0;
reg  [2:0]  ne_slot = 0;
reg  [9:0]  ne_a = 0, ne_b = 0;
reg  [2:0]  clr_slot = 0;
wire [2:0]  sp_pslot   = st_commit ? bus_wdata[2:0] : sp_ring ? sp_slot : bus_addr[5:3];
// pointer MMIO is only reached by data accesses, so the slot comes from the data address (no
// fetch/data address multiplexer in front of the pointer RAMs; timing closure 2026-12-05)
wire [2:0]  c_ptr_slot = mem_daddr[7:5];
wire [2:0]  c_ptr_k    = mem_daddr[4:2];
wire [2:0]  p_slot     = rst ? clr_slot : sp_ptr_use ? sp_pslot : c_ptr_slot;
wire [9:0]  s_rx_wr  = pt_rx_wr[p_slot],  s_rx_rd  = pt_rx_rd[p_slot];
wire [9:0]  s_tx_wr  = pt_tx_wr[p_slot],  s_tx_una = pt_tx_una[p_slot];
wire [9:0]  s_tx_cm  = pt_tx_cm[p_slot];
// Timing closure round 4: copies of RX_WR, RX_RD, TX_WR and TX_UNA (written exactly like the
// originals) are read at q_slot, decoded directly from bus_addr, for the SPI checks that need
// the result in the same cycle: push room, pop non-empty and the slot status read. That keeps
// the reset / SPI / CPU slot multiplexer p_slot out of those paths.
reg  [9:0]  pq_rx_wr [0:7], pq_rx_rd [0:7], pq_tx_wr [0:7], pq_tx_una [0:7];
wire [2:0]  q_slot   = sp_ring ? sp_slot : bus_addr[5:3];
wire [9:0]  q_rx_wr  = pq_rx_wr[q_slot],  q_rx_rd  = pq_rx_rd[q_slot];
wire [9:0]  q_tx_wr  = pq_tx_wr[q_slot],  q_tx_una = pq_tx_una[q_slot];
wire [9:0]  q_tx_used = q_tx_wr - q_tx_una;
wire        sp_push_ok = bus_wr && sp_ring && !q_tx_used[9];   // < 512 queued
wire        sp_pop_ok  = bus_pop && sp_ring && (q_rx_wr != q_rx_rd);
wire        c_ptr_we   = c_we && c_ptr_acc;                    // never in a cycle with sp_ptr_use
wire [9:0]  c_ptr_d    = mem_wdata[9:0];
wire        we_rx_wr  = rst || (c_ptr_we && c_ptr_k == 3'd0);
wire        we_rx_rd  = rst || (c_ptr_we && c_ptr_k == 3'd1) || sp_pop_ok;
wire        we_tx_wr  = rst || (c_ptr_we && c_ptr_k == 3'd2) || sp_push_ok;
wire        we_tx_cm  = rst || (c_ptr_we && c_ptr_k == 3'd3) || st_commit;
wire        we_tx_una = rst || (c_ptr_we && c_ptr_k == 3'd4);
wire [9:0]  d_rx_rd   = rst ? 10'd0 : sp_pop_ok  ? s_rx_rd + 10'd1 : c_ptr_d;
wire [9:0]  d_tx_wr   = rst ? 10'd0 : sp_push_ok ? s_tx_wr + 10'd1 : c_ptr_d;
wire [9:0]  d_tx_cm   = rst ? 10'd0 : st_commit  ? s_tx_wr : c_ptr_d;
wire [9:0]  d_cpu     = rst ? 10'd0 : c_ptr_d;
always @(posedge clk) begin
    if (we_rx_wr)  pt_rx_wr[p_slot]  <= d_cpu;
    if (we_rx_rd)  pt_rx_rd[p_slot]  <= d_rx_rd;
    if (we_tx_wr)  pt_tx_wr[p_slot]  <= d_tx_wr;
    if (we_tx_cm)  pt_tx_cm[p_slot]  <= d_tx_cm;
    if (we_tx_una) pt_tx_una[p_slot] <= d_cpu;
    if (we_rx_wr)  pq_rx_wr[p_slot]  <= d_cpu;
    if (we_rx_rd)  pq_rx_rd[p_slot]  <= d_rx_rd;
    if (we_tx_wr)  pq_tx_wr[p_slot]  <= d_tx_wr;
    if (we_tx_una) pq_tx_una[p_slot] <= d_cpu;
    clr_slot <= rst ? clr_slot + 3'd1 : 3'd0;
    // rx_ne is updated one cycle after the pointer write (timing closure round 3: the compare no
    // longer sits behind the slot decode and the distributed-RAM read in the same cycle). Writes
    // to the same slot in consecutive cycles are applied in order, so the last one wins.
    ne_we   <= !rst && (we_rx_wr || we_rx_rd);
    ne_slot <= p_slot;
    ne_a    <= we_rx_wr ? d_cpu   : s_rx_wr;
    ne_b    <= we_rx_wr ? s_rx_rd : d_rx_rd;
    if (rst) rx_ne <= 8'd0;
    else if (ne_we) rx_ne[ne_slot] <= (ne_a != ne_b);
end

// ============================================================================ ring RAM (8 KiB)
reg [7:0] rr0 [0:2047], rr1 [0:2047], rr2 [0:2047], rr3 [0:2047];
reg [7:0] rq0, rq1, rq2, rq3;
wire [9:0]  sp_rptr = bus_wr ? s_tx_wr : s_rx_rd;
wire [12:0] sp_ra   = {sp_slot, bus_wr, sp_rptr[8:0]};           // slot*1024 + (TX ? 512 : 0) + ptr
wire [10:0] ra  = sp_ring_use ? sp_ra[12:2] : mem_addr[12:2];
wire [3:0]  rwe = sp_ring_use ? (sp_push_ok ? (4'b0001 << sp_ra[1:0]) : 4'd0)
                              : ((c_we && c_ring) ? mem_wstrb : 4'd0);
wire [31:0] rwd = sp_ring_use ? {4{bus_wdata}} : mem_wdata;
always @(posedge clk) begin
    if (rwe[0]) rr0[ra] <= rwd[7:0];
    if (rwe[1]) rr1[ra] <= rwd[15:8];
    if (rwe[2]) rr2[ra] <= rwd[23:16];
    if (rwe[3]) rr3[ra] <= rwd[31:24];
    rq0 <= rr0[ra]; rq1 <= rr1[ra]; rq2 <= rr2[ra]; rq3 <= rr3[ra];
end

// ============================================================================ mailbox RAM (1 KiB, bytes)
reg [9:0] mbx_rx_rd = 0, mbx_tx_wr = 0;
reg [7:0] mr [0:1023];
reg [7:0] mq;
wire       sp_mpush = bus_wr && sp_mbx && !mbx_tx_wr[9];
wire [9:0] sp_ma = bus_wr ? {1'b1, mbx_tx_wr[8:0]} : {1'b0, mbx_rx_rd[8:0]};
wire [9:0] ma    = sp_mbx_use ? sp_ma : mem_addr[9:0];
wire       mwe   = sp_mbx_use ? sp_mpush : (c_we && c_mbx);
wire [7:0] mwd   = sp_mbx_use ? bus_wdata : (mem_wdata >> {mem_addr[1:0], 3'b000});
always @(posedge clk) begin
    if (mwe) mr[ma] <= mwd;
    mq <= mr[ma];
end

// ============================================================================ command queue + pending bits
reg  [10:0] cmdq [0:15];
reg  [4:0]  q_wp = 0, q_rp = 0;
reg         q_ovf = 0;
wire        q_empty = (q_wp == q_rp);
wire        q_full  = (q_wp[3:0] == q_rp[3:0]) && (q_wp[4] != q_rp[4]);
reg         p_tcp = 0, p_mdone = 0, p_mgo = 0, p_pgo = 0, p_ppop = 0;
wire        c_q_pop  = c_rd && c_io && (mem_addr[11:2] == 10'h006) && !q_empty;
wire        c_done   = c_we && c_io && (mem_addr[11:2] == 10'h007);
always @(posedge clk) begin
    if (sw_cmd && !q_full) cmdq[q_wp[3:0]] <= {sp_code[2:0], bus_wdata};
    if (rst) begin
        q_wp <= 0; q_rp <= 0; q_ovf <= 0;
        p_tcp <= 0; p_mdone <= 0; p_mgo <= 0; p_pgo <= 0; p_ppop <= 0;
    end else begin
        if (sw_cmd) begin
            if (q_full) q_ovf <= 1'b1; else q_wp <= q_wp + 5'd1;
            case (sp_code[2:0])
                3'd1: p_tcp <= 1'b1;   3'd2: p_mdone <= 1'b1;  3'd3: p_mgo <= 1'b1;
                3'd4: p_pgo <= 1'b1;   3'd6: p_ppop <= 1'b1;   default: ;
            endcase
        end else if (c_done && q_empty) begin
            p_tcp <= 0; p_mdone <= 0; p_mgo <= 0; p_pgo <= 0; p_ppop <= 0;
        end
        if (c_q_pop) q_rp <= q_rp + 5'd1;
        if (c_rd && c_io && (mem_addr[11:2] == 10'h006)) q_ovf <= 1'b0;   // reported once
    end
    if (sw_win && bus_addr[11:0] == 12'h106) net_ctrl <= bus_wdata;
end

// ============================================================================ events
reg [1:0] ev_lvl = 0;
reg       ev_ping = 0, ev_dhcp = 0;
wire      c_ev = c_we && c_io && (mem_addr[11:2] == 10'h008);
wire      rx_any = |rx_ne;
always @(posedge clk) begin
    if (rst) begin ev_lvl <= 0; ev_ping <= 0; ev_dhcp <= 0; end
    else begin
        if (c_ev) begin
            ev_lvl <= mem_wdata[1:0];
            if (mem_wdata[2]) ev_ping <= 1'b1;
            if (mem_wdata[4]) ev_dhcp <= 1'b1;
        end
        if (ev_clear && ev_clear_mask[2]) ev_ping <= 1'b0;
        if (ev_clear && ev_clear_mask[4]) ev_dhcp <= 1'b0;
    end
end
assign ev_cpu = {3'd0, ev_dhcp, 1'b0, ev_ping, ev_lvl[1] && !p_mdone, ev_lvl[0] || rx_any};

// ============================================================================ RX frame ring
// rx_clk side writes; CPU reads words. Pointers are word indices with a lap bit (11 bits);
// both cross domains as gray codes of counters that step by one ("chasers").
reg [7:0] xr0 [0:1023], xr1 [0:1023], xr2 [0:1023], xr3 [0:1023];
reg [7:0] xq0, xq1, xq2, xq3;
always @(posedge clk) begin
    xq0 <= xr0[mem_addr[11:2]]; xq1 <= xr1[mem_addr[11:2]];
    xq2 <= xr2[mem_addr[11:2]]; xq3 <= xr3[mem_addr[11:2]];
end

function [10:0] b2g; input [10:0] b; b2g = b ^ (b >> 1); endfunction
function [10:0] g2b;
    input [10:0] g; integer i;
    begin g2b[10] = g[10]; for (i = 9; i >= 0; i = i - 1) g2b[i] = g2b[i+1] ^ g[i]; end
endfunction

// core: tail (written by the CPU) and its chaser towards rx_clk; head from rx_clk
reg  [10:0] rx_tail = 0, tail_pub = 0, tail_g = 0;
reg  [10:0] head_g1 = 0, head_g2 = 0;
wire [10:0] rx_head = g2b(head_g2);
always @(posedge clk) begin
    if (rst) begin rx_tail <= 0; tail_pub <= 0; tail_g <= 0; end
    else begin
        if (c_we && c_io && mem_addr[11:2] == 10'h001) rx_tail <= mem_wdata[10:0];
        if (tail_pub != rx_tail) tail_pub <= tail_pub + 11'd1;
        tail_g <= b2g(tail_pub);
    end
end

// rx_clk writer
// the Gray-to-binary conversion is registered (timing closure 2026-12-05): rd_w lags one more
// rx_clk cycle, which only makes the free-space check more conservative
reg  [10:0] tail_g1 = 0, tail_g2 = 0, rd_w = 0;
always @(posedge rx_clk) begin tail_g1 <= tail_g; tail_g2 <= tail_g1; rd_w <= g2b(tail_g2); end
reg  [10:0] wp = 0, head_pub = 0, head_g = 0;
reg  [12:0] cur = 0;                    // next data byte, absolute (bit 12 = lap)
reg  [10:0] hdr = 0;
reg  [10:0] blen = 0;
reg         in_f = 0, bad = 0, hdr_pend = 0, wrap_pend = 0;
reg  [16:0] acc = 0;
reg  [7:0]  hi = 0;
reg         ph = 0;                     // 1: high byte of a pair is held
reg  [15:0] h_len = 0;
reg  [16:0] h_acc = 0;
reg  [3:0]  xwe;
reg  [9:0]  xrow;
reg  [31:0] xwd;
wire [10:0] cur_w   = cur[12:2];
wire [10:0] d_cur   = cur_w - rd_w;
wire [10:0] d_wp    = wp - rd_w;
wire [10:0] d_wp1   = (wp + 11'd1) - rd_w;
wire        room_ok = ({1'b0, 10'd1023 - wp[9:0]} >= 11'd381);   // header + 1522 B fit before the end
// "header word and first data word free at wp", registered (timing closure 2026-12-05). One
// cycle stale: wp only changes while hdr_pend / wrap_pend block the first byte (a wrap keeps
// wrap_pend one more cycle for this), and rd_w only moves forward (stale = more conservative).
reg         room_wp = 1'b0;
wire [7:0]  rxb = rx_tdata;
wire [16:0] s_pair = {1'b0, acc[15:0]} + {1'b0, hi, rxb} + {16'd0, acc[16]};
wire [16:0] s_odd  = {1'b0, acc[15:0]} + {1'b0, rxb, 8'd0} + {16'd0, acc[16]};
wire        ck_on  = (blen >= 11'd14);
wire [16:0] f1 = {1'b0, h_acc[15:0]} + {16'd0, h_acc[16]};
wire [15:0] h_sum = f1[15:0] + {15'd0, f1[16]};
always @* begin
    xwe = 4'd0; xrow = cur[11:2]; xwd = {4{rxb}};
    if (hdr_pend) begin xwe = 4'b1111; xrow = hdr[9:0]; xwd = {h_len, h_sum}; end
    else if (wrap_pend && !room_ok && !d_wp[10]) begin xwe = 4'b1111; xrow = wp[9:0]; xwd = 32'd0; end
    else if (rx_tvalid && in_f && !bad && (cur[1:0] != 2'd0 || !d_cur[10]) && blen != 11'd1522)
        xwe = 4'b0001 << cur[1:0];
    else if (rx_tvalid && !in_f && !wrap_pend && room_wp)
        begin xwe = 4'b0001; xrow = wp[9:0] + 10'd1; end
end
always @(posedge rx_clk) begin
    if (xwe[0]) xr0[xrow] <= xwd[7:0];
    if (xwe[1]) xr1[xrow] <= xwd[15:8];
    if (xwe[2]) xr2[xrow] <= xwd[23:16];
    if (xwe[3]) xr3[xrow] <= xwd[31:24];
end
always @(posedge rx_clk) begin
    rx_drop <= 1'b0;
    room_wp <= !d_wp[10] && !d_wp1[10];
    if (head_pub != wp) head_pub <= head_pub + 11'd1;
    head_g <= b2g(head_pub);
    if (rx_rst) begin
        wp <= 0; head_pub <= 0; head_g <= 0; in_f <= 0; bad <= 0; hdr_pend <= 0; wrap_pend <= 0;
    end else begin
        if (hdr_pend) begin
            hdr_pend <= 1'b0;
            wp <= cur[12:2] + {10'd0, cur[1:0] != 2'd0};
            wrap_pend <= 1'b1;                                   // check the room left next cycle
        end else if (wrap_pend) begin
            if (room_ok) wrap_pend <= 1'b0;
            else if (!d_wp[10]) wp <= {~wp[10], 10'd0};          // room_ok next cycle clears wrap_pend
        end
        if (rx_tvalid) begin
            if (!in_f) begin                                     // first byte
                in_f <= !rx_tlast; hdr <= wp; blen <= 11'd1; ph <= 1'b0; acc <= 0;
                cur <= {wp + 11'd1, 2'b01};
                bad <= wrap_pend || hdr_pend || !room_wp;                // a 1-byte frame is ignored
            end else begin
                if (!bad && cur[1:0] == 2'd0 && d_cur[10]) bad <= 1'b1;   // ring full
                if (blen == 11'd1522) bad <= 1'b1;                       // too long
                cur <= cur + 13'd1;
                if (blen != 11'd2047) blen <= blen + 11'd1;
                if (ck_on) begin
                    if (!ph) begin hi <= rxb; ph <= 1'b1; end
                    else begin acc <= s_pair; ph <= 1'b0; end
                end
                if (rx_tlast) begin
                    in_f <= 1'b0;
                    if (rx_tuser) begin end                              // bad FCS: counted by the MAC
                    else if (bad || (!bad && cur[1:0] == 2'd0 && d_cur[10]) || blen == 11'd1522) rx_drop <= 1'b1;
                    else if (blen + 11'd1 >= 11'd14) begin
                        hdr_pend <= 1'b1; h_len <= {5'd0, blen + 11'd1};
                        h_acc <= !ck_on ? acc : (ph ? s_pair : s_odd);
                    end
                end
            end
        end
    end
end
always @(posedge clk) begin head_g1 <= head_g; head_g2 <= head_g1; end

// ============================================================================ TX frame buffers
reg [7:0] tr0 [0:1023], tr1 [0:1023], tr2 [0:1023], tr3 [0:1023];
wire twe = c_we && c_txb;
always @(posedge clk) begin
    if (twe && mem_wstrb[0]) tr0[mem_addr[11:2]] <= mem_wdata[7:0];
    if (twe && mem_wstrb[1]) tr1[mem_addr[11:2]] <= mem_wdata[15:8];
    if (twe && mem_wstrb[2]) tr2[mem_addr[11:2]] <= mem_wdata[23:16];
    if (twe && mem_wstrb[3]) tr3[mem_addr[11:2]] <= mem_wdata[31:24];
end
reg  [10:0] tlen0 = 0, tlen1 = 0;
reg  [1:0]  treq = 0;
reg  [1:0]  tdone_s1 = 0, tdone_s2 = 0;
wire [1:0]  tbusy = treq ^ tdone_s2;
wire        c_send = c_we && c_io && (mem_addr[11:2] == 10'h002);
always @(posedge clk) begin
    if (rst) treq <= 0;
    else if (c_send) begin
        if (!mem_wdata[16] && !tbusy[0]) begin tlen0 <= mem_wdata[10:0]; treq[0] <= ~treq[0]; end
        if ( mem_wdata[16] && !tbusy[1]) begin tlen1 <= mem_wdata[10:0]; treq[1] <= ~treq[1]; end
    end
end

// tx_clk reader: one byte per cycle through a 2-entry output queue
reg  [1:0]  treq_s1 = 0, treq_s2 = 0, tdone = 0;
always @(posedge clk) begin tdone_s1 <= tdone; tdone_s2 <= tdone_s1; end
reg         t_act = 0, t_slot = 0;
reg  [10:0] t_i = 0, t_len = 0;
reg         t_infl = 0, t_infl_last = 0;
reg  [1:0]  t_infl_lane = 0;
reg  [7:0]  tq0, tq1, tq2, tq3;
reg  [7:0]  f_d0 = 0, f_d1 = 0;
reg         f_l0 = 0, f_l1 = 0;
reg  [1:0]  f_n = 0;
wire        t_pop   = (f_n != 2'd0) && tx_tready;
wire [2:0]  t_level = {1'b0, f_n} + {2'd0, t_infl} - {2'd0, t_pop};
wire        t_issue = t_act && (t_level < 3'd2);
wire [9:0]  t_row   = {t_slot, t_i[10:2]};
always @(posedge tx_clk) begin
    tq0 <= tr0[t_row]; tq1 <= tr1[t_row]; tq2 <= tr2[t_row]; tq3 <= tr3[t_row];
end
reg [7:0] t_byte;
always @* case (t_infl_lane) 2'd0: t_byte = tq0; 2'd1: t_byte = tq1; 2'd2: t_byte = tq2; default: t_byte = tq3; endcase
always @(posedge tx_clk) begin
    treq_s1 <= treq; treq_s2 <= treq_s1;
    if (tx_rst) begin
        t_act <= 0; t_infl <= 0; f_n <= 0; tdone <= treq_s2;
    end else begin
        // queue: pop and push in the same cycle are allowed
        case ({t_infl, t_pop})
            2'b01: begin f_d0 <= f_d1; f_l0 <= f_l1; f_n <= f_n - 2'd1; end
            2'b10: begin
                if (f_n == 2'd0) begin f_d0 <= t_byte; f_l0 <= t_infl_last; end
                else begin f_d1 <= t_byte; f_l1 <= t_infl_last; end
                f_n <= f_n + 2'd1;
            end
            2'b11: begin
                if (f_n == 2'd1) begin f_d0 <= t_byte; f_l0 <= t_infl_last; end
                else begin f_d0 <= f_d1; f_l0 <= f_l1; f_d1 <= t_byte; f_l1 <= t_infl_last; end
            end
            default: ;
        endcase
        t_infl <= t_issue;
        if (t_issue) begin
            t_infl_lane <= t_i[1:0]; t_infl_last <= (t_i + 11'd1 == t_len); t_i <= t_i + 11'd1;
            if (t_i + 11'd1 == t_len) begin t_act <= 0; tdone[t_slot] <= ~tdone[t_slot]; end
        end else if (!t_act && !t_infl) begin
            if (treq_s2[0] != tdone[0]) begin
                if (tlen0 == 11'd0) tdone[0] <= ~tdone[0];
                else begin t_act <= 1; t_slot <= 0; t_i <= 0; t_len <= tlen0; end
            end else if (treq_s2[1] != tdone[1]) begin
                if (tlen1 == 11'd0) tdone[1] <= ~tdone[1];
                else begin t_act <= 1; t_slot <= 1; t_i <= 0; t_len <= tlen1; end
            end
        end
    end
end
assign tx_tvalid = (f_n != 2'd0);
assign tx_tdata  = f_d0;
assign tx_tlast  = f_l0;

// ============================================================================ MMIO
// 0x00 RX_HEAD R   0x04 RX_TAIL RW   0x08 TX W {slot b16, len} / R busy[1:0]
// 0x10 US_LO R     0x14 US_HI R      0x18 CMDQ R (pops) {valid b31, overflow b30, code b10:8, data}
// 0x1C CMD_DONE W  0x20 EVENTS W     0x24 LOCAL_IP W   0x28 FP_SEEN_HI W {valid b31, mac[47:32]}
// 0x2C FP_SEEN_LO W   0x30 MBX_PTR R {tx_wr b25:16, rx_rd b9:0} / W b0 clear rx_rd, b1 clear tx_wr
// 0x34 NET_CTRL R  0x38 FP_PEER_IP R  0x3C RESTARTS R
// 0x100 + 32n + 4k: slot n pointers, k = RX_WR, RX_RD, TX_WR, TX_CM, TX_UNA
reg [31:0] io_q;
always @(posedge clk) begin
    // decoded from the data address (timing closure 2026-12-05); a fetch may also load io_q,
    // which is harmless: mem_rdata takes io_q only for an MMIO access (c_sel)
    if (c_go && mem_daddr[31:28] == 4'h4) begin
        if (mem_daddr[11:8] == 4'h1) case (mem_daddr[4:2])       // p_slot = CPU slot (not blocked)
            3'd0: io_q <= {22'd0, s_rx_wr};
            3'd1: io_q <= {22'd0, s_rx_rd};
            3'd2: io_q <= {22'd0, s_tx_wr};
            3'd3: io_q <= {22'd0, s_tx_cm};
            3'd4: io_q <= {22'd0, s_tx_una};
            default: io_q <= 32'd0;
        endcase
        else case (mem_daddr[7:2])
            6'h00: io_q <= {21'd0, rx_head};
            6'h01: io_q <= {21'd0, rx_tail};
            6'h02: io_q <= {30'd0, tbusy};
            6'h04: io_q <= uptime_us[31:0];
            6'h05: io_q <= {16'd0, uptime_us[47:32]};
            6'h06: io_q <= {!q_empty, q_ovf, 19'd0, q_empty ? 11'd0 : cmdq[q_rp[3:0]]};
            6'h0C: io_q <= {6'd0, mbx_tx_wr, 6'd0, mbx_rx_rd};
            6'h0D: io_q <= {24'd0, net_ctrl};
            6'h0E: io_q <= fp_peer_ip;
            6'h0F: io_q <= {16'd0, cpu_restarts};
            default: io_q <= 32'd0;
        endcase
    end
    if (c_we && c_io && mem_addr[11:8] == 4'h0) case (mem_addr[7:2])
        6'h09: local_ip <= mem_wdata;
        6'h0A: begin fp_seen_valid <= mem_wdata[31]; fp_seen_mac[47:32] <= mem_wdata[15:0]; end
        6'h0B: fp_seen_mac[31:0] <= mem_wdata;
        default: ;
    endcase
    // mailbox pointers: GD32 side counts, firmware clears
    if (rst) begin mbx_rx_rd <= 0; mbx_tx_wr <= 0; end
    else if (c_we && c_io && mem_addr[11:2] == 10'h00C) begin
        if (mem_wdata[0]) mbx_rx_rd <= 0;
        if (mem_wdata[1]) mbx_tx_wr <= 0;
    end else begin
        if (bus_pop && sp_mbx) mbx_rx_rd <= mbx_rx_rd + 10'd1;
        if (sp_mpush) mbx_tx_wr <= mbx_tx_wr + 10'd1;
    end
end

// ============================================================================ CPU read data
reg [2:0] c_sel = 0;
reg [1:0] c_ba = 0;
reg       c_bank = 0;
always @(posedge clk) begin
    mem_ready <= c_go;
    if (c_go) begin
        c_ba  <= mem_addr[1:0];
        c_bank <= ca[12];
        c_sel <= c_code ? 3'd0 : c_win ? 3'd1 : c_ring ? 3'd2 : c_mbx ? 3'd3 : c_rxb ? 3'd4 : c_io ? 3'd5 : 3'd6;
    end
end
always @* begin
    case (c_sel)
        3'd0: mem_rdata = c_bank ? {cbq3, cbq2, cbq1, cbq0} : {cq3, cq2, cq1, cq0};
        3'd1: mem_rdata = wq;
        3'd2: mem_rdata = {rq3, rq2, rq1, rq0};
        3'd3: mem_rdata = {4{mq}};
        3'd4: mem_rdata = {xq3, xq2, xq1, xq0};
        3'd5: mem_rdata = io_q;
        default: mem_rdata = 32'd0;
    endcase
end

// ============================================================================ SPI read data
// overrides that make GD32 reads consistent while the firmware has not yet acted
reg [2:0]  o_kind = 0;
reg [15:0] o_val  = 0;
reg [1:0]  o_lane = 0;
reg        o_mbx  = 0;
// slot status 0x0400 + 8n: read from the pointer copies at q_slot = bus_addr[5:3]
wire [9:0] st_avail = q_rx_wr - q_rx_rd;
wire [9:0] st_free  = 10'd512 - q_tx_used;
always @(posedge clk) begin
    if (bus_rd) begin
        o_lane <= sp_ring ? q_rx_rd[1:0] : 2'd0;
        o_mbx  <= sp_mbx;
        o_kind <= 3'd0; o_val <= 16'd0;
        if (bus_addr[11:6] == 6'b010000) begin                  // 0x0400-0x043F slot status
            if (!bus_addr[2]) begin o_kind <= 3'd1; o_val <= {6'd0, st_avail}; end
            else              begin o_kind <= 3'd2; o_val <= {6'd0, st_free}; end
        end
        case (bus_addr[11:2])
            10'h124: o_kind <= 3'd3;                            // 0x0490 CMD_BUSY
            10'h181: o_kind <= 3'd4;                            // 0x0604 RX_FULL
            10'h187: begin o_kind <= 3'd5; o_val <= {6'd0, mbx_tx_wr}; end   // 0x061C TX
            10'h1C4: o_kind <= 3'd6;                            // 0x0710 ping BUSY
            10'h1C7: o_kind <= 3'd7;                            // 0x071C RES_COUNT
            default: ;
        endcase
    end
end
reg [31:0] spi_w;
always @* begin
    case (o_kind)
        3'd1: spi_w = {wq[31:16], o_val};                                   // STATE, FLAGS, RX_AVAIL
        3'd2: spi_w = {wq[0] ? o_val : 16'd0, 16'd0};                       // TX_FREE if the slot is open
        3'd3: spi_w = {16'd0, 7'd0, p_tcp, 8'd0};
        3'd4: spi_w = {p_mdone ? 8'd0 : wq[31:24], wq[23:0]};
        3'd5: spi_w = {wq[31:24], wq[23:17], wq[16] | p_mgo, o_val};
        3'd6: spi_w = {wq[31:16], wq[15:9], wq[8] | p_pgo, wq[7:0]};
        3'd7: spi_w = {p_ppop ? 8'd0 : wq[31:24], wq[23:0]};
        default: spi_w = wq;
    endcase
end
assign spi_word  = spi_w;
reg [7:0] rq_b;
always @* case (o_lane) 2'd0: rq_b = rq0; 2'd1: rq_b = rq1; 2'd2: rq_b = rq2; default: rq_b = rq3; endcase
assign spi_fbyte = o_mbx ? mq : rq_b;

endmodule

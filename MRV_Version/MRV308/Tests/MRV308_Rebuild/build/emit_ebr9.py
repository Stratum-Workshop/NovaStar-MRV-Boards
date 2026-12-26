"""HqFPGA backend for 24 KiB code RAM and the 2 KiB CPU/SPI window.

Each byte lane uses explicit 9-bit EBRs with an independent WE. The behavioral
RTL stays the simulation reference. This file only writes new build artifacts.
"""
import argparse
import hashlib
import json
import re
from pathlib import Path


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def primitive(name, address, data, we, q, initial=None):
    params = ['.DATA_WIDTH(9)', '.REGMODE("NOREG")', '.WRITEMODE("READBEFOREWRITE")']
    if initial is not None:
        if len(initial) != 1024:
            raise ValueError('One EBR needs 1024 bytes')
        words = [initial[2*j] | (initial[2*j+1] << 9) for j in range(512)]
        for i in range(32):
            value = sum(words[16*i+j] << (20*j) for j in range(16))
            params.append(f'.INITVAL_{i:02X}("0x{value:080X}")')
    ports = [f'.DI{n}({data}[{n}])' if n < 8 else f".DI{n}(1'b0)" for n in range(18)]
    ports += [f'.DO{n}({q}[{n}])' for n in range(8)]
    ports += [f'.AD{n}({address}[{n}])' for n in range(13)]
    ports += [".CE(1'b1)", ".OCE(1'b1)", '.CLK(clk)', f'.WE({we})',
              ".CS2(1'b0)", ".CS1(1'b0)", ".CS0(1'b0)", ".RST(1'b0)"]
    return 'xsBRAM8KS #(\n ' + ',\n '.join(params) + f') {name}(\n ' + ',\n '.join(ports) + ');\n'


def emit(source, lanes, output, manifest):
    if output.exists() or manifest.exists():
        raise ValueError('Output artifacts already exist')
    text = source.read_text()
    if not re.search(r'parameter RAM_B_AW = 11\s*,', text):
        raise ValueError('Explicit EBR backend requires the 24 KiB / RAM_B_AW=11 SoC')
    if 'debug_hold' in text or 'probe_addr' in text:
        raise ValueError('Production backend expects the ordinary SoC, without debug ports')
    first = text.index('// ============================================================================ code/data RAM\n')
    last = text.index('// ============================================================================ window RAM (512 x 32)\n')
    body = '''// Explicit EBR byte lanes, generated from the recorded firmware files.
wire [12:0] ca=mem_addr[14:2];
wire [3:0] code_strb=mem_wstrb;
wire [31:0] code_wdata=mem_wdata;
wire code_we=c_we && c_code;
wire [12:0] code_ebr_addr={ca[9:0],3'b000};
reg [1:0] code_part_q=0;
always @(posedge clk) code_part_q<=ca[11:10];
wire [7:0] cq0,cq1,cq2,cq3,cbq0,cbq1,cbq2,cbq3;
'''
    lane_hashes = {}
    for bank, chunks in (('', 4), ('b', 2)):
        for lane in range(4):
            path = lanes / f'fw_lane{lane}{bank}.hex'
            lines = path.read_text().splitlines()
            if len(lines) != chunks * 1024 or any(not re.fullmatch('[0-9a-fA-F]{2}', v) for v in lines):
                raise ValueError('Invalid firmware lane: ' + str(path))
            values = [int(v, 16) for v in lines]
            lane_hashes[path.name] = sha(path)
            data = f'code_d{lane}'
            if not bank:
                body += f'wire [7:0] {data}=code_wdata[{lane*8+7}:{lane*8}];\n'
            for part in range(chunks):
                name = f'code{bank}_{lane}_{part}'
                body += f'wire [7:0] {name}_q;\n'
                select = f"ca[12]==1'b{int(bool(bank))} && "
                select += f"ca[{'10' if bank else '11:10'}]=={1 if bank else 2}'d{part}"
                we = f'code_we && code_strb[{lane}] && ({select})'
                body += primitive(name, 'code_ebr_addr', data, we, name+'_q', values[part*1024:(part+1)*1024])
            q = f'cbq{lane}' if bank else f'cq{lane}'
            expr = f'code_part_q[0] ? codeb_{lane}_1_q : codeb_{lane}_0_q' if bank else (
                ' : '.join(f"code_part_q==2'd{i} ? code_{lane}_{i}_q" for i in range(3)) + f' : code_{lane}_3_q')
            body += f'assign {q}={expr};\n'
    text = text[:first] + body + '\n' + text[last:]
    first = text.index('reg [7:0] wr0 [0:511]')
    last = text.index('wire [31:0] wq = {wq3, wq2, wq1, wq0};', first)
    body = '''wire [7:0] wq0,wq1,wq2,wq3;
wire [8:0] wa=sp_win_use ? bus_addr[10:2] : mem_addr[10:2];
wire [3:0] wwe=sw_win ? (4'b1000 >> bus_addr[1:0]) : ((c_we && c_win) ? mem_wstrb : 4'd0);
wire [31:0] wwd=sw_win ? {4{bus_wdata}} : mem_wdata;
wire [12:0] win_ebr_addr={1'b0,wa,3'b000};
'''
    for lane in range(4):
        body += f'wire [7:0] win_d{lane}=wwd[{lane*8+7}:{lane*8}];\n'
        body += primitive(f'window_{lane}', 'win_ebr_addr', f'win_d{lane}', f'wwe[{lane}]', f'wq{lane}')
    text = text[:first] + body + text[last:]
    with output.open('x', newline='\n') as f:
        f.write(text)
    result = dict(backend='explicit_byte9', code_words=6144, code_ebr=24, window_ebr=4,
                  source_sha256=sha(source), output_sha256=sha(output),
                  generator_sha256=sha(Path(__file__)), firmware=lane_hashes)
    with manifest.open('x') as f:
        json.dump(result, f, indent=2)
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, required=True)
    parser.add_argument('--lanes', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--manifest', type=Path, required=True)
    args = parser.parse_args()
    print(json.dumps(emit(args.source, args.lanes, args.output, args.manifest)))

"""Check build provenance and exact hardware trace for the CPU/EBR fix."""
import argparse
import hashlib
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT/'host'))
import jtag_direct


def load(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify(build, direct, run, memory_run):
    record = load(build/'build_record.json')
    assert record['completed'] and record['routed'] and record['timing_accepted']
    assert not record['timing_waivers_applied'] and not record['hold_failing_paths']
    assert record['ebr_backend']=='byte9' and record['ebr']==47 and record['pll']==1
    manifest = load(build/'ebr_backend.json')
    assert sha(build/'ebr_backend.json')==record['ebr_backend_manifest_sha256']
    for name,key in [('mrv_soc_inferred.v','source_sha256'),('mrv_soc.v','output_sha256'),('emit_ebr9.py','generator_sha256')]:
        assert sha(build/name)==manifest[key],name
    for name,digest in manifest['firmware'].items():assert sha(build/name)==digest,name
    upstream = ROOT.parent/'Investigation_2026-12-02/dhcp_fpga_2026-12-03/rtl'
    for entry in record['sources']+record['firmware']:
        source=Path(entry['path'])
        name='mrv_soc_inferred.v' if source.name=='mrv_soc.v' else source.name
        archived=build/name
        # Original absolute paths are historical provenance. Resolve inputs from
        # this checkout, including the shared MAC/PLL sources, without the old PC.
        candidate = archived if archived.exists() else upstream/name
        assert sha(candidate)==entry['sha256'].lower(),name
    for name,key in [('mrv308_rebuild.bit','ascii_bit_sha256'),('mrv308_rebuild_bin.bit','bit_sha256')]:
        assert sha(build/name)==record[key],name
    model_build=ROOT/'fixtures/20261215_105350_cpu_hostname_fixed_1215'
    for name in ('mrv_soc.v','rv32_core.v'):
        assert sha(build/name)==sha(model_build/name),name
    assert '39 checks, 0 failed -> PASS' in (model_build/'tb_soc_resumed.log').read_text()
    commands,check=jtag_direct.validate_direct(direct/'mrv308_rebuild_direct.svf',build/'mrv308_rebuild.bit',build/'build_record.json')
    commands=jtag_direct.prepare_commands(commands)
    plan=load(direct/'clean_plan.json')
    assert commands==plan['commands'] and dict(check,profile='clean')==plan['check']
    result=load(run/'result.json')
    trace=[json.loads(line) for line in (run/'transport.jsonl').read_text(encoding='utf-8-sig').splitlines()]
    actual=[entry['command'] for entry in trace]
    expected=[entry['text'] for entry in commands]
    first=next(i for i in range(len(actual)) if actual[i:i+15]==expected[:15])
    assert actual[first:first+len(expected)]==expected
    for item,response in zip(commands,trace[first:first+len(expected)]):
        if 'tdo' in item:
            value=int(response['response']['tdo'],16)
            assert (value^int(item['tdo'],16))&int(item['mask'],16)==0
    assert result['executed']==len(commands)
    assert result['done'] and result['status']=='002341a0' and result['cpu_gate_passed']
    assert not result.get('error') and not result['persistent_writes']
    bid=int(record['build_id'],16)
    assert result['identity']['hex']==f'4d524231{bid:08x}{bid:08x}'
    for key in ('cpu_restarts_before','cpu_restarts_after'):assert result[key]['hex']=='00000000'
    assert bytes.fromhex(result['hostname']['hex']).rstrip(b'\0')==b'MRV308_Rebuild'
    assert result['mac_before']['hex']=='024d52560308'
    assert result['mac_roundtrip']['hex']=='02aa12345678'
    assert result['mac_restored']['hex']==result['mac_before']['hex']
    phy=record['phy_timing']
    assert int(result['phy_tx_delay']['after'],16)&phy['tx_mask']==phy['tx_value']
    assert int(result['phy_rx_delay']['after'],16)&phy['rx_mask']==phy['rx_value']
    assert result['factory_restored'] and result['final_power']['on']
    assert not result['final_bridge']['halted'] and not result['final_bridge']['nrst_low']
    memory=load(memory_run/'result.json')
    assert memory['cpu_gate_passed'] and not memory.get('error')
    assert memory['code_probe']['verified_words']==6144 and memory['code_probe']['uploaded_words']==6144
    assert memory['code_probe']['lane_hashes']==manifest['firmware']
    expected_words=[]
    for suffix,depth in (('',4096),('b',2048)):
        lanes=[(build/f'fw_lane{lane}{suffix}.hex').read_text().splitlines() for lane in range(4)]
        expected_words.extend(''.join(lanes[lane][address] for lane in (3,2,1,0)).lower() for address in range(depth))
    memory_trace=[json.loads(line) for line in (memory_run/'transport.jsonl').read_text(encoding='utf-8-sig').splitlines()]
    writes=[entry['command'].split()[2] for entry in memory_trace if entry['command'].startswith('W 0048 ')]
    reads=[entry['response']['hex'] for entry in memory_trace if entry['command']=='R 0044 4']
    assert writes[-6144:]==expected_words and reads[-6145:-1]==expected_words
    assert reads[-1]==expected_words[0]
    prior=load(HERE/'hardware_vendor_direct_104211/result.json')
    assert prior['cpu_gate_passed'] and prior['code_probe']['init_only'] and prior['code_probe']['verified_words']==6144
    return dict(build_id=record['build_id'],build=str(build),run=str(run),
                timing_accepted=True,timing=record['timing'],le=record['le'],ebr=record['ebr'],
                backend='explicit_byte9',configuration_rows_verified=check['readback_rows'],
                ebr_words_transmitted=check['ebr_words'],hardware_plan_exact_match=True,
                prior_diagnostic_code_initialization_bytes_verified=24576,
                current_firmware_ram_roundtrip_bytes_verified=24576,
                generated_soc_model_checks_passed=39,
                memory_roundtrip_run=str(memory_run),
                ordinary_cpu_autoboot_passed=True,cpu_restarts=0,hostname='MRV308_Rebuild',
                mac_roundtrip_passed=True,phy_timing_mode_matched=True,
                full_network_acceptance=False,all_network_ebr_buffers_qualified=False,
                factory_restored=True,persistent_writes=False)


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    defaults = {
        'build': ROOT/'fixtures/20261215_181905_cpu_hostname_final_1215',
        'direct': HERE/'direct_cpu_final_1215',
        'run': HERE/'hardware_vendor_direct_182536',
        'memory-run': HERE/'hardware_vendor_direct_105537',
    }
    for name,default in defaults.items():parser.add_argument('--'+name,type=Path,default=default)
    parser.add_argument('--out',type=Path,required=True)
    args=parser.parse_args()
    result=verify(args.build.resolve(),args.direct.resolve(),args.run.resolve(),args.memory_run.resolve())
    args.out.write_text(json.dumps(result,indent=2),encoding='utf-8')
    print('PASS: ordinary CPU autoboot, zero traps/restarts, hostname and MAC; exact JTAG trace and build provenance; current firmware 24 KiB RAM roundtrip and prior diagnostic EBR initialization verified.')

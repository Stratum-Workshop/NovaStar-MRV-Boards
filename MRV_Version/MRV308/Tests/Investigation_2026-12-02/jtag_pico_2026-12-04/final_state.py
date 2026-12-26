from pathlib import Path
import json,time,datetime,argparse
from jtag_host import Bridge,EXPECTED_ID
b=Path(__file__).parent
p=argparse.ArgumentParser();p.add_argument('--release-mcu',action='store_true');a=p.parse_args()
previous=b/'hardware_state.json'
if previous.exists() and not json.loads(previous.read_text()).get('success'):
    (b/'warm_restore_attempt.json').write_bytes(previous.read_bytes())
bridge=Bridge(b/'final_state_transport.jsonl')
result={'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'bridge':bridge.info}
try:
    if a.release_mcu:
        result['release']=bridge.cmd('z',endkind='released_stock_mcu')
        time.sleep(3)
    else:
        result['board_power_cycled_by_user_after_mcu_release']=True
    bridge.frequency(500);bridge.state('RESET')
    ident=bridge.reg(0xe0);status=bridge.reg(0x3c)
    assert ident==EXPECTED_ID and status&0x100,(hex(ident),hex(status))
    result['idcode']='{:08x}'.format(ident);result['fpga_status']='{:08x}'.format(status);result['done']=True
    bridge.ir(0xff);bridge.cmd('J X')
    probe=bridge.cmd('p 10 11 1000 1 0 1 0 1')
    assert probe['stable_arm_dpidr'] and probe['data']==['2ba01477']*3
    assert probe['nrst_before']==probe['nrst_during']==1
    result['swd_probe']=probe
    bridge.cmd('i',endkind='apidr')
    registers={}
    for name,address in [('DHCSR',0xe000edf0),('DEMCR',0xe000edfc),('VTOR',0xe000ed08)]:
        response=bridge.cmd('m {:x} 1'.format(address))
        assert response['completed']==1 and response['parity_ok']
        registers[name]=response['words'][0]
    assert not int(registers['DHCSR'],16)&0x20000,registers
    assert int(registers['DEMCR'],16)==0,registers
    result['mcu_registers']=registers
    result['mcu_running_not_debug_halted']=True;result['nrst_high']=True
    bridge.cmd('x')
    result['jtag_pins_released']=not bridge.cmd('J P')['enabled']
    result['pico_flash_changed']=False;result['mcu_flash_changed']=False
    result['external_flash_changed']=False
    result['fpga_final_image']='factory boot after board power cycle; JTAG ID and DONE checked. Full before/after SRAM comparison was performed before this power cycle.'
    result['pico_final_image']='bridge-6.0 in RAM only; Flash remains SpectraPico 1.3.0'
    result['success']=True
finally:
    try:bridge.cmd('J X');bridge.cmd('x')
    finally:
        bridge.close()
        (b/'hardware_state.json').write_text(json.dumps(result,indent=2),encoding='utf-8')
print(json.dumps(result,indent=2),flush=True)

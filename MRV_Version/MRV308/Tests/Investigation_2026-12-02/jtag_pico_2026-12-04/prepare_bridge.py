from pathlib import Path
import hashlib,json
b=Path(__file__).parent
p=b/'pico_bridge'
p.mkdir(exist_ok=True)
baseline=p/'bridge_4_baseline.c'
if not baseline.exists():baseline=b.parent/'dhcp_fpga'/'pico_bridge'/'bridge.c'
s=baseline.read_text(encoding='utf-8-sig')
(p/'bridge_4_baseline.c').write_text(s,encoding='utf-8')
assert 'bridge-4.0' in s and 'static void jt_command' not in s
s=s.replace('int main(void){',(b/'jtag_extra.inc').read_text(encoding='utf-8')+'\nint main(void){')
s=s.replace('char command[120]','char command[1400]')
s=s.replace("else if(command[0]=='s')status();", "else if(command[0]=='J')jt_command(command+1);\n            else if(command[0]=='s')status();")
s=s.replace('bridge-4.0','bridge-6.0')
s=s.replace('\\"pins\\":[10,11]', '\\"pins\\":[10,11],\\"jtag_pins\\":{\\"tdo\\":18,\\"tck\\":19,\\"tms\\":20,\\"tdi\\":21},\\"jtag_max_bits\\":4096')
# JTAG pins start as inputs, even before the first command.
s=s.replace('uint32_t mask=0x3ffu|(1u<<10)|(1u<<11)|(1u<<28);','uint32_t mask=0x3ffu|(1u<<10)|(1u<<11)|(15u<<18)|(1u<<28);')
(p/'bridge.c').write_text(s,encoding='utf-8')
(p/'CMakeLists.txt').write_text('''cmake_minimum_required(VERSION 3.13)
include("${PICO_SDK_PATH}/external/pico_sdk_import.cmake")
set(PICO_NO_FLASH 1 CACHE BOOL "RAM-only SWD SPI MDIO JTAG bridge" FORCE)
project(mrv308_jtag_bridge C CXX ASM)
pico_sdk_init()
add_executable(mrv308_jtag_bridge bridge.c)
target_link_libraries(mrv308_jtag_bridge pico_stdlib hardware_gpio hardware_clocks)
pico_enable_stdio_usb(mrv308_jtag_bridge 1)
pico_enable_stdio_uart(mrv308_jtag_bridge 0)
pico_set_program_name(mrv308_jtag_bridge "MRV308 SWD SPI MDIO JTAG bridge RAM")
pico_set_program_version(mrv308_jtag_bridge "6.0")
pico_add_extra_outputs(mrv308_jtag_bridge)
''',encoding='utf-8')
(b/'source_manifest.json').write_text(json.dumps({'baseline':str(baseline),'baseline_sha256':hashlib.sha256(baseline.read_bytes()).hexdigest(),'jtag_pinout':{'TDO':18,'TCK':19,'TMS':20,'TDI':21}},indent=2),encoding='utf-8')
print('BRIDGE_6_SOURCES_READY')

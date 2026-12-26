"""Generate bridge-6.2: SWD + SPI + MDIO + FPGA JTAG + GP14 supply relay.

bridge-6.0 was built and hardware-verified on 2026-12-04 from exactly this recipe
(MRV308_Pico_JTAG_verified_20261204): bridge_4_baseline.c + jtag_extra.inc. bridge-6.1
changes only jtag_extra.inc: "J I|D <bits> <hex> P" ends the scan in IRPAUSE/DRPAUSE, which
the HqFPGA burst SVF (xist_bit2burstsvf, ENDDR DRPAUSE) needs to carry the EBR
initialisation. Without the P argument every command behaves as verified.

Output: pico_jtag/build_src/{bridge.c,CMakeLists.txt} and source_manifest.json. RAM-only
image (PICO_NO_FLASH): loading it writes nothing persistent on the Pico.
"""
from pathlib import Path
import hashlib, json

VERSION = 'bridge-6.2'
here = Path(__file__).resolve().parent
baseline = here / 'bridge_4_baseline.c'
extra = here / 'jtag_extra.inc'
power = here / 'power_extra.inc'
out = here / 'build_src'
BASELINE_SHA256 = '8997bbc6'  # prefix of the verified baseline's SHA-256


def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()


def sub(s, old, new):
    assert s.count(old) == 1, f'patch anchor not unique/missing: {old[:60]!r}'
    return s.replace(old, new)


def main():
    s = baseline.read_text(encoding='utf-8-sig')
    assert sha(baseline).startswith(BASELINE_SHA256), 'bridge_4_baseline.c is not the verified baseline'
    assert 'bridge-4.0' in s and 'static void jt_command' not in s
    additions = extra.read_text(encoding='utf-8') + '''
static void power_bus_release(void){
 jt_release();keep_reset=false;halted_mdio=false;prepared=false;release_all();
 gpio_set_dir_in_masked(0x3ffu|(3u<<10)|(1u<<28));
}
''' + power.read_text(encoding='utf-8')
    s = sub(s, 'int main(void){', additions + '\nint main(void){')
    s = sub(s, 'char command[120]', 'char command[1400]')
    s = sub(s, "else if(command[0]=='s')status();",
            "else if(command[0]=='J')jt_command(command+1);\n"
            "            else if(command[0]=='Q')power_command(command+1);\n"
            "            else if(command[0]=='s')status();")
    s = s.replace('bridge-4.0', VERSION)
    s = sub(s, '\\"pins\\":[10,11]',
            '\\"pins\\":[10,11],\\"jtag_pins\\":{\\"tdo\\":18,\\"tck\\":19,\\"tms\\":20,\\"tdi\\":21},'
            '\\"jtag_max_bits\\":4096,\\"jtag_pause_end\\":true,'
            '\\"power_gpio\\":14,\\"power_active_high\\":true')
    # JTAG pins start as inputs, even before the first command (as verified in bridge-6.0).
    s = sub(s, 'uint32_t mask=0x3ffu|(1u<<10)|(1u<<11)|(1u<<28);',
            'uint32_t mask=0x3ffu|(1u<<10)|(1u<<11)|(15u<<18)|(1u<<28);')
    s = sub(s, 'stdio_init_all();', 'power_init();stdio_init_all();')
    out.mkdir(exist_ok=True)
    (out / 'bridge.c').write_text(s, encoding='utf-8')
    (out / 'CMakeLists.txt').write_text('''cmake_minimum_required(VERSION 3.13)
if(NOT PICO_SDK_PATH AND DEFINED ENV{PICO_SDK_PATH})
  file(TO_CMAKE_PATH "$ENV{PICO_SDK_PATH}" PICO_SDK_PATH)
endif()
include("${PICO_SDK_PATH}/external/pico_sdk_import.cmake")
set(PICO_NO_FLASH 1 CACHE BOOL "RAM-only SWD SPI MDIO JTAG bridge" FORCE)
project(mrv308_jtag_bridge C CXX ASM)
pico_sdk_init()
add_executable(mrv308_jtag_bridge bridge.c)
target_link_libraries(mrv308_jtag_bridge pico_stdlib hardware_gpio hardware_clocks)
pico_enable_stdio_usb(mrv308_jtag_bridge 1)
pico_enable_stdio_uart(mrv308_jtag_bridge 0)
pico_set_program_name(mrv308_jtag_bridge "MRV308 SWD SPI MDIO JTAG bridge RAM")
pico_set_program_version(mrv308_jtag_bridge "6.2")
pico_add_extra_outputs(mrv308_jtag_bridge)
''', encoding='utf-8')
    (here / 'source_manifest.json').write_text(json.dumps({
        'version': VERSION,
        'baseline': baseline.name, 'baseline_sha256': sha(baseline),
        'jtag_extra_sha256': sha(extra),
        'power_extra_sha256': sha(power),
        'power_gpio': 14, 'power_active_high': True,
        'bridge_c_sha256': sha(out / 'bridge.c'),
        'jtag_pinout': {'TDO': 18, 'TCK': 19, 'TMS': 20, 'TDI': 21},
        'hardware_verified': 'See evidence/jtag_stability_2026-12-14 for this build; no burst acceptance implied',
    }, indent=2), encoding='utf-8')
    print('BRIDGE_6_2_SOURCES_READY')


if __name__ == '__main__':
    main()

from pathlib import Path
import hashlib
import json
import struct

base = Path(__file__).resolve().parents[3]/'Tests/Investigation_2026-12-02'
backups = base.parents[1]/'Programming/Backups/original'
a = (backups/'mcu_pico_swd/GD32F330G8U6_internal_flash_08000000_64KiB_read1.bin').read_bytes()
e = (backups/'external_spi/external_spi_flash_read1.bin').read_bytes()


def u32(data, offset):
    return struct.unpack_from('<I', data, offset)[0]


def check(data, start, trailer, end_marker):
    length = u32(data, start)
    package = data[start:start + 256 + length]
    assert len(package) == 256 + length
    computed = (0x5555 + sum(package)) & 0xFFFF
    stored = struct.unpack_from('<H', data, trailer + 4)[0]
    markers = [u32(data, trailer), u32(data, end_marker)]
    valid = markers == [0x0F1E2D3C, 0x4B5A6978] and computed == stored
    assert valid
    return {
        'package_start_offset': hex(start),
        'header_bytes': 256,
        'application_bytes': length,
        'package_bytes': len(package),
        'package_end_inclusive_offset': hex(start + len(package) - 1),
        'checksum_algorithm': '(0x5555 + sum(header_256_bytes + application_payload)) & 0xffff',
        'checksum_computed': hex(computed),
        'checksum_stored': hex(stored),
        'validity_markers': [f'0x{x:08x}' for x in markers],
        'bootloader_validation_passes': valid,
        'package_sha256': hashlib.sha256(package).hexdigest(),
    }


internal = check(a, 0xC00, 0xF800, 0xFFFC)
external = check(e, 0x101000, 0x100000, 0x10FFFC)
size = internal['package_bytes']
assert a[0xC00:0xC00+size] == e[0x101000:0x101000+size]
summary = {
    'method': 'Static disassembly of directly read resident bootloader; checksum reproduced against saved internal and external Flash. Copy/erase paths were NOT executed as tests.',
    'code_and_padding': '0x08000000..0x08000BFF',
    'application_package_header': '0x08000C00..0x08000CFF',
    'application_vectors': '0x08000D00',
    'saved_prefix_note': 'MCU_resident_bootloader_08000000_0D00.bin includes the loader code/padding AND the 256-byte application package header.',
    'internal_package': internal,
    'external_package': external,
    'entire_header_and_payload_identical': True,
    'routine_addresses': {
        'flash_page_erase': '0x080000AC',
        'flash_word_program': '0x08000110',
        'cleanup_and_jump_to_application_reset_vector': '0x0800016C',
        'copy_internal_package_to_external_flash': '0x080001E0',
        'copy_external_package_to_internal_flash': '0x08000314',
        'select_boot_and_recovery_path': '0x08000470',
        'validate_internal_package': '0x080004C4',
        'validate_external_package': '0x08000560',
        'spi_flash_read': '0x08000934',
        'loader_main': '0x08000B24',
    },
    'recovery_copy_ranges_from_code': {
        'external_to_internal': 'Erases 1KiB pages 0x08000C00..0x0800FC00, copies package from external 0x101000 to internal 0x08000C00, writes markers at 0x0800F800 and 0x0800FFFC, checksum word at 0x0800F804.',
        'internal_to_external': 'Erases external 64KiB sector at 0x100000, copies package from internal 0x08000C00 to external 0x101000, writes marker/checksum at 0x100000 and marker at 0x10FFFC.',
    },
    'boot_decision_from_disassembly': {
        'software_reset_flag_set': 'RCU_RSTSCK bit28 (SWRSTF): clear reset flags; if external is valid, copy external to internal; otherwise if internal is valid, copy internal to external; otherwise fail.',
        'software_reset_flag_clear': 'If both copies are valid, jump without a copy. If only one is valid, repair the other. If both are invalid, fail.',
        'failure': 'Loader main delays, sets FAULTMASK and requests software reset with AIRCR=0x05FA0004.',
    },
    'limitations': 'Copy behavior is inferred from machine code and address/command constants. No destructive bootloader recovery path or modified firmware was tested.',
}
(base / 'analysis/MCU_resident_bootloader_analysis.json').write_text(
    json.dumps(summary, ensure_ascii=False, indent=2), encoding='utf-8')
print('BOOTLOADER_CHECKSUM_VERIFIED', internal['checksum_stored'])
print('HEADER_AND_PAYLOAD_EQUAL', size, 'bytes')

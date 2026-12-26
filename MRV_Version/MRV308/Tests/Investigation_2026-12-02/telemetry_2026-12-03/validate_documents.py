"""Validate the English requirements/report against saved telemetry evidence."""
import argparse
import hashlib
import json
import re
from pathlib import Path
from urllib.parse import unquote

b = Path(__file__).resolve().parent
names = ['Requirements.md', 'Preliminary_Telemetry_Report.md']
requirements = (b / names[0]).read_text(encoding='utf-8-sig')
ids = re.findall(r'\*\*([A-Z]+-\d\d)', requirements)
assert len(ids) == len(set(ids)) == 54, len(ids)
for name in names:
    text = (b / name).read_text(encoding='utf-8-sig')
    assert text and '\ufffd' not in text, name
    assert text.count('```') % 2 == 0, name
    assert not re.search('[\u0400-\u04ff]', text), name
    for link in re.findall(r'\]\(([^)]+)\)', text):
        target = unquote(link.split('#', 1)[0])
        if target and not target.startswith(('http://', 'https://')) and target.endswith('.md'):
            assert (b / target).is_file(), (name, link)
for token in ['MRV308_Rebuild', 'NET-06', 'five', 'iperf3', '0011', 'OPT-03', 'MON-10', 'Materials']:
    assert token.lower() in requirements.lower(), token
assert all(f'**{prefix}-' in requirements for prefix in ['ARC', 'OPT', 'NET', 'WEB', 'TIME', 'MON', 'TEST', 'LOG', 'DEL'])
summary = json.loads((b / 'telemetry_summary.json').read_text(encoding='utf-8-sig'))
restore = json.loads((b / 'restoration_result.json').read_text(encoding='utf-8-sig'))
assert summary['mcu_configuration_restored_all_runs']
assert summary['network_test']['sent'] == summary['network_test']['exact_echoes'] == 1033
assert summary['network_test']['counter_check']
assert restore['udp_final_15_of_15'] and restore['pico_version'] == 'bridge-4.0'
result = {
    'language': 'en',
    'requirements_identifiers': ids,
    'identifier_count': len(ids),
    'markdown_fences_and_local_links_valid': True,
    'hardware_restored': True,
    'files': {name: {'bytes': (b/name).stat().st_size, 'sha256': hashlib.sha256((b/name).read_bytes()).hexdigest()} for name in names},
}
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--out', type=Path, default=b/'test-results/documents_validation.json')
args = parser.parse_args()
args.out.parent.mkdir(parents=True, exist_ok=True)
args.out.write_text(json.dumps(result, indent=2)+'\n', encoding='utf-8')
print('PASS: 54 unique requirement IDs, English documents, local links and saved telemetry/restoration evidence')

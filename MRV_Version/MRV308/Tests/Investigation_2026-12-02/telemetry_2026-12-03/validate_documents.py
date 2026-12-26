import re,json,hashlib
from pathlib import Path
b=Path(__file__).parent
names=['Requirements.md','Требования.md','Preliminary_Telemetry_Report.md','Отчёт_о_предварительной_телеметрии.md']
en=(b/names[0]).read_text();ru=(b/names[1]).read_text()
ids=lambda s:re.findall(r'\*\*([A-Z]+-\d\d)',s)
assert ids(en)==ids(ru),(ids(en),ids(ru))
assert len(ids(en))==len(set(ids(en)))==54,len(ids(en))
for name in names:
 p=b/name;s=p.read_text();assert s and '\ufffd' not in s
 assert s.count('```')%2==0,name
 for link in re.findall(r'\]\(([^)]+)\)',s):
  if not link.startswith(('http://','https://')) and link.endswith('.md'):assert (b/link).is_file(),(name,link)
 if name in names[:2]:
  for token in ['MRV308_Rebuild','NET-06','five' if name==names[0] else 'пять','iperf3','0011','OPT-03','MON-10','Materials' if name==names[0] else 'Материалы']:
   assert token.lower() in s.lower(),(name,token)
  assert all(f'**{x}-' in s for x in ['ARC','OPT','NET','WEB','TIME','MON','TEST','LOG','DEL'])
summary=json.loads((b/'telemetry_summary.json').read_text());restore=json.loads((b/'restoration_result.json').read_text())
assert summary['mcu_configuration_restored_all_runs']
assert summary['network_test']['sent']==summary['network_test']['exact_echoes']==1033
assert summary['network_test']['counter_check']
assert restore['udp_final_15_of_15'] and restore['pico_version']=='bridge-4.0'
result={'requirements_identifiers':ids(en),'identifier_count':len(ids(en)),'languages_match':True,'markdown_fences_and_local_links_valid':True,'hardware_restored':True,'files':{n:{'bytes':(b/n).stat().st_size,'sha256':hashlib.sha256((b/n).read_bytes()).hexdigest()} for n in names}}
(b/'documents_validation.json').write_text(json.dumps(result,indent=2),encoding='utf-8');print(json.dumps(result,indent=2))

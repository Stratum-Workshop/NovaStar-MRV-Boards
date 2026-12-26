import json, csv, hashlib, re
from pathlib import Path
from collections import defaultdict, Counter
from pypdf import PdfReader

base = Path(__file__).resolve().parents[3]
out = base/'Tests/Investigation_2026-12-02'
(out/'analysis'/'datasheets').mkdir(parents=True, exist_ok=True)
for path in (base/'Datasheets').glob('*.pdf'):
    reader = PdfReader(path)
    text = '\n\n'.join(f'=== PDF PAGE {i+1} ===\n{p.extract_text()}' for i,p in enumerate(reader.pages))
    dest=out/'analysis'/'datasheets'/(path.stem+'.txt')
    dest.write_text(text,encoding='utf-8')
    print(path.name, len(reader.pages), len(text))

m=json.loads((base/'Pinout/MRV308.fpgamap.json').read_text(encoding='utf-8-sig'))
parent={}
def find(x):
    parent.setdefault(x,x)
    if parent[x]!=x: parent[x]=find(parent[x])
    return parent[x]
def union(a,b): parent[find(a)]=find(b)
with (base/'Pinout/connections.csv').open('w',encoding='utf-8-sig',newline='') as f:
    w=csv.writer(f);w.writerow(['From','To','Status','Net','Note','Series_element_not_direct_net'])
    for c in m['Connections']:
        a,b=c['From']['Key'],c['To']['Key']; note=c.get('Note','')
        series=bool(re.search(r'through|\u0447\u0435\u0440\u0435\u0437|R\d+.*-| - R\d+',note,re.I))
        w.writerow([a,b,c['Status'],c.get('Net',''),note,series])
        # Connectivity paths, not necessarily equipotential nets: preserve series warnings separately.
        union(a,b)
groups=defaultdict(list)
for pin in parent: groups[find(pin)].append(pin)
groups=[sorted(v) for v in groups.values()]
groups.sort(key=lambda g:g[0])
summary={'name':m['Name'],'updated':m['UpdatedAt'],'components':m['Components'],
         'connection_count':len(m['Connections']),'statuses':dict(Counter(c['Status'] for c in m['Connections'])),
         'connectivity_groups_not_equipotential_nets':groups,'pin_notes':m['PinNotes'],
         'archived_connections_excluded':m['ArchivedConnections']}
(out/'analysis'/'map_summary.json').write_text(json.dumps(summary,ensure_ascii=False,indent=2),encoding='utf-8')
lines=['# Connectivity paths from RX708_3.fpgamap.json','',
       'Source measurements retained. Paths can include resistors; these groups are not proof of direct shorts. Archived entries excluded.','']
for i,g in enumerate(groups,1):
    lines.append(f'{i}. '+', '.join(g))
lines+=['','# Pin notes','']
for pin,n in m['PinNotes'].items():
    if n.get('Note') or n.get('Net'): lines.append(f"- {pin} [{n.get('Status')}]: {n.get('Net','')} {n.get('Note','')}")
(out/'analysis'/'connectivity_paths.md').write_text('\n'.join(lines),encoding='utf-8')
print('MAP',len(m['Components']),'components',len(m['Connections']),'connections',len(groups),'groups')
print('\n'.join(x for x in lines if any(y in x for y in ['J6.','J11.','J12.','U3.','U5.'])))

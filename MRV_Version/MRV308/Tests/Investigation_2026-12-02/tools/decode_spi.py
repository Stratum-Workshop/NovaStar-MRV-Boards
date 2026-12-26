"""Decode passive candidate SPI pins; keep timing and phase variants explicit."""
from pathlib import Path
import json,struct,collections,csv,statistics
base=Path(__file__).resolve().parents[1]
backups = base.parents[1]/'Programming/Backups/original'
allrows=[];periods=[];counts=collections.Counter();elapsed=[]
for path in sorted((base/'analysis'/'pico_packed125M').glob('capture*.json')):
    h=json.loads(path.read_text());w=path.with_suffix('.bin').read_bytes();rate=h['rate_hz']
    elapsed.append({'file':path.name,'expected_us':len(w)/rate*1e6,'measured_us':h['elapsed_us']})
    edges=[i for i in range(1,len(w)) if ((w[i]^w[i-1])>>1)&1]
    groups=[];group=[]
    for j in edges:
        if group and j-group[-1]>40:groups.append(group);group=[]
        group.append(j)
    if group:groups.append(group)
    for group in groups:
        counts[len(group)]+=1
        rising=[j for j in group if (w[j]>>1)&1]
        periods.extend(b-a for a,b in zip(rising,rising[1:]) if b-a<10)
        variants={}
        for delay in [-1,0,1]:
            vals=[]
            for pin in [3,7]:
                value=0
                for j in rising:value=(value<<1)|((w[max(0,min(j+delay,len(w)-1))]>>pin)&1)
                vals.append(format(value,'010x'))
            variants[delay]=vals
        allrows.append({'file':path.stem,'start_sample':group[0],'time_us':group[0]/rate*1e6,
           'clock_edges':len(group),'bits':len(rising),'mosi':variants[0][0],'miso':variants[0][1],
           'mosi_delay1':variants[1][0],'miso_delay1':variants[1][1],
           'mosi_early1':variants[-1][0],'miso_early1':variants[-1][1],
           'flash_cs_GP5_min':min((x>>5)&1 for x in w[group[0]:group[-1]+1]),
           'flash_cs_GP5_max':max((x>>5)&1 for x in w[group[0]:group[-1]+1])})
with (base/'analysis'/'spi_transactions.csv').open('w',encoding='utf-8-sig',newline='') as f:
    dw=csv.DictWriter(f,fieldnames=list(allrows[0]));dw.writeheader();dw.writerows(allrows)
complete=[r for r in allrows if r['bits']==40 and r['clock_edges']==80]
summary={'sampling_hz':125000000,'packet_group_gap_samples_threshold':40,
  'estimated_sck_hz':125e6/statistics.mean(periods),'sck_period_samples_histogram':dict(collections.Counter(periods)),
  'packet_edge_counts':dict(counts),'complete_40bit_frames':len(complete),
  'mosi_frequencies':dict(collections.Counter(r['mosi'] for r in complete)),
  'miso_frequencies':dict(collections.Counter(r['miso'] for r in complete)),
  'miso_delay1_frequencies':dict(collections.Counter(r['miso_delay1'] for r in complete)),
  'mosi_delay1_equal_fraction':sum(r['mosi']==r['mosi_delay1'] for r in complete)/len(complete),
  'miso_delay1_equal_fraction':sum(r['miso']==r['miso_delay1'] for r in complete)/len(complete),
  'all_complete_frames_flash_cs_inactive':all(r['flash_cs_GP5_min']==1 for r in complete),
  'capture_duration_validation':elapsed,
  'interpretation':'CPOL=1, rising-edge capture (mode 3 candidate). SCK/MOSI/MISO from measured MCU PA5/PA7/PA6 nets. NSS PA4 not captured; frame grouping is inferred from clock gaps. No protocol meaning is assigned to command 0x53 without further evidence.'}
(base/'analysis'/'spi_decode_summary.json').write_text(json.dumps(summary,indent=2),encoding='utf-8')
print(json.dumps(summary,indent=2));print('FIRST_FRAMES',complete[:5])

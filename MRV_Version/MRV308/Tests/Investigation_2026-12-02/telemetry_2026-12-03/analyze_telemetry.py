import json,statistics,datetime
from pathlib import Path
b=Path(__file__).parent
records=[json.loads(s) for s in (b/'telemetry_raw.jsonl').read_text(encoding='utf-8-sig').splitlines()]
runs={}
for x in records:
 r=x['response']
 if r.get('kind')=='mcu_adc_sample':runs.setdefault(x['run'],{})[r['channel']]=r
summary={'test_date_local':'2026-12-03 Europe/Moscow','user_multimeter':{'MRV308_supply_V':4.89,'Pico_supply_V':4.66,'Pico_probe_point':'not specified by user; not assumed to be VSYS or 3V3'},'mcu_runs':[],'calibration_assumptions':{'VREFINT_nominal_V':1.2,'temperature_V25_nominal_V':1.44,'temperature_slope_V_per_C':.00408,'absolute_temperature_calibrated':False,'mcu_halted_during_test':True,'ADC_clock_source':'APB2/8, configured 1 MHz at reset IRC8M','ADC_sample_cycles':239.5,'discarded_initial_conversions_per_channel':4,'retained_samples_per_channel_per_run':16}}
for k,v in sorted(runs.items()):
 mean={c:r['sum']/r['count'] for c,r in v.items()};vdda=1.2*4095/mean[17];volts={c:1.2*mean[c]/mean[17] for c in mean if c!=17};temp=25+(1.44-volts[16])/.00408
 summary['mcu_runs'].append({'run':k,'raw_means':mean,'VDDA_estimate_V':vdda,'channel_voltage_estimates_V':volts,'MCU_temperature_typical_formula_C':temp,'one_point_divider_ratio_from_user_VIN':4.89/volts[2]})
summary['mcu_configuration_restored_all_runs']=all(x['response']['configuration_restored'] and x['response']['mcu_still_halted'] for x in records if x['response'].get('kind')=='mcu_adc_finished')
pico=[x['response'] for x in records if x['response'].get('kind')=='pico_adc_sample'];summary['pico_ADC_observation']={'channels':[2,3,4],'all_readings_full_scale':all(x['min']==x['max']==4095 for x in pico),'samples_per_channel':sum(x['count'] for x in pico if x['channel']==2),'valid_voltage_temperature_measurement':False,'cause':'not isolated; no conversion to volts or degrees is justified'}
network=json.loads((b/'network_telemetry_test.json').read_text());summary['network_test']={k:v for k,v in network.items() if k!='samples'}
summary['mcu_temperature_typical_formula_range_C']=[min(r['MCU_temperature_typical_formula_C'] for r in summary['mcu_runs']),max(r['MCU_temperature_typical_formula_C'] for r in summary['mcu_runs'])]
summary['VDDA_estimate_range_V']=[min(r['VDDA_estimate_V'] for r in summary['mcu_runs']),max(r['VDDA_estimate_V'] for r in summary['mcu_runs'])]
summary['PA2_sense_estimate_range_V']=[min(r['channel_voltage_estimates_V'][2] for r in summary['mcu_runs']),max(r['channel_voltage_estimates_V'][2] for r in summary['mcu_runs'])]
summary['PB1_sensor_node_estimate_range_V']=[min(r['channel_voltage_estimates_V'][9] for r in summary['mcu_runs']),max(r['channel_voltage_estimates_V'][9] for r in summary['mcu_runs'])]
(b/'telemetry_summary.json').write_text(json.dumps(summary,indent=2),encoding='utf-8')
print(json.dumps(summary,indent=2))

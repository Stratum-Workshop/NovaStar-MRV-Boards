import json,datetime,hashlib
from pathlib import Path
b=Path(__file__).parent
s=json.loads((b/'telemetry_summary.json').read_text());final=json.loads((b/'hardware_udp_exchange.json').read_text());assert final['success'] and len(final['tests'])==15
raw=[json.loads(x) for x in (b/'telemetry_raw.jsonl').read_text(encoding='utf-8-sig').splitlines()]
zone=datetime.timezone(datetime.timedelta(hours=3));dates=[datetime.datetime.fromisoformat(x['utc']).astimezone(zone) for x in raw]
rest={'utc':final['utc'],'pico_version':'bridge-4.0','fpga_image_unchanged':True,'ip':final['target'],'mcu':'halted at reset handler; NRST high','phy2':{'tx_d08_11':'0109','rx_d08_15':'0011'},'phy3':{'tx_d08_11':'0109','rx_d08_15':'0011'},'udp_final_15_of_15':True,'adc_writable_configuration_restored':s['mcu_configuration_restored_all_runs'],'flash_programming_performed':False,'usb_restore':'picotool access failed in warm BOOTSEL; user replugged Pico USB with BOOTSEL held; RAM bridge load and functional restoration then succeeded'}
(b/'restoration_result.json').write_text(json.dumps(rest,indent=2),encoding='utf-8')
net=s['network_test'];vdda=s['VDDA_estimate_range_V'];pa=s['PA2_sense_estimate_range_V'];pb=s['PB1_sensor_node_estimate_range_V'];temp=s['mcu_temperature_typical_formula_range_C']
rows=[]
for ch,label in [(2,'PA2 / power sense'),(8,'PB0 / J12(2)'),(9,'PB1 / RT1 node'),(16,'internal temperature'),(17,'internal reference')]:
 vals=[r['raw_means'][str(ch)] for r in s['mcu_runs']];r=[x['response'] for x in raw if x['response'].get('kind')=='mcu_adc_sample' and x['response']['channel']==ch]
 rows.append(f"| {ch} | {label} | {min(vals):.3f}–{max(vals):.3f} | {min(x['min'] for x in r)}–{max(x['max'] for x in r)} | 48 |")
adc_table='\n'.join(rows)
base='Investigation_2026-12-02/telemetry_2026-12-03/'
en=f'''# MRV308 — preliminary telemetry test report

2026-12-03 · Actual hardware measurements; not a completion report for the future web/iperf3 project.

## 1. Outcome and conditions

GD32 ADC channels 2, 8, 9, 16 and 17 were read successfully in three runs. All saved writable ADC, GPIO and clock configurations were restored and MCU halt was verified after each run. FPGA counters, PHY link data and controlled-traffic correlation were also verified. Pico ADC readings were invalid full-scale results and are not converted into physical quantities.

ADC acquisition interval: **{min(dates).strftime('%Y-%m-%d %H:%M:%S')}–{max(dates).strftime('%H:%M:%S')} UTC+03:00 (Europe/Moscow)**. Conditions: MRV308 powered, custom DHCP/UDP FPGA image running, MCU stopped at its reset handler, Pico USB-connected. These are debug/idle MCU conditions, not production full-load temperature conditions.

The user supplied multimeter values **MRV308 supply 4.89 V**, **Pico supply 4.66 V**. The Pico probe point was not specified; it is not assumed to be VSYS, VBUS or 3V3. No direct multimeter calibration of MCU VDDA was obtained. J6(10)/GP0 wording was ambiguous because GP0 passes through a level shifter; the digital shifted signal was not used for analog measurement.

## 2. What can actually be displayed

| Quantity | Current evidence / result | Availability and limits |
|---|---|---|
| FPGA static resource occupation | 7968/12032 LE (66.2%), 9/48 EBR, 1/2 PLL from the current image's build | Available as build metadata; not runtime CPU utilization |
| FPGA uptime and network counters | SPI MRV3 status read repeatedly; monotonic uptime and packet/error counters change | Available now |
| MAC RX/TX packets, FCS and ARP errors | Hardware counters checked against traffic | Available now; counters are 32-bit and need wrap/reset handling |
| Aggregate MAC RX/TX bit/s | Current snapshot has frame counts, not byte counts | Requires byte counters and a defined byte basis; cannot infer from mixed frame counts |
| UDP test payload throughput | {net['host_payload_rx_Mbps']:.6f} Mbit/s each direction in the paced host test | Host-measured test goodput; not aggregate port throughput or a maximum |
| PHY2 link | A43:1A=382C | Decodes as 1000 Mbit/s, full duplex, link up |
| PHY3 link | A43:1A=1000/1002 | Link down; changing ancillary status bits do not indicate link up |
| MCU state and configured clock | DHCSR=00030003, VTOR=0, RCU_CFG0=0 | Debug-halted; reset IRC8M configuration. CPU busy percentage not measured |
| MCU VDDA | Approximately {vdda[0]:.3f}–{vdda[1]:.3f} V | Estimate from nominal 1.2 V internal reference; not meter-calibrated |
| PA2 power-sense node | Approximately {pa[0]:.3f}–{pa[1]:.3f} V | ADC node readable. Board input conversion requires a calibrated divider relationship |
| PB0/J12(2) | Run means approximately 0.560–0.565 V | Readable analog input with within-run variation; external signal purpose not established |
| PB1/RT1 node | Approximately {pb[0]:.3f}–{pb[1]:.3f} V | Readable node; sensor curve/resistors not verified, so no external temperature in degrees |
| MCU internal temperature | Typical-formula result {temp[0]:.1f}–{temp[1]:.1f} °C | Uncalibrated estimate only; absolute sensor offset can be large |
| Pico clock/static image | SDK clock value 125 MHz; bridge 4 ELF text+data+BSS = 110000 bytes | Configured clock and static RAM-resident image size, not actual CPU load/free RAM |
| Pico voltages/internal temperature | All tested ADC readings = 4095 | Invalid/unresolved; no valid voltage or temperature established |
| FPGA/PHY temperatures and separate FPGA/PHY rails | No verified documented acquisition path found in available material | Unavailable; require a verified sensor path or added hardware |
| External Flash/SDRAM/display occupancy | Flash images/partitions known from backups; current FPGA does not instantiate external SDRAM/display logic | Static metadata/state possible; dynamic controller activity/occupancy requires instrumentation |
| Overall runtime utilization of FPGA/MCU/Pico | No complete busy/idle/FIFO-watermark instrumentation exists | Must be implemented and defined per component; do not substitute resource percentages |
| Network UTC, HTTP, ping and iperf3 | Not implemented in current image | Future requirements; host file timestamps are not board NTP time |

## 3. GD32 ADC measurements and conversion

Method: a temporary RAM-only Pico bridge uses SWD to access the **GigaDevice** ADC while Cortex-M4 is halted. It saves configuration, enables the ADC APB clock, selects APB2/8, uses 239.5-cycle samples, enables the internal channels, performs foreground calibration, discards four conversions and retains sixteen per channel per run. At the observed reset clocks the configured ADC clock is approximately 1 MHz. Five channels × 16 retained samples × three runs = **240 retained MCU samples**. Each run took about 196 ms.

| Channel | Signal | Run-mean raw range | All retained raw min–max | Retained samples |
|---|---|---:|---:|---:|
{adc_table}

Calculations use averages from the same run:

```text
VDDA_est = 1.2 * 4095 / ADC17_mean
Vchannel_est = 1.2 * ADCchannel_mean / ADC17_mean
T_MCU_typical = 25 + (1.44 - Vchannel16_est) / 0.00408
```

The nominal values are from GigaDevice documentation, not STM32 constants. GigaDevice warns that the internal temperature sensor's part-dependent offset can be up to 45 °C; the result above is not a calibrated absolute temperature. It can support trends after validation, but cannot alone justify an overtemperature threshold.

The user-measured 4.89 V divided by the estimated PA2 voltage gives a one-point effective divider estimate of roughly **4.92–4.93**. This does not independently verify resistor values or accuracy: it is inferred from that meter reading and nominal VREFINT. Use a documented calibration and at least another supply point before claiming accurate board voltage. No divider ratio was assumed from the earlier uncertain resistor notes.

PB1/RT1 can be exposed as raw ADC/voltage now. Converting it to temperature requires sensor identification, divider values and a verified transfer curve. PB0 was measured in this current state; it need not reproduce the earlier connector-voltage snapshot from another operating state.

## 4. Pico ADC negative result

The temporary bridge used the Pico SDK ADC API for channel 2 (GP28), channel 3 (standard Pico VSYS divider) and channel 4 (internal temperature). Three runs of 128 retained samples per channel produced **384/384 full-scale samples per channel**, 1152 total. The result is not a plausible validated measurement of all three independent sources.

No value such as 3.3 V, VSYS≈9.9 V or a temperature is derived from these readings. The cause was not isolated; reference/analog supply, board implementation/wiring and software state remain troubleshooting candidates, not established causes. The old GP29→J12(2) note was not used; the user corrected that wire to GP28. Internal-channel results do not prove the external GP28 wire is correct.

## 5. Network counter correlation

Eight-second paced UDP echo test, PC 192.168.1.32 → FPGA 192.168.1.60:8080, 512-byte application payloads:

- Sent / exact echoes: **{net['sent']} / {net['exact_echoes']}**; missing/mismatched: **{net['failed_or_missing']}**.
- FPGA UDP RX delta / TX delta: **{net['counter_delta']['udp_rx']} / {net['counter_delta']['udp_tx']}**; both match the host.
- MAC RX / TX frame deltas: **{net['counter_delta']['rx0_frames']} / {net['counter_delta']['tx_frames']}**. Background and control frames explain the difference from UDP counts.
- New FCS errors / ARP failures: **0 / 0**. Existing FCS counter value 6 predates these tests.
- Host application goodput: **{net['host_payload_rx_Mbps']:.6f} Mbit/s per direction**; observed RTT {net['rtt_min_ms']:.3f}–{net['rtt_max_ms']:.3f} ms.

The sender was deliberately paced by a Python/Windows test loop. This is **not maximum throughput, iperf3 compatibility or a measurement of FPGA utilization**. Idle and one-second traffic samples are preserved in `network_telemetry_test.json`. Future real port rates need byte counters; future maximum tests need genuine iperf3 control/data support.

## 6. PHY timing correction to earlier notes

A real discrepancy was found in the prior DHCP report. At this session's start, readback after MCU reset gave D08:15=0011. Writing the earlier documented 0019 stopped RX frame progress and caused the UDP check to fail, despite PHY link up. Restoring **0011** resumed reception and passed 15/15 UDP echoes. **TX D08:11=0109, RX D08:15=0011** are the verified current-image settings. The negative result is retained in `udp_check_rx_delay_0019_failed.json`.

The previous claim that RX=0019 was the verified final operating state is superseded by this readback and A/B test. These settings are image-specific; final RGMII timing constraints and reset/reconnect tests are required. No claim is made that a different implementation should use the same delay selection.

## 7. Restoration and current state

All three ADC runs reported configuration restored and MCU still halted. No MCU Flash, external Flash, Pico Flash or FPGA nonvolatile storage was programmed. FPGA logic/image was not changed during these tests; its uptime continued.

On return from telemetry bridge 5.0, picotool lost access to warm BOOTSEL and an info call crashed. The user replugged Pico USB with BOOTSEL held. The original **RAM bridge 4.0** was then loaded and verified, MCU reset-catch halt re-established, PHY delay readback verified and **15/15 final UDP echoes** passed. That restoration check is `hardware_udp_exchange.json`; it is separate from the 1033-packet correlation test.

Current state: IP **192.168.1.60**, same FPGA SRAM image, MCU halted at reset handler with NRST high, Pico bridge 4.0, both PHY TX=0109/RX=0011. Keeping the current test requires power; production autonomous operation remains a requirement. To return to factory operation, release the bridge/debug state and then fully power-cycle MRV308 as described in the earlier recovery instructions.

## 8. Evidence and next implementation steps

Raw evidence and reproducible sources: `{base}`.

- `telemetry_raw.jsonl`, `telemetry_bridge.jsonl`, `telemetry_summary.json`.
- `network_telemetry_test.json`, `hardware_udp_exchange.json`, `restoration_result.json`.
- `telemetry_extra.inc`, `prepare_telemetry_bridge.py`, `telemetry_host.py`, `analyze_telemetry.py` and the RAM-only bridge images.

Next: implement MCU ADC sampling without halting it, calibrate PA2/temperature, identify RT1, resolve Pico ADC saturation if Pico analog telemetry is needed, instrument byte/busy/FIFO counters, and retain explicit N/A states for inaccessible sensors. No new external sensor or board wiring change was made during this session.

## 9. Sources

- Local `Documents/GD32F330xx Datasheet Rev3.5.pdf`, section 4.14: typical sensor values and sampling time.
- [GigaDevice GD32F3x0 User Manual Rev3.3](https://www.gd32mcu.com/data/documents/userManual/GD32F3x0_User_Manual_Rev3.3.pdf), ADC chapter: acquisition/calibration and absolute-temperature limitation.
- Local measured map `FPGA-Connection-Workbench-v4/RX708_3.fpgamap.json` and confirmed pin CSV.
- Installed Pico SDK 2.3.0 `boards/pico.h` and ADC implementation; [official Pico documentation](https://www.raspberrypi.com/documentation/microcontrollers/pico-series.html).
'''
ru=f'''# MRV308 — отчёт о предварительной проверке телеметрии

03.12.2026 · Реальные аппаратные измерения; не отчёт о готовности будущего веб-интерфейса/iperf3.

## 1. Результат и условия

Успешно прочитаны каналы АЦП GD32 2, 8, 9, 16 и 17 в трёх сериях. После каждой серии восстановлены сохранённые записываемые настройки ADC, GPIO и clocks, проверено сохранение halt MCU. Также проверены счётчики FPGA, link PHY и соответствие счётчиков контролируемому трафику. АЦП Pico вернул недостоверное насыщение; в физические величины эти данные не переводились.

Интервал опроса АЦП: **{min(dates).strftime('%d.%m.%Y %H:%M:%S')}–{max(dates).strftime('%H:%M:%S')} UTC+03:00 (Europe/Moscow)**. Условия: MRV308 включена, работает тестовая DHCP/UDP FPGA, MCU остановлен на первой инструкции после сброса, Pico подключён к USB. Это состояние debug/простоя MCU, а не температура при полной рабочей нагрузке.

Пользователь сообщил измерения мультиметром: **питание MRV308 4,89 В**, **питание Pico 4,66 В**. Точка Pico не уточнена: значение не приписывается VSYS, VBUS или 3V3. Прямой калибровки VDDA MCU мультиметром не получено. Формулировка про J6(10)/GP0 была неоднозначной из-за преобразователя уровней; цифровая линия после преобразователя не использовалась для аналогового измерения.

## 2. Что действительно можно показывать

| Показатель | Наблюдение / результат | Доступность и ограничения |
|---|---|---|
| Статическая занятость FPGA | 7968/12032 LE (66,2%), 9/48 EBR, 1/2 PLL по сборке текущего образа | Доступно как метаданные сборки; не текущая CPU-подобная загрузка |
| Uptime и сетевые счётчики FPGA | Неоднократно прочитан SPI-статус MRV3; uptime и packet/error counters меняются | Доступно сейчас |
| MAC RX/TX frames, FCS, ARP errors | Аппаратные счётчики сверены с трафиком | Доступно; текущие счётчики 32-битные, нужна обработка wrap/reset |
| Полная скорость RX/TX порта в бит/с | В текущем снимке есть frames, но нет byte counters | Требует счётчиков байтов и определения их состава; смешанный трафик нельзя пересчитать из frames |
| Полезная скорость тестового UDP | {net['host_payload_rx_Mbps']:.6f} Мбит/с в каждом направлении в ограниченном тесте | Измерено на ПК для этого потока; не полная скорость порта и не максимум |
| Link PHY2 | A43:1A=382C | 1000 Мбит/с, full duplex, link up |
| Link PHY3 | A43:1A=1000/1002 | Link down; изменение дополнительных статусных битов не означает link up |
| MCU: состояние и настроенная частота | DHCSR=00030003, VTOR=0, RCU_CFG0=0 | Debug halt; reset-конфигурация IRC8M. Процент CPU busy не измерялся |
| VDDA MCU | Примерно {vdda[0]:.3f}–{vdda[1]:.3f} В | Оценка по типовой внутренней опоре 1,2 В; не калибрована мультиметром |
| PA2, точка делителя питания | Примерно {pa[0]:.3f}–{pa[1]:.3f} В | Узел ADC читается. Для питания платы нужен калиброванный коэффициент делителя |
| PB0/J12(2) | Средние серий примерно 0,560–0,565 В | Аналоговый вход читается, внутри серии есть колебания; назначение внешнего сигнала не установлено |
| Узел PB1/RT1 | Примерно {pb[0]:.3f}–{pb[1]:.3f} В | Узел читается; характеристика датчика/резисторы не проверены, градусы внешнего датчика не вычислялись |
| Внутренняя температура MCU | По типовой формуле {temp[0]:.1f}–{temp[1]:.1f} °C | Только некалиброванная оценка; абсолютное смещение датчика может быть большим |
| Pico: частота/статический образ | SDK сообщает 125 МГц; text+data+BSS ELF моста 4 = 110000 байт | Настроенная частота и размер RAM-образа, не текущая загрузка CPU/свободная RAM |
| Напряжения/внутренняя температура Pico | Все проверенные ADC значения равны 4095 | Недостоверно, причина не установлена; достоверных В/°C нет |
| Температуры FPGA/PHY и их отдельные питания | Проверенного документированного пути измерения в доступных материалах не найдено | Недоступно; нужен подтверждённый датчик/дополнительное оборудование |
| Внешняя Flash/SDRAM/выход изображения | Образы/области Flash известны из бекапов; текущая FPGA не содержит контроллеров внешней SDRAM/изображения | Возможны статические сведения/состояние; динамические occupancy/activity требуют счётчиков |
| Текущая общая загрузка FPGA/MCU/Pico | Полного инструментирования busy/idle/FIFO-watermarks нет | Требуется реализация и определение показателя для каждого компонента; процент LE не заменяет её |
| UTC из сети, HTTP, ping и iperf3 | В текущем образе не реализованы | Будущие функции; даты файлов ПК не являются NTP-временем платы |

## 3. Измерения АЦП GD32 и пересчёт

Метод: временный RAM-мост Pico обращается по SWD к АЦП **GigaDevice** при остановленном Cortex-M4. Сохраняет конфигурацию, включает APB clock ADC, выбирает APB2/8, sample time 239,5 циклов, включает внутренние каналы, выполняет foreground calibration, отбрасывает четыре преобразования и сохраняет шестнадцать для каждого канала каждой серии. При наблюдавшихся reset clocks настроенная частота ADC около 1 МГц. Всего пять каналов × 16 отсчётов × три серии = **240 сохранённых отсчётов MCU**. Одна серия занимала около 196 мс.

| Канал | Сигнал | Диапазон средних raw по сериям | Общий min–max raw | Отсчётов |
|---|---|---:|---:|---:|
{adc_table}

Формулы используют средние значения одной серии:

```text
VDDA_est = 1.2 * 4095 / ADC17_mean
Vchannel_est = 1.2 * ADCchannel_mean / ADC17_mean
T_MCU_typical = 25 + (1.44 - Vchannel16_est) / 0.00408
```

Типовые параметры взяты из документации GigaDevice, а не из STM32. Руководство GigaDevice предупреждает о межэкземплярном смещении внутреннего термодатчика вплоть до 45 °C; результат выше не является калиброванной абсолютной температурой. После проверки его можно использовать для трендов, но не как единственное основание порога перегрева.

Отношение пользовательского измерения 4,89 В к оценке PA2 даёт одноточечную оценку эффективного делителя около **4,92–4,93**. Это не независимая проверка номиналов/погрешности: коэффициент выведен из этого измерения и номинального VREFINT. Для достоверного напряжения платы нужна документированная калибровка и хотя бы ещё одна точка питания. По прежним неопределённым примечаниям резисторов коэффициент не назначался.

PB1/RT1 уже можно показывать как raw/напряжение. Для градусов нужны идентификация датчика, делитель и проверенная характеристика. PB0 измерен в текущем состоянии; он не обязан повторять старый снимок напряжений разъёмов из другого рабочего режима.

## 4. Отрицательный результат ADC Pico

Использован Pico SDK ADC API для канала 2 (GP28), 3 (делитель VSYS стандартной Pico) и 4 (внутренняя температура). Три серии по 128 отсчётов каждого канала дали **384/384 насыщенных отсчёта на каждом канале**, всего 1152. Это не подтверждённое измерение трёх независимых источников.

Из этих данных не вычисляются ни 3,3 В, ни VSYS≈9,9 В, ни температура. Причина не изолирована; опора/аналоговое питание, исполнение платы/разводка и программное состояние остаются направлениями диагностики, а не установленными причинами. Старое указание GP29→J12(2) не использовалось: пользователь исправил провод на GP28. Результаты внутренних каналов не доказывают правильность внешнего провода GP28.

## 5. Проверка сетевых счётчиков

Восьмисекундный ограниченный UDP echo: ПК 192.168.1.32 → FPGA 192.168.1.60:8080, полезные данные 512 байт:

- Отправлено / точных ответов: **{net['sent']} / {net['exact_echoes']}**, пропусков/несовпадений **{net['failed_or_missing']}**.
- Прирост UDP RX / TX FPGA: **{net['counter_delta']['udp_rx']} / {net['counter_delta']['udp_tx']}**, совпадает с ПК.
- Прирост MAC RX / TX frames: **{net['counter_delta']['rx0_frames']} / {net['counter_delta']['tx_frames']}**; расхождение с UDP объясняется фоновыми/управляющими кадрами.
- Новых FCS errors / ARP failures: **0 / 0**. Значение FCS=6 накоплено до этих тестов.
- Полезная скорость по данным ПК: **{net['host_payload_rx_Mbps']:.6f} Мбит/с в каждом направлении**; наблюдавшийся RTT {net['rtt_min_ms']:.3f}–{net['rtt_max_ms']:.3f} мс.

Отправка специально ограничивалась циклом Python/Windows. Это **не максимальная скорость, не совместимость с iperf3 и не загрузка FPGA**. Холостые и посекундные снимки сохранены в `network_telemetry_test.json`. Для реальных скоростей порта нужны byte counters; для максимальных тестов — настоящий управляющий/информационный протокол iperf3.

## 6. Исправление прежних сведений о задержке PHY

Выявлено расхождение с прежним DHCP-отчётом. В начале этого сеанса после MCU reset читалось D08:15=0011. Запись ранее указанного 0019 остановила прирост RX frames и вызвала отказ UDP-проверки при сохранённом link up. Возврат **0011** возобновил приём и дал 15/15 UDP-ответов. Проверенные параметры текущего образа: **TX D08:11=0109, RX D08:15=0011**. Отрицательная проверка сохранена в `udp_check_rx_delay_0019_failed.json`.

Прежнее утверждение о RX=0019 как проверенном конечном рабочем состоянии заменяется этим чтением и сравнительным тестом. Значения относятся к данному FPGA-образу; окончательно нужны RGMII constraints и проверки сброса/переподключения. Для другой реализации эти же значения не гарантируются.

## 7. Восстановление и состояние платы

Все три серии АЦП подтвердили восстановление конфигурации и сохранение halt MCU. Flash MCU, внешняя Flash, Flash Pico и энергонезависимая память FPGA не программировались. Логика/образ FPGA в этом сеансе не менялись, uptime продолжался.

При возврате из телеметрического моста 5.0 picotool потерял доступ к тёплому BOOTSEL, а вызов info завершился аварийно. Пользователь переподключил USB Pico с удержанием BOOTSEL. После этого загружен и проверен исходный **RAM-мост 4.0**, восстановлен halt MCU на сбросе, проверены задержки PHY и получены **15/15 финальных UDP-ответов**. Это `hardware_udp_exchange.json`, отдельная проверка от потока 1033 пакета.

Текущее состояние: **192.168.1.60**, тот же SRAM-образ FPGA, MCU остановлен на первой инструкции после сброса при высоком NRST, Pico bridge 4.0, у обоих PHY TX=0109/RX=0011. Для сохранения текущего теста нужно питание; автономная штатная загрузка остаётся требованием будущей реализации. Для возврата к заводской работе отпустить мост/debug-состояние, затем полностью выключить и включить MRV308 по прежней инструкции восстановления.

## 8. Доказательства и дальнейшие работы

Сырые данные и воспроизводимые исходники: `{base}`.

- `telemetry_raw.jsonl`, `telemetry_bridge.jsonl`, `telemetry_summary.json`.
- `network_telemetry_test.json`, `hardware_udp_exchange.json`, `restoration_result.json`.
- `telemetry_extra.inc`, `prepare_telemetry_bridge.py`, `telemetry_host.py`, `analyze_telemetry.py`, RAM-образы моста.

Далее: опрос ADC обычной прошивкой MCU без halt; калибровка PA2/температуры; идентификация RT1; устранение насыщения ADC Pico, если нужна его аналоговая телеметрия; byte/busy/FIFO-счётчики и явные N/A для недоступных датчиков. В этом сеансе новые внешние датчики и изменения разводки платы не устанавливались.

## 9. Источники

- Локальный `Documents/GD32F330xx Datasheet Rev3.5.pdf`, раздел 4.14: типовые параметры датчика и время выборки.
- [GigaDevice GD32F3x0 User Manual Rev3.3](https://www.gd32mcu.com/data/documents/userManual/GD32F3x0_User_Manual_Rev3.3.pdf), глава ADC: опрос/калибровка и ограничения абсолютной температуры.
- Карта `FPGA-Connection-Workbench-v4/RX708_3.fpgamap.json` и CSV подтверждённых выводов.
- Установленный Pico SDK 2.3.0, `boards/pico.h` и ADC implementation; [официальная документация Pico](https://www.raspberrypi.com/documentation/microcontrollers/pico-series.html).
'''
(b/'Preliminary_Telemetry_Report.md').write_text(en,encoding='utf-8')
(b/'Отчёт_о_предварительной_телеметрии.md').write_text(ru,encoding='utf-8')
print('REPORTS_WRITTEN',len(en),len(ru),'RESTORED',rest['udp_final_15_of_15'])

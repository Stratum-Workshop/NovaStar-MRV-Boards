# MRV308_Rebuild — повторное тестирование 14.12.2026

20/20 наборов тестов и моделей прошли. Аппаратная приёмка нового образа не пройдена: vendor burst завершилась DONE=0 на поставленном release_w3 и на свежей сборке. Заводская конфигурация восстановлена, MCU освобождён, питание включено. Постоянная память не записывалась.

## Тесты исходников

Выполнена пересборка перед запуском: GCC 16.2.0, Arm GCC 15.2.1, RISC-V GCC 15.2.0, Icarus 13.0; Python 3.8.10. Точные версии — `tools.txt`.

| Набор | Проверок | Результат |
|---|---:|---|
| test_sntp | 199 | PASS |
| test_journal | 218 | PASS |
| test_store | 95 | PASS |
| test_recovery | 63 | PASS |
| test_calib | 55 | PASS |
| test_http | 267 | PASS |
| test_telemetry | 664 | PASS |
| test_iperf3 | 387 | PASS |
| test_jobs | 124 | PASS |
| test_main | 92 | PASS |
| test_fw | 150 | PASS |
| tb_spi_regs_slave | сценарии | PASS |
| tb_icmp_engine | сценарии | PASS |
| tb_dhcp_client | сценарии | PASS |
| tb_tcp_engine | 1001 | PASS |
| tb_fast_path | 362 | PASS |
| tb_rv32_core | 24306 | PASS |
| tb_mrv_soc | 39 | PASS |
| test_jtag_extra | сценарии | PASS |
| test_jtag_burst | сценарии | PASS |

GD32: **2164 проверок**, без ошибок. Всего явно пронумеровано **28022 проверок**, дополнительно выполнены сценарии SPI/ICMP/DHCP и модели JTAG.

## Сборки и упаковка

- GD32: приложение 54848 Б из 60160 Б; резерв стека **1796 Б**, требование 1536 Б. `app.elf`, `app.map`, `app.bin`, `gd32_build.log`, `gd32_size.txt`. Тестовая сборка использует FW_BUILD=0 и не устанавливалась.
- RISC-V: код 17864 Б, BSS 1412 Б; сформированы восемь EBR lane-файлов. `riscv_build.log`.
- Web: HTML 44468 Б, gzip 15322 Б, образ 16384 Б из 40960 Б. Проверены CRC-32C, gzip и заполнение. `web_part.bin`, `make_web.log`.
- Пакет MCU: 62464 Б; бинарный пакет и Intel HEX совпали, маркеры и checksum проверены. Упаковщик прошёл контроль по заводскому дампу. `mrv308_rebuild_mcu.bin`, `.hex`, `make_package.log`.
- 577/577 файлов в SHA256SUMS совпали: `backup_verify.json`. Синтаксис 20 Python-файлов проверен.

## Свежая FPGA-сборка

Путь: `build\out\20261214_145940_test_run_1214`. BUILD_ID **0x6B20045C**. Все шаги HqFPGA завершились; трассировка выполнена, **10573/12032 LE, 45/48 EBR**, 324 строки инициализации EBR. Источники и lane-файлы сверены с записью сборки.

| Домен | Setup WNS, пс | Hold WNS, пс |
|---|---:|---:|
| ref25 | 38991 | 514 |
| sys125 | 151 | 124 |
| sys62 | 630 | 391 |
| rx0 | 511 | -619 |

TX skew 0 пс. `timing_accepted=false`, `timing_accepted_with_waivers=true`: остаётся RX hold −619 пс с W-RXHOLD-1. Обязательный B-RXH на плате не выполнен, release-слот не создавался. `fresh_build_record.json`, `fresh_route_report.txt`, `fpga_build_runner.log`.

## Подключённая плата

1. Начальная проверка: 512/512 IDCODE правильные, BYPASS без битовых ошибок, но STATUS 0x002352A0 с DONE=0. Все 512 сравнений с заводским STATUS не прошли; чтение конфигурации корректно остановлено. Причина начального состояния не установлена. `jtag_qualification.json`, `.jsonl`, `.log`.
2. После штатного GP14 цикла питания: 512 пар ID/STATUS и 524288 бит Pause-DR BYPASS на 10/100/500/1000 кГц без ошибок. Полный дамп: 1125/1125 строк совпали с заводским эталоном; SHA-256 `d3bff90603ac7bc36e7a27c1e99576ec9f2110b0a5883293664c1f73e9eadf12`. `jtag_after_power_cycle.json`, `.jsonl`, `.bin`, `.log`.
3. Поставленный release_w3: перед попыткой выполнен новый цикл питания, MCU остановлен, 8 пар ID/STATUS совпали с заводскими. Vendor burst при 100 кГц: **1499/1499 команд**, 1478 строк, 2841864 бита, включая 324 строки EBR; **STATUS 0x068340a0, DONE=0**. `vendor_burst_result.json`, `volatile_transport.jsonl`, `volatile_summary.json`.
4. Свежая сборка: отдельный цикл питания и тот же контроль, затем штатная vendor burst при 100 кГц: **1499/1499 команд**, 1478 строк, 2841864 бита, включая 324 строки EBR; **STATUS 0x068340a0, DONE=0**. `fresh_image/vendor_burst_result.json`, `fresh_image/volatile_transport.jsonl`, `fresh_image/volatile_summary.json`.

Функциональная проверка EBR/CPU, DHCP, нового HTTP/SNTP/телеметрии и iperf3 на аппаратуре не выполнялась после отказа DONE. Успешная модель burst не является доказательством её работы на FPGA. Корневая причина отказа загрузки в рамках этого прогона не установлена.

## Конечное состояние

После последней попытки питание выключено на 1 с, включено, выдержано 3 с. Под остановленным MCU восемь пар ID/STATUS снова дали 0x0C1307FD/0x00234180, DONE=1. Затем JTAG-выходы освобождены, debug catch снят, MCU освобождён. Итоговый запрос моста: `halted=false`, `nrst_low=false`, GP14 `on=true`. Pico остался на rebuild-6.2 Flash. Команд записи Flash GD32, внешней Flash, Flash Pico и option bytes не выдавалось. Программные сбросы AIRCR не использовались.

## Примечания запуска

- Windows PowerShell 5.1 теряет кавычки макроса BUSY_ROM в `run_tcp_engine.ps1`: компиляция падает. Тот же скрипт под PowerShell 7.7.0 прошёл без изменений RTL. Оба журнала сохранены: `rtl_tcp_runner.log`, `rtl_tcp_pwsh_runner.log`.
- Скрипты запускались с разрешением выполнения только для дочернего процесса PowerShell; постоянная политика Windows не изменялась.
- В тестовом C-коде GCC выдаёт предупреждения форматирования; в Icarus есть предупреждения timescale. Ошибок проверок нет. GD32 target build собрался без предупреждений.
- В документации имя заводского MCU-дампа без `_read1` устарело; использован проверенный `GD32F330G8U6_internal_flash_08000000_64KiB_read1.bin`.
- Рабочие исходники не редактировались. Созданы доказательства и локальные артефакты сборки/тестов; папка не является Git-репозиторием.

Полная машинная сводка — `summary.json`. Воспроизводимые вспомогательные команды — `verify_offline.py`, `run_volatile.py`, `make_report.py`; полные команды/ответы платы сохранены в JSONL.

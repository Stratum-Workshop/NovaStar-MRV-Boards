# Тесты MRV308

| Каталог | Содержание и статус |
|---|---|
| [MRV308_Rebuild](MRV308_Rebuild/README.md) | RTL, прошивки MCU/RV32, Web UI и модели; CPU/EBR проверены на плате, полная сеть ещё открыта |
| [DHCP/UDP](Investigation_2026-12-02/dhcp_fpga_2026-12-03/DHCP_ETHERNET_REPORT_RU.md) | Отдельный аппаратно проверенный пример 03.12 |
| [Телеметрия](Investigation_2026-12-02/telemetry_2026-12-03/README.md) | ADC/PHY-измерения и контролируемый UDP-трафик |
| [Pin_Control_Test](Pin_Control_Test/README.md) | Наблюдатель проверен; тест выходов FPGA ещё не выполнен |
| [Reports](Reports/) | Ранние отчёты и история исследования |

Сводный статус: [AUDIT_STATUS](../AUDIT_STATUS.md). Слова «PASS» в моделях
не означают автоматического прохождения аппаратной приёмки всей системы.
Результаты повторения после переноса: [REPOSITORY_VALIDATION.md](REPOSITORY_VALIDATION.md).

## Офлайн-проверки из корня репозитория

Python 3.12; Python-тестам ниже не нужен `pyserial` или подключённая плата:

```powershell
$rebuild = Resolve-Path MRV_Version/MRV308/Tests/MRV308_Rebuild
python -B "$rebuild/build/test_emit_ebr9.py"
python -B "$rebuild/host/test_jtag_direct.py"
python -B "$rebuild/host/test_make_fpga_slot.py"
python -B "$rebuild/host/test_jtag_burst.py"
python -B "$rebuild/evidence/fpga_research_2026-12-14/verify_cpu_fix.py" `
  --out "$env:TEMP/mrv308_cpu_verification.json"
```

Проверка CPU использует сохранённые неизменяемые сборки в `fixtures` и сырые
аппаратные JSONL-трассы. Она сопоставляет хеши, JTAG-план, прочитанные данные,
память прошивки и результаты функциональных проверок; новое обращение к плате
не выполняется. Прежние абсолютные пути в оригинальных build records сохранены
как происхождение, валидатор находит данные внутри репозитория.

Для C и RTL нужны [компиляторы и Icarus](../../../Apps/Readme.md):

```powershell
pwsh -File "$rebuild/fw/test/run_tests.ps1" -Cc gcc
pwsh -File "$rebuild/fpga_fw/test/run_host_tests.ps1" -Gcc gcc
pwsh -File "$rebuild/tb/run_unit_tbs.ps1" -IcarusBin C:/iverilog/bin
pwsh -File "$rebuild/tb/run_tcp_engine.ps1" -IcarusBin C:/iverilog/bin
pwsh -File "$rebuild/tb/run_fast_path.ps1" -IcarusBin C:/iverilog/bin
pwsh -File "$rebuild/tb/run_rv32_core.ps1" -IcarusBin C:/iverilog/bin
pwsh -File "$rebuild/tb/run_mrv_soc.ps1" -IcarusBin C:/iverilog/bin
```

Последний тест собирает RISC-V-прошивку; настройте `MRV308_RISCV_BIN` или установите
toolchain по ожидаемому пути. Набор C-тестов `fpga_fw` сам создаёт заголовок busy503
из текстового источника; предварительная FPGA-сборка для него не требуется.
Выходные файлы и журналы новых запусков игнорируются Git.
Если политика Windows требует подписи, добавьте к запуску локального проверенного
скрипта `pwsh -NoProfile -ExecutionPolicy Bypass -File ...`; это действует только
на дочерний процесс и не меняет постоянную политику системы.

Для полной FPGA-сборки служит `MRV308_Rebuild/build/run_build.ps1`.
Используются HqFPGA, совместимый RTL из соседнего DHCP-проекта и backend `byte9`.
Сохранённый каталог `fixtures/20261215_105350_cpu_hostname_fixed_1215`
подтверждает модель, а не завершённую маршрутизацию той промежуточной сборки.

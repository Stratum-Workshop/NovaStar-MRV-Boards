# Контекст CPU/EBR — итог 15.12.2026

## Запрос и результат

Пользователь просил сжать контекст и исправить CPU trap/restart, нулевой hostname,
неподтверждённую работу EBR. Контекст сжат; исправление подтверждено на плате.
Работать без подагентов, разрешение на них пользователь не давал.

## Актуальный проверенный образ

- Build: `build/out/20261215_181905_cpu_hostname_final_1215`.
- BUILD_ID **0x6B218499**, 10490/12032 LE, 47/48 EBR, PLL1.
- Тайминги без waiver: sys125 +492/+90 пс, sys62 +525/+264, rx0 +479/+76.
- Native hardware run: `evidence/fpga_research_2026-12-14/hardware_vendor_direct_182536`.
- Обычный автозапуск, без probe-порта и загрузки кода через SPI: CPU_RESTARTS=0 -> 0,
  hostname MRV308_Rebuild, MAC default024D52560308, тест02AA12345678 и восстановление PASS.
- Clean direct JTAG SRAM STATUS002341A0/DONE1; 1125 config rows readback, 20 EBR packets,
  2560 слов переданы. Exact plan/trace/provenance прошли verify_cpu_fix.py.
- Все 24 КиБ НОВОЙ прошивки отдельно записаны/прочитаны (6144 слова) и CPU запущен:
  `hardware_vendor_direct_105537` через debug образ. Хеши lane-файлов совпадают с final build.
  Предыдущий init-only `hardware_vendor_direct_104211` проверил все исходные 6144 слова
  старой прошивки из bitstream, без SPI upload. Не смешивать эти два вида подтверждения.
- Текущий режим PHY в final test TX0109/RX0011 совпал с SDC. Factory reset оставляет
  TX0009; native runner -PreparePhy временно устанавливает нужные биты и проверяет их.
- Итоговая machine summary: `evidence/fpga_research_2026-12-14/cpu_fix_verified_1215.json`.
- Основной отчёт: `docs/11_CPU_EBR_Diagnostics_RU_2026-12-15.md`.

## Исправления

1. `build/emit_ebr9.py`: явные 9-битные EBR для байтов кода и CPU/SPI-окна, отдельные WE,
   INITVAL из восьми firmware lane-файлов. У исходного inferred образа на плате чтение
   EBR возвращало слова не от выбранных адресов, хотя модель проходила. Точная ошибка
   vendor primitive/bitgen не установлена; работа обхода аппаратно подтверждена.
2. `build/run_build.ps1`: default -EbrBackend byte9, создаёт mrv_soc.v backend-копию,
   сохраняет mrv_soc_inferred.v и ebr_backend.json с хешами исходника/выхода/генератора/fw.
   Python выбирается -Python либо установленный Python312/PATH. Обычный RTL остаётся
   behavioral reference; -EbrBackend inferred нужен для сравнений и старых diagnostic RtlDir.
3. `rtl/rv32_core.v`: mem_valid отменяется во время reset, предотвращая старый pending ready.
   Старый core на направленном reset-from-probe тесте FAIL, исправленный PASS.
4. `fpga_fw/main.c`: HOSTNAME_LEN публикуется ПОСЛЕ всех 32 байтов строки. Старая прошивка
   дала 38/39 в vendor EBR модели из-за раннего чтения hostname; новая 39/39.
5. `tb/tb_rv32_reset.v`, вызов из run_rv32_core.ps1 — регрессия reset со stale response.
6. Native run_experiment.ps1 усилен: strict zero restarts, MAC roundtrip + restore,
   полный STATUS, error влияет на exit code, -PreparePhy с volatile mode/readback.

## Проверки

- rv32_core: 24306 PASS; отдельная reset регрессия PASS.
- Canonical mrv_soc: 39 PASS на новой прошивке.
- Generated EBR9 SoC + vendor EBR models: 39 PASS; модель в
  `build/out/20261215_105350_cpu_hostname_fixed_1215/tb_soc_resumed.log`.
  SHA её mrv_soc.v и rv32_core.v совпал с final build; это проверяет verify_cpu_fix.py.
- emit_ebr9: 4 PASS, включая независимое восстановление всех24576 байтов из INITVAL.
- direct loader 7 PASS, slot packer 8 PASS. Исходные78 evidence SHA сохранены.
- verify_research.py теперь явно маркирует СТАРУЮ baseline сборку до исправления CPU;
  её старый cpu_acceptance=false не является текущим результатом.

## История и ограничения

- Diagnostic copies: build/diagnostics/cpu_trap, cpu_probe, cpu_ebr9; генераторы в evidence.
- Исходный trap зафиксирован PC0/IR0/boot-fetch0 вместо00005197. Перенос EBR после
  config readback и TAP reset не помогли. Маленький EBR контроль на плате PASS.
- `20261215_104328_cpu_ebr9_release_1215` прошёл ordinary CPU boot, но имел ещё старый
  порядок hostname и factory TX0009. Его не выдавать за окончательную сборку.
- `20261215_105350_cpu_hostname_fixed_1215` был прерван на route round17, bit/record не
  завершены. Модель из него позднее доведена до PASS; не утверждать успешную сборку105350.
- Старый burst путь остаётся нерабочим (DONE0). Используется validated clean direct loader.
- Полная аппаратная сеть DHCP/HTTP/SNTP/iperf, line-rate RX, все сетевые EBR и длительная
  нагрузка НЕ приняты. Подтверждены CPU autoboot, код24КиБ и MAC-window roundtrip.

## Плата и восстановление

FPGA SL2-12E-8F256C ID0C1307FD. Pico rebuild-6.2 уже в Flash, COM23.
GP14 active-high power relay; JTAG GP18TDO/19TCK/20TMS/21TDI, 500кГц.
Конец всех завершённых hardware runs: power cycle, h, восемь factory ID/status pairs
(00234180), J X, z, wait3s, ?, Q ?. Сейчас factory восстановлена, MCU/JTAG освобождены,
NRST высокий, питание включено. Никаких Flash/option bytes/Pico permanent writes в задаче.
Активных процессов/проверок не осталось. Не прерывать hardware runner до finally.

## Инструменты и повтор проверки

Workspace E:/Projects/Tests/ControlBoardRemake/MRV308, PowerShell. Git/AGENTS.md не найдены.
Python: C:/Users/globi/.cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe
(pyserial отсутствует; hardware runner использует .NET SerialPort с DTR/RTS=true).
HqFPGA: HQFPGA/build/win_x64/bin/hqfpga.exe 3.0.5. Icarus: tools/msys2/ucrt64/bin.

Native acceptance: evidence/fpga_research_2026-12-14/run_experiment.ps1 -Variant vendor_direct
-PlanPath <validated clean_plan.json> -Khz 500 -PreparePhy. Без debug flags для final build.
Он сам восстанавливает factory; не оставляет новый образ установленным.
Проверка итогов: verify_cpu_fix.py --build <finalbuild> --direct <direct_cpu_final_1215>
--run <hardware_vendor_direct_182536> --memory-run <hardware_vendor_direct_105537> --out <new.json>.
Прямой SVF/plan: evidence/fpga_research_2026-12-14/direct_cpu_final_1215.

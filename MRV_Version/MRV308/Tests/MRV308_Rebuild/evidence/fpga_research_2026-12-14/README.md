# Исследование FPGA 14–15.12.2026

Актуальный итог: [исправление CPU/EBR](../../docs/11_CPU_EBR_Diagnostics_RU_2026-12-15.md).
Образ **0x6B218499** прошёл обычный автозапуск: CPU_RESTARTS=0 → 0,
hostname `MRV308_Rebuild`, MAC roundtrip и восстановление PASS. Все 24 КиБ текущей
прошивки отдельно прошли запись/чтение в диагностическом образе. Тайминги без waiver,
PHY TX=0109/RX=0011 подтверждён. Полная сетевая приёмка ещё не выполнена.

- [Итоговая проверенная сводка](cpu_fix_verified_1215.json), [verifier](verify_cpu_fix.py), [журнал](cpu_fix_verified_1215.log).
- [Обычный аппаратный прогон](hardware_vendor_direct_182536/result.json), [точная трасса](hardware_vendor_direct_182536/transport.jsonl).
- [24 КиБ текущей прошивки: полный roundtrip](hardware_vendor_direct_105537/result.json).
- [Исходная EBR-инициализация: полный readback](hardware_vendor_direct_104211/result.json).
- [Финальный direct план](direct_cpu_final_1215/clean_plan.json).

## Предыдущий этап: загрузка и RX timing

Отчёт этого этапа: [загрузка FPGA и RX timing](../../docs/10_FPGA_Fixes_RU_2026-12-15.md).

Подтверждено: clean direct load `STATUS=0x002341A0`, `DONE=1`, 1125/1125 строк
прочитаны без расхождений; новая сборка проходит setup/hold без waiver.
На этом раннем образе CPU/hostname gate ещё не был пройден. Его исходные результаты
ниже сохранены отдельно от исправления CPU. Заводская конфигурация восстановлена,
постоянная память не записывалась.

- [Машинная сводка](verification_summary_1215.json), [проверка](verify_research.py), [журнал](verification_1215.log).
- [Свежая сборка](fresh_build_record_1215.json), [build log](fresh_build_1215.log).
- [Принятый clean-план](production_clean_plan_1215.json) точно совпадает с [аппаратной трассой](hardware_vendor_direct_094302/transport.jsonl).
- [Hardware result](hardware_vendor_direct_094302/result.json): чистый статус и верный BUILD_ID, CPU gate failed.
- `hardware_refresh250ms_152722`, `hardware_sram_erase_152934`: неудачные попытки исправить burst.
- `hardware_vendor_direct_093104`, `hardware_vendor_direct_094144`: DONE=1 с ошибочными флагами исходной vendor-преамбулы.
- `hardware_vendor_direct_094445`: эксперимент с control word перед EBR, CPU gate также failed; в загрузчик не включён.
- `hardware_vendor_direct_153858`: прерванный прогон без итогового result.json. Восстановление перед продолжением — `hardware_refresh250ms_093011`.
- `vendor_converter`: копия штатного конвертера, шаблонов и его выходных файлов; `direct_1215_validated` создан производственным helper-скриптом.
- `before_1215`: копии изменённых существовавших файлов перед правками 15.12.

`sealion_extracted.txt`, `rtl8211fd_extracted.txt`, `hqfpga_extracted.txt` — извлечённый текст
локальных PDF для поиска; исходные PDF находятся в `Documents` и `HQFPGA/doc`.
`rx_edge_*` — повторный STA старой сохранённой трассировки с исправленным окном;
окончательные показатели берутся из свежей полной сборки 15.12.

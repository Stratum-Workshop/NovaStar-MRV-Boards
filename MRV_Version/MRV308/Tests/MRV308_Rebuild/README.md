# MRV308 Rebuild

Экспериментальная FPGA/MCU-система для [NovaStar MRV308](../../Readme.md),
часть общего репозитория **NovaStar-MRV-Boards**.

**Актуальный проверенный этап — CPU/EBR, 15.12.2026, BUILD_ID `0x6B218499`.**
Чистая SRAM-загрузка через direct JTAG, автозапуск CPU без перезапусков,
hostname и MAC-window round trip прошли. Полная аппаратная сеть
DHCP/HTTP/SNTP/iperf и постоянная установка ещё не приняты.

Полный [статус платы](../../AUDIT_STATUS.md),
[отчёт CPU/EBR](docs/11_CPU_EBR_Diagnostics_RU_2026-12-15.md),
[инструкция загрузки](../../Programming/Readme.md).

| Каталог | Назначение |
|---|---|
| `rtl` | RTL SoC/RV32, SPI и сетевых блоков; `ref` сохраняет прежнюю архитектуру |
| `fpga_fw` | Прошивка soft CPU и host-модель |
| `fw` | Приложение GD32 и C-тесты; аппаратная установка ещё не принята |
| `host` | Клиенты регистров/SPI/JTAG, валидаторы, упаковщики и их тесты |
| `tb` | Направленные RTL-симуляции |
| `build` | Скрипт HqFPGA, EBR-генератор, pin/SDC-ограничения; `out` игнорируется |
| `fixtures` | Неизменяемые снимки проверенных данных, перенесённые из `build/out` |
| `evidence` | Выбранные результаты и сырые трассы, необходимые для проверки |
| `web` | Web UI и mock API; демонстрация не подтверждает работу HTTP на плате |
| `docs` | Архитектура, планы и датированные отчёты |

Сервисный мост и генератор перенесены без копирования в
[Pico_Programmer](../../Pico_Programmer/Readme.md). Зависимый MAC/PLL RTL остаётся
в соседнем `../Investigation_2026-12-02/dhcp_fpga_2026-12-03/rtl`.
Применяется backend **byte9**; `inferred` сохранён для диагностики.

Команды офлайн-тестов: [Tests/Readme.md](../Readme.md).
Сборка: `pwsh -File build/run_build.ps1`, с установленными HqFPGA и RISC-V GCC.
Пути задаются `-HqFpga`/`MRV308_HQFPGA` и `MRV308_RISCV_BIN`.

Прежние [README](docs/README_Historical.md) и
[AUDIT_STATUS](docs/AUDIT_STATUS_Historical.md) сохранены как история.
Исторические команды и абсолютные пути в них не являются инструкцией запуска
после реорганизации. Главный актуальный статус находится у платы.

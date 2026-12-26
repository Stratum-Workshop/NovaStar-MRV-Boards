# Программатор и диагностика через Pico

| Каталог | Назначение |
|---|---|
| [pico_bridge6](pico_bridge6/) | Сервисный мост **rebuild-6.2**: SWD, SPI, MDIO, JTAG и GP14-реле |
| [pico_jtag](pico_jtag/) | Исходный bridge-4 baseline, JTAG/relay-добавки, генератор и модель TAP |
| [diagnostics/pico](diagnostics/pico/) | RAM-наблюдатель GPIO, SPI Flash reader, SWD probe |
| [diagnostics/swd_pico](diagnostics/swd_pico/README.md) | Проверки SWD и чтение MCU |
| [pico_writer](pico_writer/) | Экспериментальный writer; постоянная установка им ещё не принята |

Хостовые клиенты, связанные с регистровой картой Rebuild, находятся в одном месте:
[Tests/MRV308_Rebuild/host](../Tests/MRV308_Rebuild/host/).
Основные команды — `rebuild_bridge.py`, `jtag_host.py`, `jtag_stability.py`.
Python-клиентам оборудования нужен `pyserial`.

Сборка RAM-варианта моста из корня репозитория, после настройки Pico SDK:

```powershell
cmake --fresh -S MRV_Version/MRV308/Pico_Programmer/pico_bridge6 `
  -B MRV_Version/MRV308/Pico_Programmer/pico_bridge6/build -G Ninja `
  -DPICO_BOARD=pico -DMRV_BRIDGE_FLASH=OFF
cmake --build MRV_Version/MRV308/Pico_Programmer/pico_bridge6/build
```

`PICO_SDK_PATH`, `PICO_TOOLCHAIN_PATH`, Python и `picotool_DIR` должны соответствовать
вашей установке. Версии проверенного окружения — в [Apps](../../../Apps/Readme.md).
ELF/UF2 и кэши CMake сохранены локально и исключены из Git.
После перемещения проекта используйте `--fresh`: старый CMakeCache содержит
абсолютный путь к прежнему каталогу. Это пересоздаёт конфигурацию сборки.

Для временного запуска применяется `picotool load -v -x <проверенный ELF>` в RAM.
Команда меняет запущенную программу Pico: сначала проверьте тип образа и подключение.
Flash-вариант включается отдельным `MRV_BRIDGE_FLASH=ON`; это уже постоянная запись.
Факт установки rebuild-6.2 в Pico 14.12 не означает, что требуется повторная установка.

Дальнейшие шаги: [Programming](../Programming/Readme.md).

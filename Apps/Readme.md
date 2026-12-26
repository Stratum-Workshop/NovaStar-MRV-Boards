# Приложения и зависимости

Общие инструменты проекта NovaStar MRV Boards. Поставки приложений и компиляторов
сохранены на этом ПК на прежнем диске, перемещены сюда и исключены из Git.

| Инструмент | Проверенная версия | Настройка |
|---|---|---|
| [HqFPGA](HQFPGA/Readme.md) | 3.0.5 | `Apps/HQFPGA/build/win_x64/bin/hqfpga.exe` |
| RISC-V GCC | xPack 15.2.0 | `MRV308_RISCV_BIN` либо `Apps/Toolchains/xpack-riscv-none-elf-gcc-15.2.0-1/bin` |
| Host GCC | 16.2.0, w64devkit | `-Cc`/`-Gcc` у тестовых скриптов либо PATH |
| Arm GNU Toolchain | 15.2.Rel1 | PATH для `arm-none-eabi-gcc` |
| Icarus Verilog | 13.0 | `-IcarusBin` либо PATH |
| Pico SDK / picotool | 2.3.0 | `PICO_SDK_PATH`, `PICO_TOOLCHAIN_PATH`, `picotool_DIR` |
| Python | 3.12 для офлайн-проверок | Для Python-клиентов оборудования дополнительно `pyserial` |
| PowerShell | Проверялись 5.1 и 7 | Новые команды рекомендуется выполнять в PowerShell 7 |

Файлы HQFPGA следует распаковать непосредственно в `Apps/HQFPGA`, сохранив каталоги
`build`, `doc`, `driver`, `samples`. SDK и компиляторы можно устанавливать отдельно:
скрипты принимают пути и переменные окружения, глобальные настройки не требуются.

`FPGA-Connection-Workbench-v4` оставлен локально как вспомогательное приложение.
Использованная при исследовании карта с историческим именем `RX708_3` перенесена
в `MRV_Version/MRV308/Pinout/MRV308.fpgamap.json`. Её внутреннее название
`RX708 / MRV308` сохранено как происхождение; учитывайте статус отдельных соединений.

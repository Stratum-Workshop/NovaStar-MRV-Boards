# Повторение диагностики

Аппаратно выполненные чтения FPGA: `fpga_readback_isc.cfg`, журналы `../logs/fpga_readback_isc*.txt`. Повтор требует свежего включения MRV308. Команды этого скрипта не стирают память и не записывают прошивку. `fpga_readback_safe.cfg` добавляет проверки состояния и запрет перезаписи существующего выходного файла; этот вариант отдельно на плате не запускался.

Для путей SVF/OpenOCD используйте абсолютные строки с `/`. Исходная оболочка `../../SVF_OpenOCD_Test/run.cfg` при ошибке SVF выполняет ISC DISABLE; перед следующим входом ISC нужен перезапуск питания платы. Не запускать исходный `run.ps1` как диагностику: он программирует пустой тестовый образ.

Для исходной платы чтение выполнялось так (из папки MRV308):

```powershell
$env:MRV308_READBACK_OUT='E:/Projects/Tests/ControlBoardRemake/MRV308/Investigation_2026-12-02/dumps/NEW_READ.hex'
& './SVF_OpenOCD_Test/bin/openocd.exe' -f './Investigation_2026-12-02/tools/fpga_readback_safe.cfg'
```

В `pico/` находятся исходники и два разных RAM-only инструмента. CMake принудительно устанавливает PICO_NO_FLASH=1. Все UF2-блоки поставленных образов проверены на диапазон SRAM RP2040. Сборка использует установленный Pico SDK 2.3.0, GNU Arm 15.2 и CMake 4.3.4; пример настройки:

```powershell
$env:PATH='C:/Users/globi/.pico-sdk/toolchain/15_2_Rel1/bin;'+$env:PATH
& 'C:/Users/globi/.pico-sdk/cmake/v4.3.4/bin/cmake.exe' -S '../pico' -B '../pico/build' -G Ninja '-DCMAKE_MAKE_PROGRAM=C:/Users/globi/.pico-sdk/ninja/v1.13.2/ninja.exe' '-DPICO_SDK_PATH=C:/Users/globi/.pico-sdk/sdk/2.3.0' '-DPython3_EXECUTABLE=E:/Thonny/python.exe' '-Dpicotool_DIR=C:/Users/globi/.pico-sdk/picotool/2.3.0/picotool' -DPICO_BOARD=pico
& 'C:/Users/globi/.pico-sdk/cmake/v4.3.4/bin/cmake.exe' --build '../pico/build'
```

## Пассивный наблюдатель

`mrv308_observer_v2.elf` — финальный работающий образ. Команды: `?` сведения, `s` состояние, `c RATE WORDS` захват всех GP0–9/GP28 по 32 бита, `b RATE WORDS` захват GP0–7 по 8 бит, `u RATE WORDS` такой же захват с ожиданием начала UART на GP4, `a` проба ADC GP28 с явной проверкой ERR. Передача команд завершается LF. Максимум 32768 DMA-слов; packed-режим даёт 131072 отсчёта.

Загрузка в RAM (после первой команды дать USB переопределиться около 2 секунд):

```powershell
& 'C:/Users/globi/.pico-sdk/picotool/2.3.0/picotool/picotool.exe' reboot -u -f
Start-Sleep -Seconds 2
& 'C:/Users/globi/.pico-sdk/picotool/2.3.0/picotool/picotool.exe' load -v -x '../pico/mrv308_observer_v2.elf'
```

`capture_v2.py` требует pyserial, на этом ПК использован `E:/Thonny/python.exe`. Пример пассивного захвата:

```powershell
& 'E:/Thonny/python.exe' '../pico/capture_v2.py' --out '../analysis/NEW_CAPTURE' --seconds 10 --packed --capture 125000000
```

UART: `--uart-trigger --capture 2000000`. Для сопоставления с имеющимся декодированием исходные GP должны быть подключены по `../RP2040_PINOUT_actual_2026-12-02.txt`. Наблюдатель не управляет линиями платы и не включает подтяжки. Счётчики медленного polling не измеряют частоту высокоскоростного SPI; для неё нужны PIO-данные. Номер COM определяется заново по USB serial EEEEEEEEEEEEEEEE.

## Чтение внешней Flash

Отдельный `mrv308_flash_reader.elf` использует GP1=SCK, GP3=MOSI, GP5=/CS, GP7=MISO. Он временно управляет GP1/3/5 и содержит только READ03, RDID9F, RDSR05. Использовать **только при физическом NRST MCU=0 и уже загруженном пустом/high-Z FPGA**, иначе возможны два ведущих на шине. В финальном состоянии этот инструмент не запущен.

`dump_spi_flash.py --out PATH` делает три чтения JEDEC, проверяет отсутствие BUSY, затем два полных чтения и SHA-256 сравнение. `--id-only` только идентифицирует. Между транзакциями выводы возвращаются во входной режим. Инструмент не пишет Flash и не снимает её защиту.

## Разбор файлов

- `analyze_flash.py`, `extract_packages.py`: разметка и извлечение из полной внешней Flash.
- `annotate_mcu.py`: аннотирование GNU Thumb-дизассемблирования при базе приложения 0x08000D00.
- `decode_spi.py`, `decode_uart.py`: разбор сохранённых пассивных захватов.
- `package_readback.py`: формирование сырого SRAM и кандидата SVF из двух совпавших чтений. При повторном запуске он заново помечает результат непроверенным; не перезаписывайте им подтверждённую историю проверки.
- `extract_sources.py`: извлечение PDF и карта соединений; требует pypdf (есть в bundled Python Codex).
- `stlink_readonly.py`: низкоуровневые чтения стандартного ST-Link V2, нужен 64-битный Python и поставленный с Pico OpenOCD libusb DLL. Опция reset-probe кратковременно управляет NRST и обязательно освобождает его в finally; на этом экземпляре успешное USB-подтверждение не всегда означало фактический сброс на плате.

Все разборы MCU относятся к найденному во внешней Flash приложению. Полный прямой дамп MCU/загрузчика/option bytes отсутствует.

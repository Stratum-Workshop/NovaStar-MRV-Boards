# SWD через Pico, проверенный вариант MRV308

GP10→U5.21/PA13/SWDIO; GP11→U5.22/PA14/SWCLK; общая GND. Прежний GP6→J6(4)/NRST используется только low/Hi-Z. ST-Link полностью отключён.

RAM-образ: `mrv308_swd_probe.elf` (копия также в `../pico/`). Исходник в `../pico/swd_probe.c`, сборка — цель mrv308_swd_probe в общем CMake-проекте `../pico/`, всегда PICO_NO_FLASH=1.

Загрузка без записи Flash Pico:

```powershell
& 'C:/Users/globi/.pico-sdk/picotool/2.3.0/picotool/picotool.exe' reboot -u -f
Start-Sleep -Seconds 2
& 'C:/Users/globi/.pico-sdk/picotool/2.3.0/picotool/picotool.exe' load -v -x './mrv308_swd_probe.elf'
```

USB serial RAM-образа EEEEEEEEEEEEEEEE. На этом ПК pyserial есть в E:/Thonny/python.exe. Команды заканчиваются LF:

- `?`: сведения.
- `s`: пассивное чтение GP10/11 с тремя вариантами слабых подтяжек; затем Hi-Z.
- `p 10 11 1000 1 0 1 0 1`: GP10 DIO, GP11 CLK, номинально 1000 кГц, JTAG→SWD E79E, без reset, turnaround1, стандартная фаза, SWDIO pull-up. Выдаёт три DPIDR с parity.
- `i`: питание debug/AP, чтение CTRL/STAT и AP ID. Команда выдаёт две JSON-строки.
- `m 08000000 256`: чтение 256 слов с 0x08000000.
- `x`: отпустить GP10/11/NRST во входной режим.

Probe-параметры: DIO CLK kHz method reset turnaround phase pull. method0=line reset, 1=E79E (проверены), 2=dormant и 3=старый EDB6 реализованы, но не потребовались. reset0=без, 1=удерживать во время чтения, 2=импульс перед выбором SWD, 3=выбрать SWD под reset и отпустить перед чтением. Удержание reset всегда завершается отпусканием.

`sweep_pico_swd.py --out NEW_DIR` ищет валидный ID и при доступности Flash делает два чтения 64 КиБ. Скрипт прекращает перебор после нахождения корректного ID; отдельный `pico_swd_details.py` содержит выполненные проверки обратной распиновки и регистровые снимки. `mcu_steady_state.py` снимает конфигурацию после обычного запуска без reset. `analyze_mcu_pico.py` проверяет совпадение дампов и приложения.

Запись адресного пространства MCU не реализована. Служебные записи есть только в регистрах SW-DP/AHB-AP для чтения. Flash, option bytes и SRAM MCU не изменяются; core не останавливался. После завершения скрипты посылают x. После отключения питания Pico снова запустится сохранённая SpectraPico из Flash; перед работой загружайте RAM-зонд вновь.

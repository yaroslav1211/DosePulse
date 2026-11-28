# Докази порівняння DosePulse

Власні парні продуктові вимірювання24.11.2026. У кожному каталозі збережено inputs.json, uart.raw, host.jsonl, результат колектора і доступний VCD-аналіз. Захвати стиснуто без зміни вмісту у [captures/lab4](../../captures/lab4); SHA-256 файлів — [artifact-manifest.json](artifact-manifest.json). Образи SD та повні первинні каталоги залишаються у власному Lab04/Work.

Фіксовані binaries у firmware/lab3 та firmware/rtos містять ELF/HEX/map і source manifest. ELF SHA-256:

- Lab3: `fad0f8a97d985e841f00f5a25209a22c61a51a3a7e6f38c0c88af6712044c7ad`.
- FreeRTOS: `2b18ce6e432f7648f1db265a25ac9dfaff96e1c6613c668841fe7fffc7e02ea7`.

S1-stock — штатні моделі,120000MCUms. S3-cap10M baseline —206024MCUms,32commit/32EVENT підSD. RTOS S3 і RTOS100 S3 — failed; у неповних захватах немає порівнянної повної серії. S2-frozen baseline —3601013MCUms,1BOOT/60commit/32CRC; RTOS —failed на1035ms,безcommit. `vcd-nominal.json` baseline відокремлює номінальне вікно від старту/export/Stop tail, містить перевірку sensitivity меж.

Каталоги faults/cases/uart-forced/cut-and-sweep/powercut/crc-recovery містять фактичні результати відмов, меж, навантаження та відновлення. Failed лишається failed. OS-* — окремі діагностичні ELF; вони підтверджують механізми ядра, а не всі FR продукту. Збережені валідні mutex/binary/stack-reference виміри15.11 використано як окремі діагностики, не як нові продуктові S2.

Внутрішній fine-clock baseline має корекції; точні інтервали беруться з VCD, тривалість — з MCU/HALms. RTOS runtime має крок1ms; нульова коротка метрика не означає нульової вартості. Частки kernel tick GPIO не охоплюють HAL, вхід/вихід винятку та ціну GPIO. Час host-приймання не є затримкою MCU.

Підготовка нового власного каталогу: `python3 tools/prepare_lab3_run.py <run> --port <port> --binary-dir docs/metrics/lab4/firmware/lab3 --expected-build-id d0179a874d50422c`; для RTOS обрати firmware/rtos, `--rtos --expected-build-id dp4-pollirq`. Запуск Wokwi і `tools/lab3_collect.py <run> <mode> --manual-stop`; після вимірювання виконати Stop і дочекатися VCD/SD writeback. Новий binary не успадковує попередні вимірювання автоматично.

# DosePulse

Водопʼянов Ярослав Сергійович, ІО-32. Ручний гравіметричний облік порцій: HX711, MPU6050, ADC, UART та журнал32 записів SD з CRC/read-back. Nucleo-C031C6; Ubuntu24.04, Docker, STM32 HAL, Wokwi.

ЛР5 переносить облік порцій на QP/C 8.1.6 поверх FreeRTOS 11.1.0. Об’єкт Weigh опитує датчики, Portion приймає команди й визначає результат порції, Archive володіє картою SD. У першій збірці цих трьох автоматів для STM32C031C6 лінкер розмістив 30 680 Б Flash і 10 784 Б RAM. Виміряний час реакції попередніх версій наведено окремо нижче.

```sh
git submodule update --init
make test
make build
```

[Звіт ЛР5 (PDF)](<docs/reports/ІО-32_Ярослав_Водопʼянов_Лабораторна_робота_5.pdf>) · [Протокол S1](docs/metrics/lab5/guard-v1-s1/s1.result.json) · [Звірка вимірювання](docs/metrics/lab5/guard-v1-s1/short-s1-audit.json).

У короткому S1 прошивка з відкладеним тіком підтвердила 30 000 мс MCU у спокої після готовності журналу. У цьому вікні команду `accept` не подавали. Повний штатний S1, штатний запис, S3 та годинний S2 для цього образу лишаються відкритими.

Для демонстрації виконайте `make demo-media`. `wokwi.toml` відкриває збережені ELF/HEX з `docs/firmware/lab5`, використовує окремий образ `media/demo-sd.img` і записує нову трасу в `media/lab5-demo.vcd`.

ЛР4: дослідна реалізація FreeRTOS-KernelV11.1.0 GCC/ARM_CM0. [Задачі та взаємодія](docs/rtos-design.md), [PRD](docs/PRD.md), [попередні обмеження](docs/limitations.md). Команди збережено: tare,portion,accept,reject,status,export; додано tasks/TASKS.

Версія ЛР4 збирається та проходить host-тести. Обидва штатні S1 пройшли 120000 мс MCU. Baseline S2 підтвердив 3601013 безперервних мс MCU, один BOOT, 60 commit і останні 32 CRC. RTOS S2 завершився failed на HEART 1035 мс без commit; S3 RTOS також не завершив продуктовий сценарій. У S3 вибори ядра й tick продовжувалися після втрати прогресу IMU/control; причина не встановлена. Усі дев'ять FR RTOS лишаються failed у повній інтеграційній перевірці; це не спростовує окремих успішних S1/host/OS-дослідів.

[Порівняння й гіпотези](docs/comparison.md), [результати ЛР4](docs/lab4-report.md), [метрики та первинні журнали](docs/metrics/lab4/README.md). У baseline негативні FR-01, FR-04 та FR-07 збережені.
```sh
make test
make build DP_QP=0 BUILD_DIR=build-pollirq DP_BUILD_ID=dp4-pollirq
make build DP_RTOS=0 BUILD_DIR=build-lab3 DP_BUILD_ID=d0179a874d50422c
```

Остання команда збирає збережений власний super-loop з окремим початковим linker script. Його Flash binary побітово збігається з вихідною базовою версією. Для повторення вимірювань ЛР4 використовують конфігурацію відповідного досліду та його початковий образ SD.

[Піни](docs/pinout.md), [архітектура сенсорів](docs/architecture.md), [походження заготовки](docs/starter-template.md), [версії залежностей](docs/vendor-versions.json).

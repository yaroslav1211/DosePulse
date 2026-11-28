# DosePulse

Водопʼянов Ярослав Сергійович, ІО-32. Ручний гравіметричний облік порцій: HX711, MPU6050, ADC, UART та журнал32 записів SD з CRC/read-back. Nucleo-C031C6; Ubuntu24.04, Docker, STM32 HAL, Wokwi.

ЛР4: дослідна реалізація FreeRTOS-KernelV11.1.0 GCC/ARM_CM0. [Задачі та взаємодія](docs/rtos-design.md), [PRD](docs/PRD.md), [попередні обмеження](docs/limitations.md). Команди збережено: tare,portion,accept,reject,status,export; додано tasks/TASKS.

Поточний кандидат збирається та проходить host-тести. Обидва штатні S1 пройшли 120000 мс MCU. Baseline S2 підтвердив 3601013 безперервних мс MCU, один BOOT, 60 commit і останні 32 CRC. RTOS S2 завершився failed на HEART 1035 мс без commit; S3 RTOS також не завершив продуктовий сценарій. У S3 вибори ядра й tick продовжувалися після втрати прогресу IMU/control; причина не встановлена. Усі дев'ять FR RTOS лишаються failed у повній інтеграційній перевірці; це не спростовує окремих успішних S1/host/OS-дослідів.

[Порівняння й гіпотези](docs/comparison.md), [результати ЛР4](docs/lab4-report.md), [метрики та первинні журнали](docs/metrics/lab4/README.md). У baseline негативні FR-01, FR-04 та FR-07 збережені.
```sh
make test
make build BUILD_DIR=build-pollirq DP_BUILD_ID=dp4-pollirq
make build DP_RTOS=0 BUILD_DIR=build-lab3 DP_BUILD_ID=d0179a874d50422c
```

Остання команда збирає збережений власний super-loop з окремим початковим linker script. Його Flash binary побітово збігається з вихідною базовою версією. Звичайний wokwi.toml запускає build-pollirq; вимірювання потребують окремого stand та writable image/VCD, які не перезаписують збережені дані.

[Піни](docs/pinout.md), [архітектура сенсорів](docs/architecture.md), [походження заготовки](docs/starter-template.md), [версії залежностей](docs/vendor-versions.json).

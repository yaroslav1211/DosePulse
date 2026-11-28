# DosePulse: ЛР3

ELF SHA-256: \`fad0f8a97d985e841f00f5a25209a22c61a51a3a7e6f38c0c88af6712044c7ad\`; джерела: \`d0179a874d50422c\`.

Стенд: Nucleo-C031C6, Ubuntu 24.04, Docker, STM32 HAL, Wokwi.

| FR | Статус | Доказ |
|---|---|---|
| FR-01 | failed | Пропущені HX в S3: 15. |
| FR-02 | verified | Host: розмах рівно 10 г; cases: відмова під час руху. |
| FR-03 | verified | Cases: 100/500/1000 г; зафіксовано 500 г. |
| FR-04 | failed | S3: 823 пропусків IMU; реакції понад 100 мс: 15. |
| FR-05 | verified | Host: 489/490/510/511 г; cases: найближчі коди HX. |
| FR-06 | verified | Cases: після холодного відновлення seq=6, стан WAIT_UNLOAD. |
| FR-07 | failed | S3 UART-фрагмент S3: status max 1015,22 мс, export max 1039,74 мс. |
| FR-08 | verified | S3 commit max 277,04 мс; CRC та останні записи з образу SD. |
| FR-09 | verified | S1: imu 23 мс, adc 30 мс, hx 160 мс; повтор із затримкою: adc 15 мс, hx 771 мс, imu 878 мс. |

S2: 3 601 007 мс за годинником MCU, один запуск і 60 підтверджених порцій. CRC останніх 32 записів збігаються з образом SD. [Результат S2](metrics/lab3/S2/S2.result.json).

Вимірювання: [сценарії та сирі результати](metrics/lab3), [VCD](captures/lab3).
Відтворення та гіпотези: [базова лінія ЛР4](baseline-lab4.md).
Причини виміряних меж: [реєстр](limitations.md).

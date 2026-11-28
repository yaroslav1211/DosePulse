# DosePulse: порівняння super loop і FreeRTOS

Водопʼянов Ярослав Сергійович, ІО-32. Парні продуктові досліди 24.11.2026: Nucleo-C031C6, 48 MHz, UART1152008N1, Wokwi4.1.0. Збережено однакові схему, початкові SD, входи та версію колектора. Точні інтервали — за native VCD; тривалість і неперервність — за MCU/HALms. Host elapsed не замінює MCU-час.

| Метрика | Super loop | FreeRTOS | Висновок |
|---|---:|---:|---|
| S1, безперервні MCUms |120000|120000|Обидва пройшли штатний S1|
| S1, max абсолютний джитер IMU |2.37085ms|0.006575ms|Менший у RTOS; лише штатний S1|
| S3, нові commit |32|0|RTOS повний сценарій не завершив|
| S3, рух min/avg/max |85.440/98.718/113.216ms|Серія не розпочалася|Baseline15/32 понад100ms; RTOS max не вигадано|
| S3, status |2144/2144,max1015.432ms|6/161,155у хвості|Ліміт150ms не підтверджений|
| S3, commit LF–ACK |32,max302.894ms|0нових|Ліміт1000ms виконав baseline|
| S2, безперервні MCUms |3601013|Годинний інтервал відсутній|Baseline1BOOT/60commit/32CRC; RTOSfailed наHEART1035ms|
| Flash |24664B|32128B|+7464B,+30.26%|
| RAM із резервами |8864B|11944B|+3080B,+34.75%|
| Вільна RAM |3424B|344B|Не виконано гіпотезу≥768B|
| Прикладні рядки коду |885|961|+76,+8.59%; однаковий спосіб підрахунку|

Повний RTOS S3 втратив продуктовий прогрес: останній HEART14035ms, останній старт IMU14.474271s, тиша до кінця захвату72.342541s. Вибори ядра та tick тривали; це не повна зупинка ядра. Причина не встановлена, висновок не поширюється на всі RTOS-архітектури. Неповні захвати не є повним порівнянням S3 середніх/максимумів.

| FR | Super loop | FreeRTOS у повному продуктовому режимі |
|---|---|---|
|01|failed: HX periodmax168.420ms,8пропусків|failed: повний сенсорний сценарій не завершено|
|02|verified: stable/invalid tests,tare32/32max33.277ms|failed: повна інтеграційна серія не завершена|
|03|verified: ADC100/500/1000g,ціль latch|failed: інтеграційна перевірка не завершена; host-логіка окремо пройшла|
|04|failed:113.216ms,15/32понад100ms|failed: тиша IMU>72s,немає32подій|
|05|verified:host489/490/510/511g,найближчі модельні маси|failed: boundary не завершено|
|06|verified:duplicate,unload,reset WAIT_UNLOAD|failed: комбінація не завершена|
|07|failed:status>150ms; deliberateoverrun|failed: запити без відповіді уS3; окремий startupburst пройшов|
|08|verified:CRC/readback/wrap/CUT/corrupt recovery|failed: powercut/recovery не завершено,0новихS3commit|
|09|verified:delayedstartup15/771/878ms,30faultpairs|failed: повний набір recovery не завершено|

Гіпотези: H1 (рух≤100ms,0/32) не підтверджена через відсутню RTOS-серію; H2 (period≤40ms,≤10misses) спростована хвостом IMU≥3616невиконаних releases; H3 (commit≤310ms) не підтверджена — RTOS не дійшов до commit; H4 (status≤150ms уS3) спростована; H5 підтверджена лише для першої валідності сенсорів, journalready погіршився6363→13458ms; H6 (вільнаRAM≥768B) спростована344B.

Окремі OS-експерименти: mutex/binary30+30 дали40/120ms; stack256words залишив111,stack96checking2 викликав hook,checking0free0; starvation30×100ms давlow/idle0; queue100→sent4/lost96/received4 таtimeout20ticks; heap64 викликавmalloc_failed. Повні S3tick1000/100 failed. Notification30task+30ISR:65us інструментованого API-to-task шляху, не чистий PendSV.

Baseline busy та RTOS1-idle мають різні визначення; прямого CPU speedup із цих відсотків не встановлено. Runtime1ms та послідовні snapshots є діагностичними оцінками, а не чистими циклами задач. Повні min/avg/max/count і обмеження містяться у JSON результатах.

[Метрики, входи та raw](metrics/lab4/README.md), [захвати](captures/lab4), [архітектура RTOS](rtos-design.md), [звіт](lab4-report.md).

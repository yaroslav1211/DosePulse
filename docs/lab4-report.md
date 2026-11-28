# DosePulse: результати ЛР4

Водопʼянов Ярослав Сергійович, ІО-32. Повний звіт: [PDF](reports/ІО-32_Ярослав_Водопʼянов_Лабораторна_робота_4.pdf).

Реалізовано FreeRTOS-KernelV11.1.0 GCC/ARM_CM0 зі статичними sensor/control/storage/IDLE, пріоритетами3/2/1/0, UARTmutex та короткими критичними секціями. Власні прикладні модулі й протокол журналу збережені. Host/ARM-перевірки пройшли, штатні S1 обох версій виконали120000MCUms.

Baseline пройшов S3 із32commit/32фізичними подіями та S2 із3601013безперервнимиMCUms,60commit,1BOOT і32CRC. Відновлення після переривання CMD24 та пошкодження CRC перевірено. FR-01,FR-04,FR-07 залишилися негативними: період HX порушується, рухmax113.216ms, statusmax1015.432ms.

RTOS S3 та S2 не завершили продуктовий сценарій. У S3 IMU/control перестали прогресувати, хоча вибори ядра й tick тривали; у S2 останній HEART1035ms,0commit. Причину не встановлено. Усі дев'ять RTOS FR мають failed повної інтеграційної перевірки; позитивні host/S1/OS-префікси наведені окремо. Це не підтвердження неможливості інших RTOS-архітектур і не зміна критеріїв приймання.

Порівняння, усі шість гіпотез та OS-експерименти: [comparison.md](comparison.md). Вартість переходу: Flash+7464B, RAM+3080B, вільнаRAM344B; джитер штатного S1 зменшився, але повний продуктовий контракт не підтверджений.

Технічні джерела: [STM32C031 DS13867](https://www.st.com/resource/en/datasheet/stm32c031c6.pdf), [FreeRTOS-KernelV11.1.0](https://github.com/FreeRTOS/FreeRTOS-Kernel/tree/V11.1.0), [FreeRTOSConfig.h](https://www.freertos.org/Documentation/02-Kernel/03-Supported-devices/02-Customization), [Wokwi project configuration](https://docs.wokwi.com/vscode/project-config). Методика і рівні вимірювань наведені у PDF та [метриках](metrics/lab4/README.md).

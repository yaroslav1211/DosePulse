# DosePulse: організація FreeRTOS

FreeRTOS-Kernel V11.1.0, official portable/GCC/ARM_CM0, MPU вимкнено; Nucleo-C031C6, Cortex-M0+,48MHz. Джерело та hash releasearchive у firmware/Middlewares/FreeRTOS/VERSION.txt. MIT license збережена. Власні App/Devices модулі з ЛР3 повторно використані.

|Задача|Пріоритет|СтекB|Запуск/призначення|
|---|---:|---:|---|
|sensor|3|896|DT polling +1tick sleep; абсолютні releases IMU20ms/HX100ms/ADC100ms|
|control|2|1408|UART RXring +1tick sleep; парсер,автомат,export,heartbeat|
|storage|1|1024|1tick між перевірками;scan64,write/read-back|
|IDLE|0|256|стандартне ядро|

Дедлайн IMU100ms визначає найвищий прикладний пріоритет. Команди150ms мають пріоритет над фоновим записом1000ms. SPI та I2C мають окремі виводи, тому немає спільного busmutex між ними. М'ютекс UART серіалізує рядки та має успадкування пріоритету. Короткі atomicпублікації quality/portion/journal захищені критичними секціями, протокольний I/O лишається витіснюваним. У Cortex-M0+ порт маскує переривання через PRIMASK; приклади BASEPRI/M4F не застосовуються.

HAL SysTick1kHz не змінюється. Дільник викликає kernel tick при1000/100Hz;portsetup знову налаштовує1msHALtimer. Внутрішній clock_us квантується до1ms;VCD незалежно вимірює фізичні інтервали. PB1 змінюється на contextswitch,PB2 позначає обробку kernel tick. TASKS/tasks додає runtime1ms,запас кожного стека і діагностику heap. Під час штатної роботи задачі не створюються і не видаляються. heap_4 має256B окремого резерву.

Ізольовані діагностики dp_os_diag.c не є продуктовими вимірами. DP_DIAG1/2 —30 inversionзmutex/binary;3/4/5 —stackreference/check/on/off;6 —30starvation;7 —queue100/4таtimeout;8 —actualdynamicobjectheapfailure;9 —30tasknotifyта30UARTISRnotify. Вплив tick вимірюється повним продуктовим S3 для1000/100Hz.

Формальне порівняння 24.11.2026: штатний S1 120000 мс MCU пройдено. Повний керований S3 не завершено: останній HEART 14035 мс, останній старт IMU 14,474271 с, далі тиша IMU понад 72 с. PB1 містить 147361 зміну вибору ядра у вимірюваному захваті; tick триває. Це не повна зупинка ядра. S2 завершився failed на HEART 1035 мс без commit. Причину втрати продуктового прогресу не встановлено; висновок обмежений оціненою прошивкою, схемою та сценаріями.

Усі шість OS-сценаріїв запускалися; п'ять ізольованих механізмів дали очікувані результати. Повні S3 для tick1000/100 не завершилися, тому відповідний продуктовий експеримент failed. Окремі 30 task-notify та 30 ISR-notify дали VCD65us для інструментованих шляхів. Це не чиста вартість PendSV і не доказ виконання всіх FR.

Звичайний wokwi.toml указує ELF dp4-pollirq. Виміряні ідентичності та сирі дані наведено у [порівнянні](comparison.md) і [метриках](metrics/lab4/README.md).

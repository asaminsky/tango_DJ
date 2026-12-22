Fade Out and Delay 1.0.2 — Windows
==================================

Требования:
  * Windows 10 или 11, 64-битная версия
  * Audacious 4.6.2, 64-битная версия (UCRT64/Qt6)

Установка:
  1. Закройте Audacious.
  2. Откройте каталог плагинов Audacious:
     C:\Program Files\Audacious\lib\audacious\Effect\
     Если Audacious установлен в другое место, используйте
     <папка Audacious>\lib\audacious\Effect\.
     Для PortableApps это, например:
     ...\AudaciousPortable\App\Audacious\lib\audacious\Effect\
  3. Скопируйте туда файл fadeout_delay.dll. Для записи в Program Files
     могут потребоваться права администратора.
  4. Запустите Audacious.
  5. Откройте Settings -> Plugins -> Effect (Настройки -> Плагины ->
     Эффекты) и включите Fade Out and Delay.
  6. Откройте настройки плагина. Доступны:
       - Fade-out duration — длительность затухания;
       - Delay before next track — пауза перед следующим треком;
       - Fade out when playback is stopped — затухание при остановке.

Поведение:
  * При ручном переключении трека выполняется затухание и пауза.
  * При нажатии «Стоп» выполняется только затухание; пауза перед следующим
    треком не добавляется. Галочка включена по умолчанию.
  * Автоматические переходы в конце трека не изменяются.

Совместимость:
  * DLL собрана для Audacious 4.6.2 x64 (API 49). Она не подходит для
    Audacious 4.3.1 и 32-битных сборок.
  * Нужные DLL (libaudcore-6.dll, libstdc++-6.dll и другие) уже входят в
    состав Audacious; отдельно устанавливать их не нужно.

Исходный код: каталог audacious-fadeout-delay репозитория.
Лицензия: BSD-2-Clause, см. файл LICENSE.

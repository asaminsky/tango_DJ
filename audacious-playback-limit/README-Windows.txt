Playback Time Limit 1.0.0 — Windows
====================================

Требования:
  * Windows 10 или 11, 64-битная версия
  * Audacious 4.6.2, 64-битная версия (UCRT64/Qt6)

Установка:
  1. Закройте Audacious.
  2. Откройте каталог общих плагинов Audacious:
     C:\Program Files\Audacious\lib\audacious\General\
     Если Audacious установлен в другое место, используйте
     <папка Audacious>\lib\audacious\General\.
     Для PortableApps это, например:
     ...\AudaciousPortable\App\Audacious\lib\audacious\General\
  3. Скопируйте туда файл playback_limit.dll. Для записи в Program Files
     могут потребоваться права администратора.
  4. Запустите Audacious.
  5. Плагин Playback Time Limit должен появиться в Settings -> Plugins ->
     General (Настройки -> Плагины -> Общие). При необходимости включите его.

Использование:
  1. Выделите треки в плейлисте.
  2. Нажмите правую кнопку мыши и выберите Services -> Playback limit: 30 s
     (или другой вариант длительности).
  3. Сокращённая длительность должна отображаться в колонке Length
     курсивом со звёздочкой, например 0:30 *.
  4. Снять лимит: Services -> Reset playback limit.
  5. Значения 30/45/60 секунд, режим остановки и очистка всех лимитов
     находятся в настройках плагина.

Совместимость:
  * DLL собрана для Audacious 4.6.2 x64 (API 49). Она не подходит для
    Audacious 4.3.1 и 32-битных сборок.
  * Поддерживаются колонки плейлиста Audacious 4.6.x (21 колонка).
  * Нужные DLL (libaudcore-6.dll, GLib, Qt6 и другие) уже входят в состав
    Audacious; отдельно устанавливать их не нужно.

Исходный код: каталог audacious-playback-limit репозитория.
Лицензия: BSD-2-Clause, см. файл LICENSE.

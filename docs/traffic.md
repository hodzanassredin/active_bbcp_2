# Машины, автобусы и пешеходы на дорогах Калуги

**3D-город Калуги с машинами-акторами, автобусами и пешеходами запускается тремя командами из корня репозитория на Linux amd64, ядро active.**

- Нужны системные библиотеки `libSDL2-2.0.so.0` и `libGL.so.1` (amd64). Ставятся пакетом:
  Debian/Ubuntu — `sudo apt install libsdl2-2.0-0 libgl1`; Fedora — `sudo dnf install SDL2 mesa-libGL`;
  Arch — `sudo pacman -S sdl2 mesa`. Проверка: `ldconfig -p | grep -E 'libSDL2-2.0.so.0|libGL.so.1'`.
- Данные карты, зданий, рельефа, покрова, автобусных маршрутов (`kaluga.bus`) и троп (`kaluga.ped`) уже лежат в `Obx/Rsrc/Traffic/`, скачивать ничего не нужно.
- Решения — ADR 0071 (трафик), 0075 (две модели движения), 0076 (жители), 0078 (автобусы и пешеходы), 0074 (солнце). Замеры — `measurements.md` §43.

## Запуск

```sh
tools/build64.sh --active
tools/go64.sh --active Gl3dSdl Gl3dGl Gl3dGlRaw Gl3dGlx Gl3dGlf Gl3dMem Gl3dShader Gl3dWin Gl3dCity0 ObxSun ObxTrafficMap ObxTrafficBus ObxTraffic ObxTrafficPed
tools/go64.sh --active ObxTrafficBld ObxTrafficDem ObxTrafficLc Gl3dSky Gl3dAudioSynth Gl3dAudio Gl3dTraffic Gl3dTrafficGui
echo 'Gl3dTraffic.Run' | DISPLAY=:0 tools/run64.sh --active
```

`go64.sh` разбит на два вызова: одним вызовом сборка молча обрывается на `ObxTrafficBld` (не разобрано).

С жителями города (поездки дом–работа–дом, 325 тыс. жителей) — в окне BlackBox, из `.work/BB64LIN-active`:

```sh
blackbox --BB_RUN=Gl3dTrafficGui.Residents --CARS=80000 --HALF=0   # HALF — полуширина куска карты, м; 0 — весь город
```

Шаг мира на рабочих нитях (ADR 0138, с жителями — 0148): `--THREADS=8` — кадр не ждёт шага, до 200 тыс. машин (`--CARS=200000`).
С жителями граница минуты и часа идёт последовательно на паузе нитей; на кадре границы часа шаг ждёт итога часа (около 0,6 с на весь город).
Консольная версия: `echo 'Gl3dTraffic.RunWith(50000, 8)' | DISPLAY=:0 tools/run64.sh --active` — машин и нитей; `Gl3dTraffic.Run` берёт
те же `--CARS` и `--THREADS`, что окно, из командной строки `blackbox-console` и пишет в Log «рабочих нитей N» (ADR 0170).
Остановить консоль по сроку можно и `timeout` (SIGTERM): окно закрывается, как по F10, CLOSE модулей, код 143, без отчёта трапа (ADR 0190).
Больше жителей: `--POP=200` — вместимость зданий 200 % (около 650 тыс. жителей во всём городе).

Автобусы по маршрутам OpenStreetMap включены в `Gl3dTraffic.Run` и в `Residents`; `--BUSES=0` выключает их (и пеших жителей). Пешеходы и выбор вида поездки
(пешком, автобус, машина) работают только с жителями. Доли видов поездки — веса среди доступных вариантов: `--WALK=600 --BUS=300 --CAR=500`, предел пешей
поездки `--WALKMAX=1200` м.

Плоский вид в окне BlackBox: `tools/go64.sh --active ActorV LinPace LinInit ObxTrafficMap ObxTraffic ObxTrafficView`,
затем команда `ObxTrafficView.Start`.

## Клавиши

| Клавиша | Что делает |
|---|---|
| WASD, Space, LShift | вперёд/вбок, вверх/вниз; Q — вчетверо быстрее |
| правая кнопка мыши + мышь | поворот камеры; колесо — приближение |
| `+` / `-`, `1`–`4`, `P` | ход времени ×1 (реальное) / ×10 / ×60 / ×600, пауза |
| M | вторая модель движения вдали вкл/выкл |
| H | подсветка дорог по скорости |
| V | высота 1:1 или ×3 |
| T | час вперёд (без жителей) |
| N | звук вкл/выкл |
| F1 | подсказка |
| F11 | полный экран |
| Esc / F10 | отпустить мышь / выход |

Клавиши работают на любой раскладке. Скорость выше ×15 достигается только на малом числе машин: на экране рядом с выбранной
скоростью показана фактическая.

## Автобусы и пешеходы

- **Автобусы.** 81 маршрут OpenStreetMap (`route=bus`: одно направление — один маршрут), ~1100 мест остановок; интервал 10, 15 или 20 минут по хешу номера (в карте
  интервалов нет), 06:00–23:00, парк маршрута — оборот делённый на интервал плюс один, до 16, всего ~450 автобусов. Автобус — актор той же модели, что машина:
  IDM у камеры, мезо вдали (ADR 0075), 12 м, вместимость 80. На остановке выходящие выходят, пауза 20 с и 1,5 с на выходящего, при выезде садятся ждущие по очереди
  (не влезли — ждут следующего); на конечной обратный проезд до первой остановки без остановок и пауза 2 мин.
  Остановка занимает перекрёсток (отдельного кармана у дороги нет).
- **Пешеходы.** Граф — улицы между перекрёстками (тротуар вдоль каждой) и тропы OpenStreetMap (footway, path, pedestrian, steps), связанные с перекрёстком до 40 м;
  1,34 м/с с личным коэффициентом 0,85–1,15, ступени 0,6 от неё. На перекрёстке со светофором пешеход, пришедший по улице, ждёт зелёного той группы, вдоль которой идёт.
- **Выбор вида поездки.** Пешком — цель ближе 1200 м; автобусом — есть маршрут с остановками в 600 м от обоих концов и он быстрее машины (машина: 420 с на
  «дойти и припарковаться» + прямая ×1,3 при 8 м/с); машиной — всегда. Бросок по весам среди доступных. Жители, не нашедшие пеший путь, едут машиной.
- **HUD.** «В АВТОБУСАХ», «ПЕШКОМ», «В МАШИНАХ», «АВТОБУСОВ … ЖДУТ …» (ждут на остановках); в сцене — автобусы цвета маршрута, столбы остановок (ближе 700 м), пешеходы (ближе 350 м).

## Проверки

```sh
tools/test-traffic3d.sh        # 3D без экрана: кадры/с, шаги мира, наезды, ход времени
tools/test-traffic-input.sh    # клавиатура и мышь (Xephyr, раскладки ru и us)
tools/test-traffic-pace.sh     # ход времени x1 и x10
tools/test-traffic3d.sh FastTransit   # окно с жителями, автобусами и пешеходами
tools/unit.sh Obx_devTraffic --marks proc --compile "ActorV ObxTrafficMap ObxTrafficBld ObxTrafficDem ObxTrafficLc ObxTrafficBus ObxTraffic"
tools/unit.sh Obx_devTrafficTransit --marks proc --compile "ActorV ActorVGrain ActorVRemind ActorVWindow ObxCityMap ObxCity ObxTrafficMap ObxTrafficBld ObxTrafficDem ObxTrafficLc ObxTrafficBus ObxTraffic ObxTrafficPed ObxTrafficCity"
tools/unit.sh Gl3d_devAudio --compile "Gl3dAudioSynth"
```

Кадры без экрана — `echo 'Gl3dTraffic.Snap' | SDL_VIDEODRIVER=offscreen tools/run64.sh --active` (в `.work/BB64LIN-active/Gl3d/`).

## Подробно (для разработчика)

| Модуль | Что делает |
|---|---|
| `ObxTrafficMap` | граф дорог из `.tmap`, A* (`Route`), таблица загрузки по 15-минутным окнам (`SaveProfile`/`LoadProfile`, `useProfile`) |
| `ObxTraffic` | машины, автобусы, светофоры, часы — акторы `ActorV`; IDM у камеры, очереди вдали (`SetMeso`); остановки, посадка; хеш мира |
| `ObxTrafficCity` | жители → поездки (вид поездки: пешком, автобус, машина), пассивные в хранилище |
| `ObxTrafficBus` | маршруты и остановки из `.bus`, привязка к перекрёсткам, парк, оценка поездки автобусом (`Ride`) |
| `ObxTrafficPed` | пешеходный граф (улицы + тропы из `.ped`), A*, шаг пешеходов, светофоры |
| `ObxTrafficBld`, `ObxTrafficDem`, `ObxTrafficLc` | здания, рельеф, покров земли |
| `ObxSun` | солнце, восход, закат, часовой пояс (NOAA) |
| `Gl3dTraffic`, `Gl3dTrafficGui` | 3D-вид и запуск в окне BlackBox |
| `Gl3dSky` | небо: градиент, солнце, луна с фазой, звёзды, облака (`SetCover`) |
| `Gl3dAudio`, `Gl3dAudioSynth` | звук без файлов через очередь SDL2; без звуковой карты — молча |

Пересобрать данные из OpenStreetMap и Copernicus: `python3 -I tools/traffic-osm-fetch.py [--buildings] [--from-cache]`,
`tools/traffic-lc-fetch.py`, `tools/traffic-dem-fetch.py`, автобусы и тропы — `python3 -I tools/traffic-bus-fetch.py [--footways] [--from-cache]` (кэш `.work/traffic-osm/`).
Порча для проверки тестов — `TRAFFIC_MUT`: 0 — машина не тормозит, 1 — въезд без места, 2 — красный не виден.

## Окно в процессе BlackBox: GL-контекст и граница часа жителей

**GL-контекст.** GTK4 в GUI-процессе BlackBox держит свой GL-контекст, и GLX-контекст SDL не становился текущим («SDL: Could not make GL
context current: BadAccess», «нет окна SDL/OpenGL»), обходом было `GSK_RENDERER=cairo` (и вдвое меньше кадров: 28 против 60 в Xephyr).
Теперь `Gl3dWin.Open` перед `SDL_Init` ставит подсказку `SDL_VIDEO_X11_FORCE_EGL=1`: контекст SDL идёт через EGL, переменная окружения не нужна;
`SDL_VIDEO_X11_FORCE_EGL=0` в окружении отключает.

На экране с масштабом (Wayland, X11 с `GDK_SCALE=2`) окно 3D по умолчанию рисуется в логическом размере и растягивается композитором. Параметр `--HIDPI=1` (`Gl3dTrafficGui`, по умолчанию выключен) ставит `SDL_WINDOW_ALLOW_HIGHDPI`: поверхность GL получает физические пиксели (`SDL_GL_GetDrawableSize`, `glViewport` по ней), надписи HUD, подсказка F1 и счётчики растут по коэффициенту `Gl3dWin.scale`. Кадров на программном GL при этом вчетверо меньше. Проверка: `WITH_3D=1 tools/test-wayland.sh` (запись 0084). Проверка: `tools/test-traffic-gui-x11.sh` (Xephyr, `GDK_BACKEND=x11`).

**Граница часа с жителями.** В обработчике кадра `ActorV.Run` вызывать нельзя (TRAP 22), поэтому в окне границу часа ведёт дирижёр города письмами:
`ObxCity.FinishHour` (итог часа) и `StartHour` (рассылка часа, `Fire`, поездки) вместо блокирующих `EndHour` и `BeginHour`; дирижёр встаёт в середине
часа (`Busy` = FALSE). `ObxTrafficCity.Advance` возвращает FALSE, пока дирижёр занят, и часы мира стоят; прибытия без разбора писем (`Done`
доставляет исполнитель). Окно стартует в 7:00 (`--START`, час; 0 — с полуночи): города до этого часа доводятся блокирующе до первого кадра (`ObxTrafficCity.Prepare`),
на весь город это десятки секунд. Тест окна с жителями — `tools/test-traffic3d.sh FastResidents` (`CARS=1500 HALF=400`): старт 07:59:58, граница 8:00 и утренние
поездки за 8 с; до этого `FastResidents` ни в одном сценарии не запускался, поэтому ловушку граница часа не показала.
На нитях (`--THREADS`) граница часа идёт кусками между кадрами (ADR 0178): нити на паузе, `ObxTrafficCity.AdvancePar` за вызов делает
не больше 4 мс работы (`ObxCity.EndHourMore` — выгрузка простоявших, `BeginHourMore` — напоминания и письма жителей), шаг мира стоит, кадр
рисует; весь город при `POP=200` — наибольший кадр 45–58 мс вместо 1,3 с. Без нитей граница часа — прежняя (дирижёр, `Fire` целиком, около 1,3 с).

**Нет GL-контекста на дисплее (разбор 03.12.2026).** Симптом «SDL: Could not create GL context: BadValue» и «Failed to realize renderer of type
GskGLRenderer ... Unable to create a GL context» на :0 — не код окна: в 00:16 обновился пакет NVIDIA (userspace 580.196.07), а загруженный модуль ядра остался
580.178.04 (`nvidia-smi`: «Driver/library version mismatch»), и GL драйвера не создаёт ни одного контекста (даже `glxinfo -B`). Gl3dWin.Open между
9f301e1e и 777e4e83 изменился только подсказкой EGL, атрибуты контекста те же. Починка — перезагрузка (или перезагрузка модулей nvidia). Пока этого нет,
`tools/traffic-gui.sh [Residents|Run] [--CARS=..] [--HALF=..]` проверяет `glxinfo -B` и при отказе ставит `__EGL_VENDOR_LIBRARY_FILENAMES` на программный
Mesa (50_mesa.json): окно открывается (57 кадр/с на 300 машинах, на 80 тысячах будет медленнее). `TRAFFIC_GL=mesa|native` задаёт путь явно. Ошибки SDL при
открытии окна теперь идут и в stdout процесса (не только в Log BlackBox).

## Шаги мира на нитях (ADR 0079)

Плоское окно `ObxTrafficView` считает мир на N рабочих нитях `ActorV` при параметре `--THREADS n` (0 — последовательно, по
умолчанию); окно опрашивает главный цикл (`ActorV.Poll`). Планы маршрутов считаются на нитях по умолчанию (`ObxTraffic.SetParPlans`,
`--PLANS 0` выключает): хеш мира не зависит от числа нитей и на тестовых мирах равен золотому последовательному (305117747), но
в общем случае может отличаться. Проверка живым окном: `THREADS=4 [PLANS=0] tools/test-traffic-gui.sh`. 3D-окно — тоже на нитях
(`--THREADS`, ADR 0138 и 0148).

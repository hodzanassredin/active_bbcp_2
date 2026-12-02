# Машины-акторы на дорогах Калуги

Демо поток машин на графе дорог OpenStreetMap: каждая машина — актор `ActorV`, светофоры — акторы с фазами, следование за
лидером — IDM, маршруты — A* по текущим временам проезда участков. Решение и отвергнутое — [ADR 0071](adr/0071-traffic-actors-on-road-graph.md),
замеры — [measurements.md](measurements.md), раздел 43. Только Linux amd64 (3D — ещё `libSDL2-2.0.so.0`, `libGL.so.1`).

## 1. Запуск

Нужен собранный мир (`tools/build64.sh`). Данные — `Obx/Rsrc/Traffic/kaluga.tmap` (в репозитории); заново выгрузить —
`python3 -I tools/traffic-osm-fetch.py` (Overpass, плитками, кэш `.work/traffic-osm/`; `--from-cache` собирает файл без сети).

```sh
tools/go64.sh ActorV LinPace LinInit ObxTrafficMap ObxTraffic ObxTrafficView   # плоский вид в окне BlackBox (запуск — ниже)
tools/go64.sh Gl3dSdl Gl3dGl Gl3dGlRaw Gl3dGlx Gl3dGlf Gl3dMem Gl3dWin Gl3dCity0 Gl3dTraffic Gl3dTrafficGui
echo 'Gl3dTraffic.Run' | DISPLAY=:0 tools/run64.sh                      # 3D-окно, управление — раздел 2
echo 'Gl3dTraffic.Snap' | SDL_VIDEODRIVER=offscreen tools/run64.sh      # кадры .work/BB64LIN/Gl3d/traffic-{high,low}.ppm
echo 'Gl3dTraffic.Bench' | SDL_VIDEODRIVER=offscreen tools/run64.sh     # мс на кадр
tools/test-traffic-gui.sh      # окно BlackBox на gtk4-broadwayd: кадры/с и шаги мира
tools/test-traffic-input.sh    # ввод в 3D-окне: Xephyr, раскладка ru,us, XTest: W, правая кнопка, Esc, F10
tools/test-traffic3d.sh        # 3D-окно BlackBox (SDL offscreen): кадры/с, шагов мира/с, наезды, выделения кучи
tools/unit.sh Obx_devTraffic --marks proc --compile "ActorV ObxTrafficMap ObxTraffic"
```

Окно BlackBox: `blackbox --BB_RUN=ObxTrafficView.Start --CARS=5000` (из `.work/BB64LIN` на своём дисплее) или команда
`ObxTrafficView.Start` в запущенном окне; 3D в окне BlackBox — `--BB_RUN=Gl3dTrafficGui.Run --CARS=5000`.

## 2. Что видно

Плоский вид: север вверху; серые линии — дороги по классам; участок, на котором есть машины, окрашен по средней скорости
потока к пределу (зелёный — свободно, красный — пробка); точки — машины того же цвета. Строка сверху: модельное время, машин
на дорогах, средняя скорость, шагов мира в секунду, поездок, наездов (должно быть 0).

3D: ленты дорог по полосам (двустороннее движение — две ленты рядом), машины — коробки, красные и зелёные лампы на
светофорах (одна на каждую группу подходов), подсветка дорог по скорости потока (клавиша H). 
Управление 3D: WASD — по взгляду и вбок, Space и LShift — вверх и вниз, Q — в четыре раза быстрее; мышь — курс и наклон
**только с зажатой правой кнопкой** (пока зажата, мышь захвачена, отпустили — свободна); колесо — приближение вдоль взгляда;
1, 2, 3 — скорость времени (3,75, 7,5 и 15 модельных секунд на секунду); H — подсветка дорог; Esc — отпустить захват мыши
(окно не закрывает); **F10 или закрытие окна — выход**. Клавиши читаются по scancode SDL (физическое место клавиши), поэтому
WASD работает на любой раскладке, в том числе русской; состояние клавиш ведётся по событиям нажатия и отпускания и
сбрасывается при потере фокуса.

## 3. Устройство

| Модуль | Файл | Что делает |
|---|---|---|
| `ObxTrafficMap` | `Obx/Mod64/TrafficMap.cp` | читает `.tmap`, таблицы перекрёстков и рёбер, стоимости рёбер, A* (`Route`) |
| `ObxTraffic` | `Traffic.cp` | машины, светофоры и часы — акторы `ActorV`; IDM; снимок мира; хеш, счётчики; `Order` — поездка письмом |
| `ObxTrafficView` | `TrafficView.cp` | плоский вид в окне BlackBox |
| `Gl3dTraffic`, `Gl3dTrafficGui` | `Gl3d/Mod/Traffic.cp`, `TrafficGui.cp` | 3D-вид и его запуск в окне BlackBox на 60 кадрах/с |
| `Obx_devTraffic` | `Obx_dev/Mod64/Traffic.cp` | тесты и `Bench` |

Порчи для проверки тестов — переменная `TRAFFIC_MUT`: 0 — машина не тормозит (наезды, красный `TestNoCollisions`),
1 — вход на участок без места (`TestAdmission`), 2 — красный сигнал не виден (`TestLightsHold`).

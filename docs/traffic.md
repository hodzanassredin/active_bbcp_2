# Машины-акторы на дорогах Калуги

**3D-город Калуги с машинами-акторами запускается тремя командами из корня репозитория на Linux amd64, ядро active.**

- Нужны системные библиотеки `libSDL2-2.0.so.0` и `libGL.so.1` (amd64). Ставятся пакетом:
  Debian/Ubuntu — `sudo apt install libsdl2-2.0-0 libgl1`; Fedora — `sudo dnf install SDL2 mesa-libGL`;
  Arch — `sudo pacman -S sdl2 mesa`. Проверка: `ldconfig -p | grep -E 'libSDL2-2.0.so.0|libGL.so.1'`.
- Данные карты, зданий, рельефа и покрова уже лежат в `Obx/Rsrc/Traffic/`, скачивать ничего не нужно.
- Решения — ADR 0071 (трафик), 0075 (две модели движения), 0076 (жители), 0074 (солнце). Замеры — `measurements.md` §43.

## Запуск

```sh
tools/build64.sh --active
tools/go64.sh --active Gl3dSdl Gl3dGl Gl3dGlRaw Gl3dGlx Gl3dGlf Gl3dMem Gl3dWin Gl3dCity0 ObxSun ObxTrafficMap ObxTraffic
tools/go64.sh --active ObxTrafficBld ObxTrafficDem ObxTrafficLc Gl3dSky Gl3dAudioSynth Gl3dAudio Gl3dTraffic Gl3dTrafficGui
echo 'Gl3dTraffic.Run' | DISPLAY=:0 tools/run64.sh --active
```

`go64.sh` разбит на два вызова: одним вызовом сборка молча обрывается на `ObxTrafficBld` (не разобрано).

С жителями города (поездки дом–работа–дом, 325 тыс. жителей) — в окне BlackBox, из `.work/BB64LIN-active`:

```sh
blackbox --BB_RUN=Gl3dTrafficGui.Residents --CARS=80000 --HALF=0   # HALF — полуширина куска карты, м; 0 — весь город
```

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

## Проверки

```sh
tools/test-traffic3d.sh        # 3D без экрана: кадры/с, шаги мира, наезды, ход времени
tools/test-traffic-input.sh    # клавиатура и мышь (Xephyr, раскладки ru и us)
tools/test-traffic-pace.sh     # ход времени x1 и x10
tools/unit.sh Obx_devTraffic --marks proc --compile "ActorV ObxTrafficMap ObxTrafficBld ObxTrafficDem ObxTrafficLc ObxTraffic"
tools/unit.sh Gl3d_devAudio --compile "Gl3dAudioSynth"
```

Кадры без экрана — `echo 'Gl3dTraffic.Snap' | SDL_VIDEODRIVER=offscreen tools/run64.sh --active` (в `.work/BB64LIN-active/Gl3d/`).

## Подробно (для разработчика)

| Модуль | Что делает |
|---|---|
| `ObxTrafficMap` | граф дорог из `.tmap`, A* (`Route`), таблица загрузки по 15-минутным окнам (`SaveProfile`/`LoadProfile`, `useProfile`) |
| `ObxTraffic` | машины, светофоры, часы — акторы `ActorV`; IDM у камеры, очереди вдали (`SetMeso`); хеш мира |
| `ObxTrafficCity` | жители → поездки, пассивные в хранилище |
| `ObxTrafficBld`, `ObxTrafficDem`, `ObxTrafficLc` | здания, рельеф, покров земли |
| `ObxSun` | солнце, восход, закат, часовой пояс (NOAA) |
| `Gl3dTraffic`, `Gl3dTrafficGui` | 3D-вид и запуск в окне BlackBox |
| `Gl3dSky` | небо: градиент, солнце, луна с фазой, звёзды, облака (`SetCover`) |
| `Gl3dAudio`, `Gl3dAudioSynth` | звук без файлов через очередь SDL2; без звуковой карты — молча |

Пересобрать данные из OpenStreetMap и Copernicus: `python3 -I tools/traffic-osm-fetch.py [--buildings] [--from-cache]`,
`tools/traffic-lc-fetch.py`, `tools/traffic-dem-fetch.py` (кэш `.work/traffic-osm/`).
Порча для проверки тестов — `TRAFFIC_MUT`: 0 — машина не тормозит, 1 — въезд без места, 2 — красный не виден.

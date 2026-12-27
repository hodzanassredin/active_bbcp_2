# Проба: 3D из BlackBox на Linux через пакеты Paket «Sdl2» и «Ogl»

> Историческая записка. Проба (`Gl3dProbe`, `tools/paket-sdl.sh`) заменена подсистемой `Gl3d` со своими привязками —
> [gl3d.md](gl3d.md), [ADR 0068](adr/0068-gl3d-own-bindings.md); команды и файлы пробы удалены, выводы про дыру float, лицензии
> пакетов и 64-битные правки остаются в силе.

Дата 02.12.2026, ветка `sdl`. Вывод: **окно SDL2 с контекстом OpenGL работает из консольного и из GUI-процесса
BlackBox amd64 на главной нити**, но привязки пришлось править, а одну дыру компилятора обходить заплаткой.

## Как поставить и запустить

```sh
tools/paket-sdl.sh                         # скачать, раскодировать, поправить, скомпилировать
echo 'Gl3dProbe.Run'   | DISPLAY=:0 tools/run64.sh   # куб 6 с, кадр 30 -> .work/BB64LIN/Gl3d/frame.ppm
echo 'Gl3dProbe.Bench' | DISPLAY=:0 tools/run64.sh   # мс на кадр от числа треугольников
tools/test-sdl-gui.sh                      # то же из GUI-версии (GTK4 на Broadway, SDL на $DISPLAY)
python3 tools/ppm2png.py .work/BB64LIN/Gl3d/frame.ppm кадр.png
```

Кадр пробы: `docs/img/sdl-probe-frame.png`. Сторонний код лежит в `.work/paket-dl/` (скачанное) и в
`Ogl/`, `Sdl2/` корня копии (раскодированное и поправленное); оба каталога в `.gitignore`, в репозиторий не идут.

## 1. StdCoder вне GUI и куда ложатся модули

- `Std/Mod/Coder.cp` (`StdCoder`) в форке есть. Команды `StdCoder.Decode` берут текст из фокуса окна; консольной
  нет. Paket (`Paket/Mod/Controller.cp`, `InstallPackage`) делает: `PaketFeed.DownloadExtension` → `StdTextConv.ImportText`
  → `StdCoder.DecodeAllFromText(text, 0, FALSE)` → `PaketFiles.CompilePackage`.
- Добавлен `Paket/Mod/Decode.cp` (модуль `PaketDecode`): `PaketDecode.File("Dir", "x.txt")` повторяет эти шаги без
  окна; `PaketDecode.ToUtf8("Ogl/Mod", "os", "lin")` переводит `.odc` в текст `.utf8`, включив переключатель
  `DevSelectors` на `lin` (так же, как `CompileThis X(os:lin)`).
- Файлы пакета ложатся по путям, записанным в самом пакете, от текущего каталога процесса: `Ogl/{Mod,Docu}`,
  `Sdl2/{Mod,Docu,Rsrc}`. Исходники — `.odc` (55 и 40 модулей), имя файла без префикса подсистемы (`Ogl/Mod/Lib.odc` =
  модуль `OglLib`). Компилятор `dev0Linux` читает исходник из корня копии, а не из каталога установки, поэтому
  скрипт кладёт текст `.cp` в `<корень>/Ogl/Mod`, `<корень>/Sdl2/Mod`.
- Порядок компиляции — в `Docu/Compile-List` пакетов (ветка Linux): `OglOpenGL32(os:lin) OglGLU32(os:lin) OglLib`,
  потом `Sdl2Utf Sdl2Timer Sdl2OglTools Sdl2Const Sdl2CTypes Sdl2Lib Sdl2Video Sdl2Events Sdl2Lin Sdl2StdLin`.

## 2. Платформы, соглашения, 64 бита

Пакеты написаны для BlackBox 2.0, 32 бита; Windows и Linux выбираются переключателем `DevSelectors` внутри `.odc`.

| Где | Что в пакете | Что сделано |
|---|---|---|
| `Sdl2Lin` | `MODULE Sdl2Lin ["libSDL2-2.0.so.0"]`, процедуры `[ccall16]` | компилируется как есть: на amd64 `ccall16` = SysV `ccall` (`CPM.GetProcTypSysFlag`); окно, контекст, события работают |
| `Sdl2CTypes` | указатели `[untagged]`, `Event` — union 56 байт | как есть |
| `OglOpenGL32`, `OglGLU32` | `["libGL.so.1"]`, `["libGLU.so.1"]` на Linux; процедуры **без** флага вызова | без флага аргументы идут не по SysV: `glGetString` отдаёт NIL, `GL_INVALID_ENUM`. Скрипт ставит `[ccall]` каждой процедуре |
| `OglOpenGL32` | `Address = INTEGER` (32 бита) для `glReadPixels`, `glVertexPointer`… | `LONGINT`; в GLU то же для `…ADR: INTEGER` |
| `OglLib` | импортирует `Out`, в форке его нет | `Out` → `Log` (три вхождения) |
| `Sdl2Video.Surface.pixels` | `INTEGER` под указатель | не правилось: поверхности SDL пробе не нужны, для 64 бит их надо переписать |
| `Sdl2Lin`, `Gl3dSdl` | `SDL_GL_SetSwapInterval` в привязке нет | свой `Gl3d/Mod/Sdl.cp` |

**Дыра компилятора (не обойдена в нём, заплатка в пробе).** `SHORTREAL` (float) в аргументах `[ccall]` на amd64
уходит не в xmm: `CPCamd64.SysVPreCall` классифицирует в xmm только `Real64`, остальное — в целочисленные регистры.
Доказательство (`Gl3dProbe.Diag`, матрица после вызова): `glFrustum` (double) даёт верную проекцию,
`glTranslated(2,3,4)` — сдвиг 2,3,4; `glTranslatef(2,3,4)` и `glRotatef` не меняют матрицу, `glScalef(2,3,4)` даёт
нулевую. Заплатка: в пробе только double-варианты (`Color3d`, `Vertex3d`, `Translated`, `Rotated`, `GL_DOUBLE`);
для функций без double-варианта (`glClearColor`, `Lightf`, `Materialf`, `Fogf`, `LineWidth`, `PointSize`…) —
`Gl3dFlt` объявляет их с `REAL` и кладёт float в младшие 32 бита (`Gl3dProbe.Bits`) — так libGL читает его из xmm.
Правильное лечение — учить `SysVPreCall`/`Param` типу `Real32` (`movss`, слот 8 байт); это ядро компилятора, здесь
не трогалось.

## 3. Библиотеки в системе

`ldconfig -p`: `libSDL2-2.0.so.0`, `libGL.so.1`, `libGLU.so.1` (x86-64 и i386) есть. Если их нет: `apt install
libsdl2-2.0-0 libgl1 libglu1-mesa` (не ставилось). Драйвер здесь — NVIDIA 580 (`GL 4.6.0`, RTX 5070 Ti); на
виртуальной машине без GPU будет llvmpipe (`libgl1-mesa-dri`), цифры ниже тогда другие.

## 4. Проба `Gl3dProbe` (`Gl3d/Mod/Probe.cp`)

- `Run` — окно 640×480, вращающийся цветной куб, 6 с или Esc/закрытие окна; кадр 30 — `glReadPixels` → PPM. Итог:
  865 кадров за 6 с, 6.94 мс на кадр (vsync 144 Гц), `glGetError` = 0. Кадр — `docs/img/sdl-probe-frame.png`
  (куб на тёмно-синем фоне, граней видно три: голубая, красная, синяя). Выход по Esc в этом прогоне не проверен
  (нет `xdotool`); выход по таймеру проверен.
- Конфликт с главным циклом GUI: `tools/test-sdl-gui.sh` запускает `blackbox` (GTK4 на Broadway, окно SDL — на
  X-дисплее) с `--BB_RUN=Gl3dProbe.RunGui`: 865 кадров, 6.94 мс, процесс завершился штатно. Пока `Run` крутит
  кадры, цикл GTK стоит (одна нить). Вариант «кадр — действие `Services`» (`RunGuiAction`) цикл не замораживает, но
  идёт ~20 кадров/с (50 мс на кадр: шаг главного цикла, не стоимость отрисовки); для 60 кадров/с кадры нужно
  тянуть таймером GTK или сокращать ожидание цикла — не исследовалось.
- Цена кадра без vsync (`Bench`, треугольники по ~8 пикселей, `glFinish` до и после), мс на кадр:

| треугольников | непосредственный режим (`glBegin`) | вершинные массивы (`glDrawArrays`) |
|---|---|---|
| 100 | 0.056 | 0.037 |
| 1 000 | 0.114 | 0.028 |
| 10 000 | 0.360 | 0.100 |
| 100 000 | 2.945 | 1.176 |

Измерено один раз на этой машине (NVIDIA, double-вершины, цвет на вершину), без повторов ×3.

## 5. Совместимость с правилами проекта: кадр на главной нити, письма без указателей

SDL и GL требуют, чтобы окно, контекст и `SDL_PollEvent` жили на одной нити — на главной (проверено: консоль и GUI).
Акторы не рисуют и не передают просмотрщику указатели. Схема снимка (не реализована, проектная):

1. Модель города — записи без указателей (`id`, тип, `x`, `y`, курс, цвет) в плотном пуле вне кучи
   (`ActorDense`, `mmap`, `[untagged]`; `docs/zero-alloc-actors.md`, приём № 15 и № 17).
2. Раз в тик симуляции (или раз в N мс) пул публикует снимок: копия массива записей в один из двух буферов вне кучи
   и номер поколения (счётчик с чётностью — seqlock, либо смена буферов атомарной записью индекса).
3. Главная нить в действии кадра читает последнее опубликованное поколение, перекладывает записи в вершинный
   массив (`GL_DOUBLE` или после починки компилятора `GL_FLOAT`) и вызывает `glDrawArrays`; кучу не трогает.
   Камера «из глаз» — запись той же формы с позицией и курсом выбранного актора, `gluLookAt`/`glRotated`+`glTranslated`.
4. Сообщения акторам от просмотрщика (смена наблюдаемой машины) — письма-записи без указателей.

## Лицензии (для решения владельца)

- **Sdl2**: `Docu/Quick-Start` — «Copyright © 2016–2026 Ivan Kuzmitsky, Peter Kushnir, Ivan Denisov … BSD-2-Clause License»;
  в шапках модулей `license = "BSD-2-Clause License"`. Копировать в репозиторий можно с сохранением уведомления.
- **Ogl**: `Docu/Quick-Start` — «Copyright © 2001–2014 Eugenius Pokora … free software … under the terms of the
  "BlackBox Component Builder Open Source License"» (в форке `LICENSE.txt` — BSD 2-Clause). Оговорка:
  `OpenGL32.cp` и `GLU32.cp` — переводы заголовков `gl.h`/`glu.h` и сохраняют старое уведомление Microsoft/SGI
  «UNPUBLISHED PROPRIETARY SOURCE CODE of Silicon Graphics … may not be … copied … without prior written
  permission». Заголовки SGI позже выпущены под Free Software License B, но в самом пакете этого не сказано —
  чистая лицензия на эти два файла не установлена. Поэтому пакеты в репозиторий не положены; скрипт качает их
  с источника.
- `libSDL2` — zlib, Mesa/драйвер — на системе.

## Что нужно для демо города

1. Заплатка float → правка `SysVPreCall` (Real32 в xmm) или оставить `Gl3dFlt`; иначе материалы, освещение и
   `glClearColor` идут через обходной модуль.
2. Свои привязки к тем функциям GL, что нужны (VBO, шейдеры: их нет в пакете — только OpenGL 1.1; нужны
   `SDL_GL_GetProcAddress` и свои объявления), либо остаться на 1.1 и вершинных массивах: 100 тысяч треугольников
   за 1.2 мс хватает для города.
3. Снимок состояния актора вне кучи (раздел 5) и действие кадра: схема цикла и 60 кадров/с в GUI-процессе.
4. Решение по лицензии Ogl (либо переписать два заголовочных модуля самим по спецификации OpenGL 1.1).
5. 64 бита: `Sdl2Video.Surface.pixels`, текстуры и TTF/Image/Mixer-привязки не проверялись и содержат `INTEGER`
   под указатели.

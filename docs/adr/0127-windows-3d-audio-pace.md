# 0127. Windows: 3D-окно (WGL), звук (waveOut), Pace по сроку

Статус: принято, сделано и проверено под wine 9.0 в той части, что wine без экрана и видеокарты может проверить; рисование кадра
и звук на настоящей Windows — не проверены. Дата: 07.12.2026. Ветка `win3d` от `main-obx` (5153c977).

## Задача

Пункт 6 очереди «Статус плана на 06.12»: на Windows не было трёх вещей, которые на Linux есть: 3D-окна (`Gl3d`: SDL2 + libGL), звука
`Gl3dAudio` (`SDL_QueueAudio`) и `Pace` (`LinPace`: главный цикл ждёт до срока действия Services, а не 50-мс сердцебиение; ADR 0069).
ADR 0085 («3D, звук, Pace») оставил их «не сделано»: `Gl3dSdl` связан с `libSDL2-2.0.so.0` вызовами `[ccall]` (SysV), на Windows
нужна другая привязка.

## Решение

**Windows-варианты модулей — каталог `ModWin` подсистемы, тот же интерфейс, то же имя модуля.** Потребители (`Gl3dCity0`,
`Gl3dSky`, `Gl3dTraffic`, `City0Gui`) не знают платформы: они импортируют `Gl3dGl`, `Gl3dGlx`, `Gl3dGlf`, `Gl3dWin`, `Gl3dAudio`,
`Gl3dMem`, `Gl3dSdl` по имени. `tools/test-win64.sh` для ядра active ставит `ModWin` первым в цепочку (`ModWin:Mod64Active:ModActive:Mod64`),
у Linux такого каталога в цепочке нет — одноимённые файлы `Gl3d/Mod` Linux не заслоняются. Это тот же приём, что варианты ядра
`Mod64Active` (ADR 0070), с одним новым именем каталога.

- `Gl3d/ModWin/Gl.cp`, `GlRaw.cp` — `["Opengl32.dll"]`, `[ms64]`. Компилятор у `[ms64]` кладёт float в xmm своей позиции (`Ms64PreCall`), поэтому
  обход дыры `[ccall]` (раздел 5 `docs/gl3d.md`) на Windows не нужен: `GlRaw` объявлен SHORTREAL прямо, `Glf` передаёт аргументы как есть.
- `Glx.cp` — адреса через `wglGetProcAddress` (1, 2, 3 и -1 приравниваются к отсутствию: часть драйверов отвечает ими), типы `[ms64]`.
  `Compile`/`BuildProgram` повторяют Linux-файл: общий текст — следующий шаг, если `ModWin` вырастет.
- `Win.cp` — окно Win32 (`CreateWindowExW`, класс с `CS_OWNDC`), формат пикселей RGBA 32 бита, глубина 24, двойная буферизация, контекст WGL;
  core 3.3 — `wglCreateContextAttribsARB`, vsync — `wglSwapIntervalEXT`. Ввод из очереди окна (`PeekMessageW` по окну, не по потоку, чтобы не
  красть сообщения GUI BlackBox): виртуальные коды переводятся в scancode SDL, поэтому потребители с `Key(Sdl.SC_W)` не меняются
  (`Win.Scancode` экспортирован для теста). Правая кнопка — захват мыши (курсор скрыт, смещение от центра окна). Отказ `Open` — FALSE,
  причина в `Gl3dWin.error` и в журнале.
- `Audio.cp` — waveOut (MME): восемь `WAVEHDR` по 1024 кадра (22050 Гц, стерео, 16 бит), очередь доливается кадром окна до 150 мс, как у SDL;
  свободный заголовок — с `WHDR_DONE`. Обратного вызова нет (нить winmm не входит в код Component Pascal). Расчёт — общий `Gl3dAudioSynth`.
  Без устройства `Init` — FALSE, причина в `Gl3dAudio.error`. Выбран waveOut, а не WASAPI: одна DLL, нет COM, есть привязка `WinMM`; задержки в 150 мс
  хватает, а режим опроса без обратного вызова у WASAPI (`IAudioClient`, `GetCurrentPadding`) потребовал бы COM-интерфейсов, которых в `Win` нет.
- `Sdl.cp` — не привязка, а константы scancode и время (`GetTicks`, `Delay`); SDL2.dll на Windows не нужна. `Mem.cp` — `VirtualAlloc`.
- `Pace`: `Win/Mod64/Pace.cp` (`WinPace`), в `WinInit.WinStep` вместо `GetMessageW`. Правило то же, что у `LinPace`: при `Loop.quantum < idlePeriod` ближайший срок
  `Services.NextDeadline`; наступил — `PeekMessageW` без ожидания; впереди, но ближе idlePeriod — `MsgWaitForMultipleObjects` не дольше остатка;
  иначе `GetMessageW`. Таймера нет (на Linux нужен одноразовый таймер GLib, здесь ожидание само ограничено), поэтому нет и состояния
  «таймер стоит». Правило вынесено в чистую `Plan`, `Await(deadline, msg)` — тестируемая часть, `Next` — `Await(NextDeadline)`. Порча — `--PACE_MUT=1` или `Mutate(TRUE)`.

## Проверка

`tools/test-win64.sh --kernel active --rebuild`; в `tools/tests-win.txt` добавлены `Gl3d_devWin` (9 тестов) и `System_devWinPace` (6). Скрипт теперь снимает
`DISPLAY`/`WAYLAND_DISPLAY` (шапка скрипта обещала «экран пользователя не используется», но wine брал `:0`; первый прогон с ним уронил процесс
X-ошибкой `GLXCreateContext` — причина не выяснена, вероятно, wine с GLX хозяина).

| Что | Под wine без экрана | Как |
|---|---|---|
| Модули собираются и грузятся (`[ms64]`, `Opengl32.dll`, `WinMM`) | да | сборка и сам тест не запустились бы |
| Раскладки `PIXELFORMATDESCRIPTOR` 40, `WNDCLASSEXW` 80, `WAVEHDR` 48, `WAVEFORMATEX` 18, `MSG` 48 | да | `TestStructSizes` |
| Перевод клавиш, Shift левый и правый, память, время | да | `TestScancodes`, `TestShiftSides`, `TestMem`, `TestTicks` |
| Окно и контекст (совместимость и core 3.3) | нет: `CreateWindowExW` код 1400 | `Open` — FALSE с причиной; строка `SKIP Gl3d_devWin.TestWindowGl: ...` |
| Расширения без контекста | да | `Glx.Load` — FALSE, названы недостающие |
| Кадр: цвет очистки в пикселе, версия GL | нет | тот же тест рисует и читает пиксель, если окно открылось (настоящая Windows) |
| Звук | зависит от wine: в этой машине waveOut открылся (winepulse) | очередь пополняется и `Queued > 0`; без устройства — `Init` FALSE с причиной, холостые вызовы |
| Pace: правило, пробуждение в срок (16 мс против 50), сообщение раньше срока, `WM_QUIT`, порча | да | `System_devWinPace` |

Порчи, которые тесты ловят: срок наступил -> блокирующе (`TestPlan`); без `PeekMessageW` (`TestProcMessageBeforeDeadline`, `TestProcQuitMessage`);
`+5` вместо `+4` в таблице scancode (`TestScancodes`); инверсия учёта `WHDR_DONE` (`TestAudio`, при открытом устройстве).
Красные на базе: тестовых модулей и `WinPace` на базе нет, сборка падает.

## Рассмотренные варианты

- **SDL2.dll с `[ms64]`** (одна привязка на обе системы). Отвергнут: ещё одна поставляемая DLL, SDL-события переводить всё равно
  (ввод, фокус), а WGL и Win32 — части Windows; `Win/Mod64` уже даёт всё нужное.
- **Фасад с делегатами `__Lin`/`__Win` по `Dialog.platform`** (как `ActorVOs`). Отвергнут для `Gl*`: сотня внешних процедур с разным соглашением о вызове
  (`[ccall]` и `[ms64]`) в один модуль не складывается, а имя DLL — часть заголовка модуля.
- **WASAPI.** См. выше.

## Следствия

- На Windows добавлен каталог-вариант `ModWin`; правило поиска — первый в цепочке только у `test-win64.sh` (active). Сборка Windows вне этого скрипта
  (`tools/fix-examples-win.sh`, `Win/Test/*.py`) о `ModWin` не знает: Gl3d она не собирает.
- Потребители Gl3d компилируются на Windows без правок исходников; `Gl3dTraffic` зависит от `Obx*`, которых в обходе `@Win` active нет, — не собирался.

## Не сделано / не проверено

- Рисование кадра, мышь и фокус на настоящей Windows и на wine с экраном; X-ошибка GLXCreateContext при `DISPLAY=:0`.
- Звук на слух; расхождение учёта очереди между winmm и SDL при долгих кадрах (запас — 150 мс, восемь буферов).
- `HiDpi` на Windows не включает ничего (процесс не объявляет DPI); `Gl3dTest`, `Gl3dBench` (прямые `[ccall]` по адресам) не портированы; i386.
- Общий текст `Glx` и `Compile/BuildProgram` у двух платформ — дубль.
- Проверка `Pace` в GUI-процессе Windows (`WinInit` с живыми окнами): `WinInit` собирается, но цикл в нём не запускался.

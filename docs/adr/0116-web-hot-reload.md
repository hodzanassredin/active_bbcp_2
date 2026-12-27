# 0116. Горячая перезагрузка веб-приложения: замена маршрутов, сторож выгрузки WebServer, WebReload

Статус: принято (решения исполнителя по поручению владельца от 06.12.2026; ветка `webreload`). Опора — ADR 0110
(Swap, сторож выгрузки `Kernel`), 0112, 0113, 0114, 0115 (`StdLoader.ThisModAs`, имя `M~…`). Только ядро active.

## Контекст

Модуль приложения BlackBox ставит регистрации в теле (`BEGIN`) и снимает в `CLOSE`; `Kernel.UnloadMod` зовёт `CLOSE`
только при `refcnt = 0`. В `WebServer` маршрут можно было только добавить: снять его было нечем, и модуль приложения,
выгруженный с маршрутом в таблице, оставлял обработчик с освобождённым кодом. Поток SSE, WebSocket или туннель h2,
открытый обработчиком модуля, так же звал выгруженный код. Замены кода приложения под живым сервером не было.

## Решения

1. **Маршрут заменяется на месте и помнит прежний.** `Server.Handle` с тем же `prefix` и `exact` меняет обработчик в
   той же записи таблицы (одной записью; таблицу трогает только главная нить — `ASSERT(Kernel.InMainThread(), 22)`,
   а `Route` берёт обработчик до `Serve`, поэтому подмена всегда между запросами и окна 404 нет). Прежний обработчик
   запоминается в `prev`. `Unhandle(prefix, h)`: `h` текущий — вместо него возвращается `prev` (откат новой версии),
   `prev` нет — маршрут удаляется; `h` — заменённый — он забывается (CLOSE прежней версии после замены). Так CLOSE
   любой версии снимает только своё, без знания о других версиях. `Server.Handler(prefix)` — текущий обработчик.
2. **Владелец маршрута — модуль типа обработчика** (`Kernel.TypeOf(h^).mod`), отдельного поля нет. Для маршрутов
   `WebElm` владелец — `WebElm` (обработчики фреймворка), а код приложения держит вид ActorV (сторож ActorV, 0110).
3. **Сторож выгрузки `WebServer`** (`Kernel.AddUnloadGuard` в теле, снятие в `CLOSE`). Отказ, если:
   - соединение ведёт обработчик, сессия или источник тела типа модуля (поток SSE, WebSocket, туннель h2, отложенный
     ответ, `ReplySource`): список `Server.held` — соединения от `Serve` до конца ответа (`Finish` без источника,
     `DropSrc`, `Close`, `Fail`), O(1) на запрос, без выделений;
   - в таблице (или в `prev`, или `fallback`) обработчик типа модуля, **и** `mod.term = NIL` — CLOSE нет или уже
     отработал. До CLOSE маршрут модуля не повод отказывать: CLOSE его снимет.
   Причина — `WebServer.refused` (префикс маршрута, иначе путь запроса). Серверы — в списке модуля (`NewServer`);
   остановленные без соединений из него выходят.
4. **Повторный опрос сторожей после CLOSE в `Kernel.UnloadMod`** (оба ядра active, i386 и amd64): если CLOSE был и
   сторож всё ещё отказывает — модуль остаётся загруженным (CLOSE отработал, `term = NIL`), сообщение
   «registrations left after CLOSE». Без этого CLOSE, снявший не все маршруты, давал висячий код. Повтор выгрузки
   такого модуля проходит, как только регистрации сняты. Интерфейс ядра не менялся.
5. **`WebServer.SetMain`/`Main`** — сервер приложения: модуль приложения ставит маршруты на `Main()` в теле и
   снимает в CLOSE. Отдельного реестра серверов по имени нет.
6. **`WebReload.Reload(name, file, timeoutMs)`** — порядок перезагрузки:
   1. `StdLoader.ThisModAs(name, file, name + "~r" + N)` — новая версия под временным именем; её тело заменяет
      маршруты (решение 1);
   2. есть приложения `WebElm`, ждущие замены (решение 7) — `WebElm.CommitSwaps`: `ActorV.Swap` переносит модели
      сессий и передаёт новой версии имя (0115); иначе имя передаёт `WebReload` (запись имени с конца, как в ActorV);
   3. прежняя версия (под временным именем) выгружается; сторож отказал (её поток ещё идёт) — она в списке ожидания
      (`Pending`, до 16), `Poll` повторяет выгрузку действием `Services` каждые 100 мс. Старые потоки дорабатывают на
      старом коде, новые запросы идут в новый.
   Откат: `CommitSwaps` отказал — `ActorV.Swap` выгружает новую версию, её CLOSE возвращает прежние обработчики
   (`prev`); `res = swapFailed`, `swapRes` — причина Swap. Новая версия не загрузилась — `loadFailed`, ничего не
   менялось.
7. **Сессии `WebElm` — через `ActorV.Swap`, модель сохраняется.** `NewApp` в теле новой версии (модуль типа модели
   `М~…`, имя типа то же, есть приложение с моделью из `М`) возвращает прежнее приложение и помечает его
   (`swapTo`); `Mount` на том же сервере и префиксе ничего не делает. Маршруты, WebSocket и SSE-сессии остаются,
   вкладка не переподключается. `Unmount(app, sample)` (из CLOSE) снимает маршруты, только если тип `sample` —
   текущий тип модели и замена не идёт: CLOSE прежней версии после замены и CLOSE новой при откате ничего не
   снимают. Одно приложение `WebElm` на модуль для одноимённой замены (второе Swap уже не узнает временное имя).
   `WebForm` построен на `WebElm` и получает то же.

## Порчи

`WebServer.mutations`: `mutRouteAppend` (0, Handle добавляет маршрут, а не заменяет — отвечает прежний: красный
сценарий перезагрузки), `mutNoGuard` (1, сторож молчит — модуль с забытым CLOSE выгружается: красный сценарий
забытого CLOSE). «Замена не атомарна» в смысле окна между снятием и постановкой в одной нити не наблюдаема: таблицу
меняет только главная нить между запросами; порча проверяет, что замена именно на месте.

## Тесты

`Web_devReload` (6, proc, active): `TestProcReload` — v1 (`ReloadApp.cp`) → v2 (`ReloadAppB.cp`, токен `B=A`):
ответ `/r/hello` меняется, сессия WebElm по открытому WebSocket сохраняет модель (n = 2) и считает кодом v2 (+10 →
n = 12), открытый поток SSE держит v1 (`oldKept`, `refused = "/r/sse"`), после закрытия потока v1 выгружается;
`TestProcForgottenClose` — модуль без CLOSE не выгружается, отказ с именем `/nc`, маршрут отвечает живым кодом;
`TestProcCloseLeavesRoute` — CLOSE снял `/h1`, но не `/h2`: повторный опрос после CLOSE не даёт выгрузить;
`TestProcReplaceInPlace` — замена, откат, забывание прежнего; две порчи.

## Опись: хуки в теле модуля без снятия в CLOSE (06.12.2026, только опись)

Скрипт по телу модуля и процедурам, которые оно зовёт: присваивания переменных и вызовы `Set*`/`Install*`/`Add*`/
`Register*` чужих модулей. Такой модуль после выгрузки оставляет в чужом модуле процедурную переменную или объект с
освобождённым кодом. На практике это модули хоста и оболочки, которые не выгружают; чинились только `Web*`.

| Модуль | Что ставит в теле | CLOSE |
|---|---|---|
| `Views` | `Dialog.SetNotifyHook`, `Kernel.InstallTrapChecker` | нет |
| `StdDebug` | `Kernel.InstallTrapViewer` | нет |
| `StdDialog` | `Views.SetViewHook`, переменные `Dialog.*` (beep, caretPeriod, …), `Ports.background` | нет |
| `StdFilesBrowser` | `Dialog.SetStdGetHook` | нет |
| `StdLoader` | `Kernel.SetLoaderHook` | нет |
| `StdLog` | `Log.SetHook` | есть, снимает (`DetachSubLog`) |
| `StdMenus` | `StdDialog.AddItem` | нет |
| `StdStdCFrames` | `StdCFrames.SetDir`, `StdCFrames.setFocus` | нет |
| `StdTabViews` | `StdApi.modeHook` | есть, возвращает прежний |
| `StdTiles` | `StdWindows.SetAttachedCheckHook` | есть, снимает |
| `LinBackends` | `StdMenuTool.encodeShortcut`, `StdWindows.SetBackendDir`, `SetDumper`, `ext` | есть, снимает свои |
| `LinConsole` / `WinConsole` | `Console.SetConsole` | Lin — есть (`Close`); Win — нет |
| `LinDates` / `WinDates` | `Dates.SetHook` | нет |
| `LinDialog` / `WinDialog` | `Dialog.Set{Beep,ExtCall,Get,GetPar,HostLoc,Show,Language}Hook`, `StdCmds.SetGetSpecHook`, `StdCmds.stdDirtyHook`, `Views.Set*` | нет |
| `LinIntDialog` / `WinIntDialog` | `Dialog.Set{GetPar,HostLoc,Show}Hook`, `Dialog.platform` | нет |
| `LinFiles`, `LinFiles64`, `WinFiles`, `WinFiles64` | `Files.SetDir`, `Files64.SetDir` | нет |
| `LinFonts` / `WinFonts` | `Dialog.SetFontsHook`, `Fonts.SetDir`, `StdCFrames.defaultFont` | нет |
| `LinGui` / `WinGui` | `LinKernel`/`WinKernel.SetMsgBoxProc` | нет |
| `LinInit` / `WinInit` | `StdWindows.guardedCloseHook`, `Loop.quantum` | нет |
| `LinKernel` / `WinKernel` | `Kernel.SetPlatform` (Lin — и `SetThreadCheck`) | Lin — нет; Win — есть (обработчик исключений, не платформа) |
| `LinLang` | `Dialog.SetLanguageHook` | нет |
| `LinPorts`, `WinBackends`, `WinWindows` | `StdWindows.PortOrigin`, `SetBackendDir`, `Windows.SetDir`, `StdDialog.RecalcMainWindow` | нет |
| `LinRegistry` | `StdRegistry.SetHook` | нет |
| `WinCFrames` | `StdCFrames.setFocus` | нет |
| `WinMechanisms` | `Mechanisms.SetHook` | нет |
| `WinPictures` | `StdPictures.SetExternalDrawer` | нет |
| `WinPrinters` | `Printers.SetDir` | нет |
| `WinRegistry` | `Dialog.appName` (значение, не код) | нет |
| `Dialog`, `Services` | хуков в чужих модулях не ставят | — |
| `WebServer` | `Kernel.AddUnloadGuard` (новое) | есть, снимает |
| `WebReload` | действие `Services` (повтор выгрузки) | есть, снимает |

Остальные `Web*` в теле хуков не ставят. Не проверено скриптом: действия `Services.DoLater`, поставленные из
процедур, а не из тела, и хуки, которые ставит команда после загрузки.

## Не сделано

- Перезагрузка модулей, которые импортирует кто-то другой (`refcnt > 0`): как в 0115, только модули приложения,
  которые никто не импортирует.
- Сторож не видит код приложения, до которого дошли через объект фреймворка, кроме обработчика, сессии и источника
  соединения (например, `WebWsServer.Listener` приложения на маршруте фреймворка). Для `WebElm` это закрыто видом
  ActorV; для своих `Listener` приложение должно ставить маршрут своим обработчиком.
- Больше одного приложения `WebElm` в модуле при одноимённой замене.

## Последствия

- Модуль веб-приложения меняется под живым сервером без обрыва вкладок; цена — дисциплина «тело ставит, CLOSE
  снимает» и `WebServer.Main()`.
- Забытая регистрация теперь — отказ выгрузки с именем маршрута, а не висячий код.

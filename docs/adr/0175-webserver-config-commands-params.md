# 0175. Настройка WebServer без кода: команды и параметры запуска

Статус: принято (решение владельца 08.12.2026, вариант «команды + параметры запуска»; ветка `wcfg`). Закрывает «Не сделано»
ADR 0172 (настройка без кода). Связано с ADR 0140, 0171, 0172.

## Решение владельца (08.12.2026)

- Каждая настройка `WebServer` доступна как экспортированная команда BlackBox с параметрами — тонкая обёртка над
  существующими методами `Server.Set…`, второго пути нет; команды выполняются в живом процессе (DevCommanders, стартовый
  текст, `Dialog.Call`).
- При запуске значения берутся из параметров процесса `--WEB_…` тем же способом, каким примеры читают `--THREADS`/`--CARS`
  (`Dialog.GetPar`, как `GetInt` в `ObxTrafficView`, `Actor_devThreadsProbe`).
- Нового формата файла нет. Сетевое управление (служебный HTTP-адрес) — отложено.

## Решения исполнителя

1. **Где.** Команды — процедуры модуля `WebServer` с теми же именами, что методы (`WebServer.SetLimits(…)` зовёт
   `Main().SetLimits(…)`); цель — главный сервер (`SetMain`), как у модулей приложения. Без главного сервера — ошибка.
   Отдельного модуля нет: параметры читает `NewServer`, а `WebServer` не может импортировать модуль над собой.
2. **Команды** (параметры — литералы `StdInterpreter`):
   `SetLimits(maxConns, maxLine, maxHeader, maxBody)` — все > 0; `SetCompression(minLen, level)` — minLen ≥ 0, level 1..9;
   `SetAltSvc(on, maSec)` — maSec ≥ 0; `SetTimeouts(idleMs, ioMs)` — оба > 0; `SetH2c(upgrade, prior)`;
   `AllowEarlyUnsafe(on)`; `SetTicketKeys(stateless, rotationSec)` — rotationSec ≥ 0; `RotateTicketKey`.
   `SetLog`, `SetH2`, `SetWrap`, `SetFallback`, `Handle` принимают объекты — это код, а не настройка, команд у них нет;
   `AdvertiseH3` ставит `WebQuicServer` сам.
3. **Параметры запуска** читает `NewServer` (каждый новый сервер процесса), после значений по умолчанию:
   `--WEB_MAXCONNS`, `--WEB_MAXLINE`, `--WEB_MAXHEADER`, `--WEB_MAXBODY`, `--WEB_CMPMIN`, `--WEB_CMPLEVEL`, `--WEB_ALTSVC` (0/1),
   `--WEB_ALTMA`, `--WEB_IDLEMS`, `--WEB_IOMS`, `--WEB_H2CUP` (0/1), `--WEB_H2CPRIOR` (0/1), `--WEB_EARLYUNSAFE` (0/1),
   `--WEB_TICKETS` (0/1), `--WEB_TICKETROT`. Незаданный параметр группы берёт текущее значение сервера; группа (один метод
   `Set…`) применяется целиком тем же методом или не применяется.
4. **Неверное значение** (не число, вне предела, не 0/1) — строка в `WebServer.cfgError` и в консоль («WebServer: SetCompression:
   level вне 1..9»), сервер не меняется. Проверки — одни для команд и параметров. Методы `Server.Set…` остались прежними
   (зажимают значения молча): поведение кода, который их зовёт, не меняется.
5. **Чтение настроек.** Поля настроек `Server` экспортированы только для чтения (`maxConns-`, `idleMs-`, `cmpLevel-`, `altOn-`,
   `h2cUp-`, `earlyUnsafe-`, `tkOn-`, `tkRot-` и др.) — тесты и оператор видят, что дошло.
6. **Горячий путь** не тронут: чтение параметров — в `NewServer`, команды — по вызову.
7. **Порчи** `WebServer.mutations`: `mutNoParams` (16) — `NewServer` не читает параметры; `mutNoCheck` (17) — неверное значение
   доходит до сервера; `mutCmdLost` (18) — команда не доходит до главного сервера.

## Отложено

- Сетевое управление (служебный HTTP-адрес для команд) — по решению владельца; при нужде — обработчик на отдельном
  `Server`, вызывающий те же команды.
- Файл настроек — не вводится (решение владельца).

## Проверки

- `Web_devConfig` (7 тестов, красные на базе — API нет): `TestParams` (параметры через свой `GetParHook` доходят до
  `NewServer`), `TestBadParams` (неверные — ошибка, значения по умолчанию), `TestCommands` (все 8 команд через
  `Dialog.Call`, путь интерпретатора), `TestBadCommands` (неверное — ошибка, сервер прежний; без главного сервера — ошибка),
  порчи `TestMutNoParams`, `TestMutNoCheck`, `TestMutCmdLost`.
- Живой процесс: `blackbox-console --WEB_MAXCONNS=abc --WEB_CMPLEVEL=12` с `ObxWebApp.Run` печатает
  «WebServer: --WEB_MAXCONNS=abc: не целое число», «WebServer: SetCompression: level вне 1..9».

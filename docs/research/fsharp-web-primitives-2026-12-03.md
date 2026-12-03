# Примитивы и комбинаторы веб-фреймворков F# — что ложится на Component Pascal (03.12.2026)

Материал для согласования с владельцем, не окончательный дизайн. Шаг перед мини-фреймворком Web
(`docs/current-tasks.md`, «веб в стиле BlackBox»).

## Вывод

1. Вся композиция в Giraffe/Oxpecker/Falco/Saturn держится на **одной сигнатуре**: обработчик получает контекст
   запроса и «продолжение» и либо вызывает его (идём дальше), либо отвечает сам (стоп), либо отказывается
   (пропуск, соседний маршрут). Всё остальное — `>=>`, `choose`, `route`, `subRoute`, middleware — сахар над
   этой тройкой «дальше / ответил / пропустил».
2. Замыкание в этой сигнатуре заменяется **записью-описателем с методом** (как `Seq.Pred`/`Seq.Mapper` в
   `ActorSeq`), а «продолжение» — **индексом следующего звена** в массиве звеньев. Выделений в горячем пути нет:
   цепочка собирается один раз при старте, на запрос идёт только обход индексов.
3. Маршрутизация — **таблица записей** (метод, шаблон, звено), параметры маршрута разбираются в запись
   `Params` фиксированного размера на стеке/в записи соединения; `choose` = обход таблицы до первого не-пропуска.
4. Elm (Elmish, Bolero, Feliz-приложения) — **один цикл `init/update/view` + `Cmd` + `Sub`**. Он ложится на
   актор почти буквально: сессия = актор, `Msg` = письмо, `update` = обработка письма, `Cmd` = исходящее
   письмо или эффект, `Sub` = подписка на источник; `view` — функция, отдающая дифф. Это ровно уточнение
   владельца от 02.12.
5. Не берём: типобезопасные замыкания-комбинаторы с произвольной глубиной вложения, CE (`application { }`),
   реактивный граф `Var/View` WebSharper (нужны замыкания и подписки-объекты), виртуальный DOM на клиенте
   и remoting через рефлексию; их роль — запись-описатель, `Meta` и письма.
6. Рекомендуемый порядок: (а) цепочка + маршруты поверх готового `WebServer.Handler` (слой «Giraffe»);
   (б) ответы-описатели (слой «Falco.Response»); (в) Elm-сессия на `ActorV` (слой «Elmish/LiveView»);
   (г) формы BB как один из способов получить `view`.

Источники: fsharp.org/guides/web, DOCUMENTATION.md Giraffe, README Falco и Oxpecker, документация Elmish
(basics) — читаны 03.12; Saturn, WebSharper, Bolero, Feliz — по документации и устройству, известному
исполнителю, исходники не клонировались, код не запускался. Утверждения о них — «по документации», без
проверки на исходниках.

## Что уже есть в репозитории (кратко)

- `Web/ModActive/Server.cp` (`WebServer`): сервер на опросе сокетов; `Handler` (абстрактная запись с `Serve(c)`),
  `Conn` с `Reply/ReplyStr/Defer/BeginStream/StreamWrite/Upgrade`, `Session` для потока/апгрейда, таблица
  маршрутов `Route` (внутренняя), `Source` для ответа по частям. Это уже «обработчик = запись с методом».
- `WebSse` (`Hub`, `Publish`, `Heartbeat`), `WsServer/WsActor/WsClient`, `Static`, `Tls`, `Client`; `Web/Mod`: `Http`, `Json`, `Ws`.
- `Actor/Docu/ru/Actors.md`: `ActorV` (письмо — запись без указателей, `Tell` копирует байты в блок, ящик на
  актор), `ActorSeq` (§19.1: звенья `Filter/Map/Take` — записи с методами, цепочка собирается вызовами, чтение
  `Next`), `ActorRx` (§19.2), потоки и окна.
- Стиль (`docs/current-tasks.md`): без выделений в горячем пути, `IN` для больших записей, `OUT` для результатов,
  `WITH` для разбора вариантов записей.

Чего нет: цепочки промежуточных обработчиков, параметров в шаблоне маршрута, модели ответа-описателя, Elm-сессий.

## Фреймворки: примитивы и на чём держится композиция

### Giraffe (и Suave, откуда идёт идея)

- `HttpFunc = HttpContext -> Task<HttpContext option>`; `HttpHandler = HttpFunc -> HttpContext -> Task<HttpContext option>`.
  Обработчик = функция «следующий → контекст → результат».
- Три исхода: **Continue** (вызвать `next ctx`), **Return** (`Some ctx` без вызова `next` — ответ дан, стоп),
  **Skip** (`None` — не мой запрос, пусть другой).
- `compose` / `>=>`: `(h1 >=> h2) next = h1 (h2 next)` — цепочка как композиция продолжений. Левоассоциативна;
  «железная дорога» Скотта Влашина.
- `choose [h1; h2; …]`: первый не-`None`. `warbler` — повторное вычисление обработчика на запрос (против
  разового построения).
- Маршруты — тоже обработчики-фильтры: `route "/x"`, `routef "/p/%s/%i" f` (разбор формата в кортеж),
  `subRoute "/api"` (отрезает префикс и продолжает), `routeCi`, `routeStartsWith`; методы — `GET`, `POST`
  (фильтры по глаголу); `routex` — регулярное выражение.
- Ответ — обработчики-«писатели»: `setStatusCode`, `setHttpHeader`, `text`, `json`, `htmlView`,
  `redirectTo`, `negotiate`; `Successful.OK`, `RequestErrors.NOT_FOUND`, `ServerErrors.…` — готовые пары
  «код + тело».
- Данные запроса: `ctx.BindJsonAsync`, `TryGetQueryStringValue`, `BindFormAsync`, `GetService<T>()` (внедрение).
- Эндпоинты и `TokenRouter` — вариант «таблица/дерево вместо линейного `choose`» ради скорости.

### Oxpecker

- Тот же Giraffe, но: **обработчик = `HttpContext -> Task`** (без `option` и без продолжения), цепочки — через
  «middleware эндпоинта» (`configureEndpoint`), а маршрутизация отдана таблице эндпоинтов ASP.NET Core
  (`GET [ route "/x" handler; routef "/p/{%s}" f ]`). Причина: Giraffe-цепочка с `option` аллоцирует и медленнее
  (по README — «optimized core types, simplified handler logic»).
- Урок для нас: **маршрут (таблица, выбор один раз) отделён от цепочки (звенья вокруг выбранного обработчика)**;
  отказа-пропуска нет, выбор решён таблицей. Сильное упрощение и для нас.
- `Oxpecker.ViewEngine` — HTML как вызовы вложенных функций; `Oxpecker.Htmx` — атрибуты htmx; `Oxpecker.Solid` — клиент.

### Saturn (по документации)

- Слой MVC поверх Giraffe: CE `application { use_router …; url …; use_static … }`, `router { pipe_through …;
  get "/" h; forward "/api" apiRouter }`, `controller { index/show/create/update/delete/edit/add … }`.
- `pipeline` = именованная цепочка обработчиков (`plug`), подключаемая к ветке маршрутов (`pipe_through`) —
  прямое заимствование из Phoenix. Контроллер = набор по соглашению имён (REST-ресурс).
- Урок: **именованные пайплайны** на группу маршрутов (браузер / api / sse) и **ресурс как таблица действий**.

### Falco

- Обработчик = `HttpContext -> Task` (как в Oxpecker); маршрутизация — **список** `get "/p/{id}" handler`
  (`all` / `any`, группы), без `choose`.
- Модули-«словари» без вложенных комбинаторов: `Request.getRoute`, `getQuery`, `getForm`, `getJson`, `Response.ofPlainText`,
  `ofHtml`, `ofJson`, `redirectTemporarily`, `withStatusCode`, `withHeaders`. Разбор параметров — в `RouteValues`.
- `Falco.Markup`: HTML как значения `Elem.div [ Attr.class' "x" ] [ Text.raw "…" ]` — «разметка = дерево
  данных», выводится одним проходом в буфер.
- Урок: **ответ — значение/описатель, пишется в соединение одним вызовом**; запрос читается явными
  `Request.*`, без магии привязки моделей.

### WebSharper

- Серверная часть — **sitelets**: `Sitelet` = двусторонняя связь «значение ↔ URL» (тип-сумма `EndPoint`
  разбирается из пути и печатается обратно), `Content.Page`. Маршрут — тип, ссылки строятся без строк.
- UI.Next: `Var<'T>` (изменяемая ячейка), `View<'T>` (производный, ленивый, обновляемый), `V (…)` / `Doc.BindView`,
  `Doc` (узел вида), `Attr`; **реактивный граф** обновляет только зависшие от `Var` узлы DOM. Клиентский код
  компилируется в JS (`[<JavaScript>]`), RPC — `[<Rpc>]` (вызов серверной функции из клиента).
- Урок: **обратная печать маршрута** (URL строится из описателя) и **точечное обновление по зависимостям**
  (у нас — охраны и привязки формы BB, `Dialog.Update` только по изменившимся полям). Сам граф `Var/View` на
  замыканиях — не берём.

### Fable / Elmish (MVU)

- `Program.mkProgram init update view`; `init: args -> Model * Cmd<Msg>`; `update: Msg -> Model -> Model *
  Cmd<Msg>`; `view: Model -> Dispatch<Msg> -> ViewTree`.
- `Cmd<'Msg>` = список эффектов (функций `dispatch -> unit`): `Cmd.ofMsg`, `Cmd.ofEffect`, `Cmd.OfAsync.perform`
  (асинхронная работа → результат как `Msg`), `Cmd.map`, `Cmd.batch`. Эффект не выполняется в `update` —
  только описывается; результат возвращается сообщением.
- `Sub` (`Program.withSubscription`): подписка на внешний источник (таймер, событие), с идентификатором
  и отпиской при смене модели.
- Цикл: очередь сообщений → `update` → новая модель → `view` → дифф → эффекты. Состояние неизменяемо, update чистый.
- Урок: **update чист и не ждёт**, весь ввод-вывод — исходящие сообщения; это и есть модель акторов.

### Bolero

- Elmish на Blazor/WebAssembly; **`Template`** (HTML-шаблон с дырами `${…}`, проверяется типами при компиляции),
  **`Router`** на `[<EndPoint "/x/{id}">]` (тип-сумма ↔ URL, как sitelets), **remoting** — интерфейс-описание
  сервера (запись функций), клиент получает прокси; `Bolero.Server` — режим «интерактивный сервер»
  (состояние компонента на сервере, DOM-дифф по SignalR/WebSocket) — то есть LiveView в Blazor.
- Урок: **Blazor Server = сессия на сервере, дифф по сокету** — точная параллель нашей цели; шаблон с типизированными
  дырами = форма BB с привязками.

### Feliz (и Fable.Lit)

- `Html.div [ prop.className "x"; prop.children [ … ] ]` — HTML как вложенные списки свойств-значений
  (React-элементы); хуки `React.useState/useEffect`; Lit — шаблонные литералы.
- Урок почти только по разметке: **view = функция «модель → дерево данных»**; для нас дерево заменяется записью-описателем
  формы (`Controls`) или шаблоном; генерация JS-клиента нам не нужна (htmx или свой минимальный клиент).

## Таблица: примитив F# → Component Pascal без замыканий и без выделений в горячем пути

| Примитив F# | Выражение в CP |
|---|---|
| `HttpContext` | `WebServer.Conn` (уже есть) + запись `Req` (метод, путь, запрос, заголовки — смещения в буфере соединения, не копии строк) |
| `HttpHandler = next -> ctx -> result` | абстрактная запись `Step` с методом `Run(IN c: Ctx; OUT r: INTEGER)`; расширение — конкретный обработчик (`Serve` в `WebServer.Handler` — частный случай) |
| `HttpFunc` / `next` | индекс следующего звена: `c.next`; `Next(c)` = `chain[c.at+1].Run`; замыкания нет, «следующий» — число |
| `>=>` / `compose` | массив звеньев `Chain = ARRAY n OF POINTER TO Step`, заполняется при сборке (`Add`); вызов — цикл по индексам |
| Continue / Return / Skip | код возврата: `next` (идём дальше), `done` (ответ дан, остановка), `skip` (не моё, следующий маршрут) |
| `choose [..]` | массив маршрутов, обход до первого не-`skip`; или таблица (метод, шаблон) → один выбор |
| `route "/p"` | запись `Route` со статическим шаблоном; сравнение по смещениям без `String` |
| `routef "/p/%s/%i"` | шаблон с сегментами `{s}`/`{i}`; разбор в **запись `Params`** фиксированной длины (`n`, `name[i]`, `beg[i]`, `len[i]` — смещения в пути, числа — `LONGINT`); тип сегмента проверяется при сборке таблицы |
| `subRoute "/api"` | звено сдвигает `c.base` (смещение начала неразобранного пути) и продолжает; при возврате `skip` сдвиг откатывается |
| `GET`/`POST` | поле `method` записи `Route` (множество флагов) |
| `warbler` | не нужен: звено не фиксирует значения при сборке, читает всё из `Ctx` |
| `setHttpHeader`/`setStatusCode` | `Ctx.AddHeader`, `Ctx.status` (поля в записи; заголовки пишутся в буфер ответа) |
| `text`/`json`/`htmlView` | запись-описатель `Reply` (код, тип, тело: `IN ARRAY OF` или `Source`) + `c.Send(IN r: Reply)` одним вызовом; `WebServer.Conn.ReplyStr/Reply` — существующая основа |
| `Successful.OK`, `RequestErrors.NOT_FOUND` | процедуры-константы `Ok`, `NotFound` заполняют `Reply` (OUT), не создавая объектов |
| `negotiate` | звено, читающее `Accept` и выбирающее шаблон/сериализатор по таблице |
| `BindJsonAsync` / `BindForm` | разбор в запись пользователя через `Meta` (запись типа известна, поля по именам) — `WebJson` уже есть; результат — `OUT`-запись в буфере соединения |
| внедрение `GetService<T>` | не нужно: «сервис» = ссылка в записи звена, заданная при сборке |
| Middleware ASP.NET (`use`) | звено `Step` в начале цепочки (лог, auth, CORS, сжатие) |
| Saturn `pipeline` / `pipe_through` | именованный массив звеньев `Chain`, префикс для группы маршрутов; склейка = копирование индексов при сборке |
| Saturn `controller` | запись-ресурс: набор из 7 методов (`Index`, `Show`, `Create` …) → 7 строк таблицы при регистрации |
| Sitelet / Bolero `EndPoint` (URL ↔ значение) | запись-вариант `EndPoint` (`WITH`) + пара `Parse(IN path; OUT e)` / `Print(IN e; OUT path)`; ссылки строятся из записи, не строкой |
| Falco.Markup / Oxpecker.ViewEngine / Feliz | **не** дерево объектов: прямая запись в буфер ответа процедурами `Open`/`Attr`/`Text`/`Close` (поток событий), либо шаблон с дырами, разобранный при сборке в массив «кусок текста / дыра №k» |
| `Var<'T>` / `View<'T>` | поле записи-модели + **маска изменённых полей** (`changed: SET`); `View` = процедура охраны/привязки, зависящая от номера поля; перерасчёт — по маске |
| Elmish `Model` | запись состояния сессии (`TYPE Model = RECORD … END`), неизменяемость не нужна — актор владеет ей единолично |
| `Msg` | письмо `ActorV.Msg` без указателей (запись-вариант; расширения — виды событий) |
| `update msg model` | метод актора `Receive(IN m: Msg)`, разбор вида письма через `WITH`; возврат — новое состояние в той же записи + набор `Cmd` в OUT-записи |
| `Cmd<Msg>` (список) | запись `Cmds` фиксированной ёмкости (`n`, `k[i]`, `a[i]`): вид эффекта + параметры; пустой — `n = 0`; `Cmd.batch` = дописывание |
| `Cmd.ofMsg` | `Tell(self, m)` — письмо себе |
| `Cmd.OfAsync.perform` | исходящее письмо исполнителю эффекта (актор «БД», «HTTP-клиент»); ответ приходит письмом `Msg`, ожидания в обработчике нет (в ядре — запрос без ожидания, см. `docs/zero-alloc-examples.md`) |
| `Sub` | подписка = запись `Sub` (источник, ключ); `Subscribe` на источник (`ActorVStream`/`Hub`) при `init` и при смене модели; доставка — письмом `Msg`; отписка — по ключу |
| `view model dispatch` | процедура `View(IN m: Model; IN prev: Model; OUT d: Diff)` или привязки формы BB; результат — дифф, а не дерево |
| `dispatch` на клиенте | событие браузера (`click`, `input`) → HTTP POST / кадр WS → письмо сессии; клиент отдаёт только «поле №k = значение» |
| виртуальный DOM | **дифф по номеру поля** (из маски изменённых) + кусок HTML/JSON для замены; без дерева на сервере |
| remoting / `[<Rpc>]` | не нужен: «вызов» = письмо актору; прокси на клиенте — нет |

Общее правило: всё, что в F# — замыкание или объект-значение, у нас — **запись + индекс + число**, а «каждый
запрос новый объект» заменяется записью в буфере соединения/сессии, переиспользуемой от запроса к запросу.

## Что берём

**Маршруты.** Таблица записей `Route` (метод, шаблон, звено) как в Oxpecker/Falco/Saturn, а не вложенный `choose`:
выбор один раз, без пропуска-«skip» по цепочке. Из Giraffe — `subRoute` (группа с префиксом) и шаблоны с типом
сегмента; из WebSharper/Bolero — обратная печать (`Print`) вместо строк в ссылках. Параметры — запись `Params`
со смещениями. Сопоставление шаблонов — один раз при старте в простое дерево по сегментам (быстрее линейного обхода).

**Цепочка обработчиков.** Из Giraffe — три исхода (`next`/`done`/`skip`) и `>=>` как сборка массива звеньев;
из Saturn — именованные пайплайны на группу маршрутов (`browser`, `api`, `sse`); из ASP.NET — middleware как звенья в
начале. Продолжение — индекс; пропуск `skip` оставляем только внутри группы (маршруты с одним шаблоном и
разными охранами), для остального — выбор таблицей. Идея `Step` совпадает с `Seq.Pred/Mapper`: тип записи
+ метод + сборка вызовами (`Chain.Add(s, step)`), ошибки сборки — в `res`, как в `ActorSeq`.

**Ответ.** Запись-описатель `Reply` и модуль готовых заполнителей (`Ok`, `Json`, `Html`, `Redirect`, `NotFound`,
`Stream`) — как `Response.*` Falco и `Successful.*` Giraffe; одно место записи в соединение (`Conn.Send`).
Разметка — прямой потоковый вывод в буфер (идея Falco.Markup без дерева).

**Elm-сессии на акторах.** Сессия = `ActorV` с записью `Model`; `Msg` = письмо; `update` = обработка письма;
`Cmd` = запись исходящих эффектов, которые рантайм превращает в письма (БД, HTTP-клиент, таймер, письмо себе);
`Sub` = подписка на `Hub`/поток, доставка письмом; `view` = дифф по маске изменённых полей, уходит по SSE/WS
через `Conn`. Один актор — одна сессия: события по очереди без блокировок, сессии параллельно. Выход из
сессии — закрытие соединения → письмо `Closed` → отписка. Это совпадает с уточнением 02.12 (LiveView/Elm на акторах).
Форма BB — один из способов построить `view` и привязки (`@.name`, `@.Ok`).

## Что не берём и почему

| Что | Почему |
|---|---|
| Вложенные замыкания и `>=>` как оператор | в CP нет замыканий; оператора нет; смысл (порядок звеньев) сохраняется массивом |
| `Task<option>` и `async/task` CE | нужны для ожидания внутри обработчика; у нас ожидание — отложенный ответ (`Conn.Defer`) и письмо-результат |
| Computation expressions Saturn (`application`, `router`, `controller`) | синтаксис не переносится; по сути — декларативные таблицы, которые мы собираем вызовами `Add` |
| Внедрение зависимостей по типу (`GetService`) | рефлексия и контейнер; у нас ссылка в записи звена, заданная при сборке |
| Привязка модели через рефлексию на каждый запрос | аллоцирует; берём `Meta`-привязку один раз и запись-приёмник |
| Дерево разметки как объекты (Feliz, ViewEngine, Markup) | аллокация на каждое отображение; потоковая запись в буфер или шаблон с дырами |
| Реактивный граф `Var/View` | замыкания, подписки-объекты, управление временем жизни; заменяем маской изменённых полей и охранами |
| Виртуальный DOM и дифф деревьев на сервере | память на сессию × число сессий; дифф по номерам полей |
| Компиляция F# → JS, RPC-прокси (Fable, WebSharper, Bolero) | клиентский язык у нас htmx / минимальный JS; «RPC» = письмо актору |
| Эффекты как значения высшего порядка (`Cmd.map`, вложенные программы) | нужны для компонуемости клиентских программ; у нас компоненты — отдельные акторы-сессии |
| Тип-сумма маршрутов на компиляторе (Bolero `EndPoint`, Falco.UnionRoutes) | компилятор CP не даёт сопоставления с проверкой полноты; делаем запись-вариант + `WITH` и тест на полноту |
| Неизменяемое состояние (`{ model with …}`) | копия записи на сообщение; актор владеет записью и мутирует её, маска изменённого заменяет сравнение |

## Наброски интерфейсов (не реализация)

### 1. `WebChain` — цепочка, маршруты, параметры

```
MODULE WebChain;
	CONST next* = 0; done* = 1; skip* = 2;	(* исход звена *)
	TYPE
		Params* = RECORD n*: INTEGER; beg*, len*: ARRAY 8 OF INTEGER END;	(* смещения в пути, не копии *)
		Ctx* = RECORD
			conn*: WebServer.Conn;
			at*: INTEGER;			(* индекс текущего звена *)
			base*: INTEGER;		(* смещение неразобранной части пути *)
			par*: Params;
			ses*: ANYPTR			(* сессия / состояние звеньев *)
		END;
		Step* = POINTER TO ABSTRACT RECORD END;
		Chain* = RECORD n: INTEGER; s: ARRAY 32 OF Step END;
		Table* = RECORD ... END;	(* маршруты: метод, шаблон, цепочка, обработчик *)
	PROCEDURE (s: Step) Run* (VAR c: Ctx): INTEGER, NEW, ABSTRACT;
	PROCEDURE (VAR c: Ctx) Next* (): INTEGER, NEW;	(* звено вызывает следующее: индекс +1 *)
	PROCEDURE Add* (VAR ch: Chain; s: Step; OUT res: INTEGER);	(* сборка: >=> *)
	PROCEDURE Route* (VAR t: Table; method: SET; IN pattern: ARRAY OF CHAR;
		IN pipe: Chain; h: Step; OUT res: INTEGER);	(* "/user/{id:i}/orders/{n:s}" *)
	PROCEDURE Group* (VAR t: Table; IN prefix: ARRAY OF CHAR; IN pipe: Chain);	(* subRoute + pipe_through *)
	PROCEDURE Serve* (IN t: Table; c: WebServer.Conn);	(* выбор и обход; Handler из WebServer *)
	PROCEDURE (IN p: Params) Int* (IN c: Ctx; i: INTEGER; OUT v: LONGINT; OUT ok: BOOLEAN), NEW;
	PROCEDURE (IN p: Params) Str* (IN c: Ctx; i: INTEGER; OUT s: ARRAY OF CHAR), NEW;
END WebChain.
```

Вопросы: максимум звеньев и сегментов — константы или параметр сборки; `skip` разрешён только внутри
группы или везде; общий путь `Print` (URL из `EndPoint`) — в этом модуле или отдельном.

### 2. `WebReply` — модель ответа

```
MODULE WebReply;
	TYPE
		Reply* = RECORD
			status*: INTEGER; ctype*: ARRAY 64 OF SHORTCHAR;
			hdr*: ARRAY 8 OF Header;	(* имя/значение, смещения в буфере ответа *)
			body*: ARRAY OF BYTE (* или Source для потока *)
		END;
	PROCEDURE Ok* (OUT r: Reply);  PROCEDURE NotFound* (OUT r: Reply);
	PROCEDURE Text* (OUT r: Reply; IN s: ARRAY OF SHORTCHAR);
	PROCEDURE Json* (OUT r: Reply; IN v: ANYREC);	(* через Meta, WebJson *)
	PROCEDURE Redirect* (OUT r: Reply; IN url: ARRAY OF SHORTCHAR);
	PROCEDURE Stream* (OUT r: Reply; src: WebServer.Source);	(* ответ по частям *)
	PROCEDURE Send* (c: WebServer.Conn; IN r: Reply);	(* единственная запись в соединение *)
	(* разметка: потоковый вывод в буфер — Open/Attr/Text/Close, без дерева *)
	PROCEDURE (VAR w: Html) Open* (IN tag: ARRAY OF SHORTCHAR), NEW;  (* + Attr, Text, Close *)
END WebReply.
```

### 3. `WebElm` — сессия-актор (MVU)

```
MODULE WebElm;
	IMPORT ActorV, WebServer;
	CONST maxCmd = 8;
	TYPE
		Model* = ABSTRACT RECORD changed*: SET END;	(* пользователь расширяет; маска изменённых полей *)
		Msg* = RECORD (ActorV.Msg) kind*, field*: INTEGER END;	(* Input / Click / Tick / Closed / Result *)
		Cmds* = RECORD n*: INTEGER; k*: ARRAY maxCmd OF INTEGER; a*: ARRAY maxCmd OF LONGINT END;
		Sub* = RECORD source*: INTEGER; key*: LONGINT END;
		Diff* = RECORD n*: INTEGER; field*: ARRAY 32 OF INTEGER; (* + куски значений во внутреннем буфере *) END;
		Program* = POINTER TO ABSTRACT RECORD END;	(* пишет прикладной модуль *)
	PROCEDURE (p: Program) Init* (OUT m: Model; OUT cmd: Cmds; OUT subs: ARRAY OF Sub), NEW, ABSTRACT;
	PROCEDURE (p: Program) Update* (VAR m: Model; IN msg: Msg; OUT cmd: Cmds), NEW, ABSTRACT;	(* письмо -> модель *)
	PROCEDURE (p: Program) View* (IN m: Model; OUT d: Diff), NEW, ABSTRACT;	(* по m.changed *)
	PROCEDURE (p: Program) Subscribe* (IN m: Model; OUT subs: ARRAY OF Sub), NEW, EMPTY;	(* пересчёт Sub *)
	PROCEDURE Open* (p: Program; c: WebServer.Conn; OUT s: ActorV.Id);	(* создаёт актор сессии, привязывает SSE/WS *)
	PROCEDURE Run* (IN cmd: Cmds; self: ActorV.Id);	(* Cmd -> письма и эффекты (Tell) *)
END WebElm.
```

Вопросы: достаточно ли `Cmds` с видом и числом (параметры-строки — через общий буфер сессии); как
ассоциировать результат эффекта с письмом (`key` запроса); нужен ли `Model` абстрактным или параметром
типа через `Meta`; одна ли форма BB даёт `View` или это второй `Program` (`WebForm`).

## Что осталось выяснить (вопросы владельцу)

1. Порядок: сначала цепочка и маршруты (1) и ответ (2), а Elm-сессия (3) после, или наоборот (если главная цель — живые панели).
2. `skip` — только внутри группы маршрутов (рекомендация) или как у Giraffe везде.
3. Разметка: потоковый вывод в буфер (рекомендация) или шаблоны с дырами (ближе к форме BB).
4. Нужна ли обратная печать маршрутов (`EndPoint`) в первой версии или после.
5. Запрос без ожидания из обработчика (`Cmd` к БД) — зависит от нерешённого вопроса `docs/zero-alloc-examples.md`;
   до него — `Defer` + письмо результата.
6. Исходники Saturn, WebSharper, Bolero, Feliz не клонировались; нужна ли проверка по коду перед дизайном.

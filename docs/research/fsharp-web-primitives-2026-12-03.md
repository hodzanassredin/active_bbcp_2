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
(basics) — по документации, 03.12. Giraffe (`Core.fs`) и Oxpecker частично сверены по коду. Saturn, WebSharper (ui/forms/core), Bolero, Feliz (+UseElmish), Fable.Form,
Elmish.Bridge, AsyncRx, AsyncSeq — **сверены по исходникам** 03.12 (клонированы `--depth 1` в `/tmp/claude-1000/fsweb`,
не собирались и не запускались; ссылки `файл:строка` — на коммиты, указанные в заголовках разделов).
Fable.Reaction и Feliz.UseElmish как отдельный репозиторий не клонировались (Fable.Reaction — клон не удался, его роль закрыла AsyncRx;
UseElmish взят из каталога `Feliz/src`).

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

### Saturn (сверено по исходникам, `Saturn` 4ae4d61)

- Тонкий слой над Giraffe: все CE — построители, собирающие `HttpHandler` через `>=>`. Pipeline:
  `PipelineBuilder.Plug(state, plug) = state >=> plug` (`src/Saturn/Pipelines.fs:37-38`), т.е. именованный
  pipeline = одна свёрнутая композиция, массива звеньев нет.
- Router: `RouterBuilder.Run` (`Router.fs:105`) собирает список обработчиков `gets/posts/… @ forwards @ notFound`
  (`Router.fs:186-240`), собранный в `choose`; pipelines группы навешиваются как префикс:
  `(succeed |> List.foldBack (fun e acc -> acc >=> e) state.Pipelines) >=> lst` (`Router.fs:241-245`).
  `pipe_through` (`Router.fs:310`) и `forward` (`Router.fs:301`) — то же, что наша «группа с цепочкой».
  Параллельно ведётся `SiteMap` (`Router.fs:246-247`) — карта маршрутов для ссылок (`Links.fs`).
- Controller — набор `CustomOperation` по REST: `index/show/add/edit/create/update/patch/delete/delete_all`
  (`Controller.fs:112-152`), `subController` (`:177`), `plug` (`:182`); внутри всё равно `choose` по глаголам.
- Channels — WebSocket-топики: `IChannel = Join / HandleMessage / Terminate` (`Channels.fs:46-49`);
  `ISocketHub.SendMessageToClients path topic payload` и `SendMessageToClient` (`:53-55`); хаб держит
  словарь сокетов по пути (`:58-59`). Ввод — строка JSON с топиком, вещание — публикация по пути.
- Вывод для нас: pipeline-как-значение и «группа = префикс цепочки» берём (массив индексов, не свёртка);
  линейный `choose` Saturn — как раз то, от чего уходим (решение 2). Каналы = наш `Hub` + `WsActor`.
### Falco

- Обработчик = `HttpContext -> Task` (как в Oxpecker); маршрутизация — **список** `get "/p/{id}" handler`
  (`all` / `any`, группы), без `choose`.
- Модули-«словари» без вложенных комбинаторов: `Request.getRoute`, `getQuery`, `getForm`, `getJson`, `Response.ofPlainText`,
  `ofHtml`, `ofJson`, `redirectTemporarily`, `withStatusCode`, `withHeaders`. Разбор параметров — в `RouteValues`.
- `Falco.Markup`: HTML как значения `Elem.div [ Attr.class' "x" ] [ Text.raw "…" ]` — «разметка = дерево
  данных», выводится одним проходом в буфер.
- Урок: **ответ — значение/описатель, пишется в соединение одним вызовом**; запрос читается явными
  `Request.*`, без магии привязки моделей.

### WebSharper (сверено по исходникам: `ui` 3eddd06, `forms` 2994a68, `core` 5820947)

- `View<'T>` — `V observe` над снимками `Snap` (`ui/WebSharper.UI/Reactive.fs:190-231`): `View.Map` (`:231`),
  `Map2` (`:243`), `MapAsync` (`:262`), `SnapshotOn` (`:291`), `Join`/`Bind` (`:387-391`). `Snap` — автомат
  `Waiting → Ready → Obsolete` (`Snap.fs:43-45`, `MarkObsolete`/`MarkReady` `:167-170`): подписчики получают
  «устарело» и перечитывают значение. Это граф замыканий; берём только идею «устарело + перечитать по маске».
- `Var` + `Doc.BindLens`/`BindListModelLens` (`Doc.Client.fs:187-200`) — привязка списка по ключу; у нас
  «привязка по индексу поля».
- Формы: `WebSharper.Forms/Forms.fs` — см. «Комбинаторы форм» (аппликативная сборка `Apply`, `Dependent`).
- Sitelets/Router: двусторонняя связь значение ↔ URL (`Router.fs`, `Routing.fs` в `ui`) — основание решения 4.
  Серверный `Rpc` и компиляция в JS в `core` не берём.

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

### Bolero (сверено по исходникам, `Bolero` b138eda)

- Router: запись `Router<'ep,'model,'msg>` с полями `getEndPoint/getRoute/setRoute/makeMessage/notFound`
  (`src/Bolero/Router.fs:74-90`), `Link(endpoint)` печатает URL (`:92`) — **двусторонняя таблица записью-
  описателем**, не рефлексией на каждый запрос (рефлексия только при построении из типа-суммы). Прямая модель
  для решения 4: `Parse(IN path; OUT e)` / `Print(IN e; OUT path)`.
- Elm-цикл: `ProgramComponent.View : model -> dispatch -> Node` (`Components.fs:94`), `Cmd.OfAuthorized.*`/`Cmd.OfAsync`
  (`Cmd.fs:52-85`) — `Cmd` = обёртка над `Async` + два `Msg` (успех/ошибка): ровно «письмо с номером и тайм-аутом».
- Узлы: `Node(fun _ tb i -> …)` (`Node.fs:88`) — замыкание, пишущее в `RenderTreeBuilder` (поток событий
  `Open/Attr/Text/Close`) — подтверждает решение 3: нижний слой — потоковая запись, не дерево значений.
- Шаблоны: провайдер типов (`Bolero.Templating.Provider/CodeGen.fs:43-47`) делает типы дыр: `String`, `Html`,
  `Event`, `DataBinding`, `Attribute` — дыра = номер + вид; привязка данных = пара (значение, обработчик
  изменения). Это и есть образец для «шаблона с дырами/привязками».
- Remoting: `IRemoteService` с `BasePath` (`Remoting.fs:41-51`) — интерфейс-запись функций, прокси на клиенте;
  у нас — письмо актору, не берём.

### Feliz и Feliz.UseElmish (сверено по исходникам, `Feliz`)

- Feliz — тонкие обёртки `createElement` над React (`src/Feliz/Svg.fs:11-15` и аналоги): элемент = значение
  React, view = функция «модель → дерево». Для нас — только как идея.
- `Feliz.UseElmish` (`src/Feliz.UseElmish/UseElmish.fs`): запускает Elmish-программу внутри хука; список
  `trackedSubscriptionDisposables` (`:32`) и `mapSubscription` (`:153`) — подписки `Sub` отслеживаются
  и освобождаются при смене модели/размонтировании (`:109`). Подтверждает схему «Sub = ключ + отписка по ключу».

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

## Комбинаторы форм (сверено по исходникам 03.12)

Читано: Fable.Form (`packages/Fable.Form/Base.fs`, `packages/Fable.Form.Simple/Form.fs`, 176e89c),
WebSharper.Forms (`WebSharper.Forms/Forms.fs`, 2994a68).

### Что в них есть

**Fable.Form.** `Form<'Values,'Output,'Field> = Form of ('Values -> FilledForm<…>)` (`Base.fs:32`) — форма это
функция «значения → заполненная форма»; `FilledForm = { Fields: FilledField list; Result: Result<'Output,
errors>; IsEmpty }` (`:21-25`), `FilledField = { State; Error; IsDisabled; IsReadOnly }` (`:8-13`).
- Поле описывается записью `FieldConfig` (`:38-62`): `Parser: Input -> Result<Output,string>`, `Value: Values ->
  Input` (чтение из модели), `Update: Input -> Values -> Values` (запись в модель), `Error: Values -> string
  option` (внешняя, серверная ошибка), `Attributes` (подпись, подсказка — для вида). Это **описатель из пяти
  частей: разбор, чтение, запись, внешняя ошибка, атрибуты вида**.
- `Base.field` (`:405-460`): `requiredParser` (пусто → `RequiredFieldIsEmpty`, иначе `Parser`) + внешняя ошибка;
  `build` превращает конфиг в «поле вида» — **описание формы не знает рендера**, вид подставляется параметром
  `'Field` (Bulma/Sutil/React в отдельных пакетах `Fable.Form.Simple.*`).
- `succeed` (`Form.fs:33`), `append` (`:66`) — **аппликативная сборка**: `succeed Ctor |> append f1 |> append f2`;
  результат `Ok fn`/`Error` склеивается, ошибки копятся все (`Base.fs:225-262`), поля — конкатенация списков.
- `andThen` (`Form.fs:190`, `Base.fs:~270-285`) — **зависимые поля**: `child output` строит следующую форму
  по уже разобранному значению, поля обеих конкатенируются; пока родитель не `Ok`, дочерние не строятся.
- `optional` (`:226`), `disable/disableIf/readOnly/readOnlyIf` (`:81-113`), `meta` (`:268`: форма по текущим
  значениям), `mapValues` (`:293`: линза во внешнюю модель), `list` (`:453`), `section`/`group` (`:507-529`).
- Валидация — поле за полем + результат всей формы; режим показа ошибок (`ErrorTracking`: `ShowAllErrors`,
  `ShowFieldError` — множество показанных полей) хранится **отдельно от значений**.

**WebSharper.Forms.** `Form = { id; view: View<Result<'T>>; render }` (`Forms.fs:314-319`), `Result = Success |
Failure of ErrorMessage list` (`:49-52`) с `Map/Apply/Bind` (`:60-93`). `Form.Apply` (`:391`) — `View.Map2
Result.Apply` + склейка `render`: та же аппликативная сборка. `Yield/YieldVar` (`:363-373`) — поле из значения
или `Var`. `Validation.Is/IsNotEmpty/IsMatch` (`:531-541`) — валидатор = предикат + сообщение, навешивается на
форму. `Dependent primary dependent` (`:499`) + `RenderDependent` (`:174`) — зависимая часть, строится из
результата первичной. `Many`/`ManyForm` (`:481-490`) — коллекция подформ. `WithSubmit`, `FlushErrors` (`:405,471`) —
показ ошибок только по нажатию. Вид — отдельной функцией `Render`/`Create view renderBuilder` (`:314-321`).

### Сопоставление с BlackBox

| Комбинатор | BlackBox (`Controls`, `Mod.var`, guard/notifier) |
|---|---|
| Поле = `Value`/`Update` (чтение/запись модели) | привязка `Mod.var`: поле контрола ↔ поле записи по имени/смещению |
| `Parser`/`Validation.Is` | `guard` (охрана: разрешено ли значение/кнопка) и `notifier` (реакция на изменение) |
| `Error` (внешняя ошибка) | текст ошибки, которую ставит актор после ответа БД (письмо, не отказ в поле) |
| `Attributes` / вид отдельно | `Controls`-ресурс формы (расположение, подписи) — уже отделён от кода |
| `disableIf`/`readOnlyIf` | `guard` на `Disabled`/`ReadOnly` |
| `andThen`/`Dependent` | охрана по списку «зависит от поля k» → перерасчёт только этих полей (`changed: SET`) |
| `mapValues` | вложенная запись/подформа: смещение базы привязки |
| `FilledForm.Result` (все ошибки копятся) | `Ok`-охрана: кнопка «Принять» открыта, когда нет ошибок; счётчик ошибок |

Различие: у BB описание и поведение связаны **по имени поля в записи** (`Mod.var`), у них — замыканиями
`Value/Update`. У нас имя/смещение поля определяет `Meta`, замыкание не нужно.

### Как ложится на CP без замыканий и выделений

1. **Форма = массив описателей полей** фиксированной ёмкости: `Field = RECORD id, kind, off: INTEGER` (смещение в
   записи модели, берётся через `Meta` один раз при сборке), `flags: SET` (required/disabled/readOnly),
   `dep0, dep1: INTEGER` (индексы зависимости), `val: Validator`. «Аппликативный `append`» = `Add(f, desc)` при сборке;
   «результат всей формы» = свёртка по индексам: Ok, если у всех полей нет ошибки.
2. **Валидатор = запись с методом** (как `Seq.Pred`): `Validator = POINTER TO ABSTRACT RECORD`,
   `Check(IN m: Model; i: INTEGER; OUT err: INTEGER)` — код ошибки, не строка; готовые `NotEmpty`, `Match`,
   `Range`, `Is(pred)`. Текст ошибки — из таблицы по коду (резерв: внешняя ошибка актора `SetError(i, code)`).
3. **Зависимость = индексы.** `dep` — «какие поля читает охрана/валидатор»: при изменении поля k пересчитываются
   только поля, у которых k в `dep` (маска `changed`, `WebSharper View.Map2` без графа). `andThen` (появление
   группы) = флаг `visible` на группе полей, который пересчитывает охрана родителя; формы не строятся заново.
4. **Вид отдельно**: `Form` (описатели) ничего не знает о HTML. Рендер — процедура `Render(IN f; IN m; VAR w: Html)`
   (потоковый вывод в буфер) либо шаблон с дырами «поле №k»; для BB-формы вид — её ресурс. Тот же `Form` может
   отдать JSON-описание (для htmx/клиента).
5. **Двусторонняя привязка** — «поле №k = значение» от клиента (письмо `Input{field,value}`) → `Update` по смещению
   в записи сессии → пересчёт зависимых → дифф по `changed` обратно. Запись пишется актором-владельцем, без копий.
6. **Режим показа ошибок** — отдельное множество `shown: SET` в сессии (как `ErrorTracking`): ошибки показываем по
   `blur`/`submit`, а не при первом вводе.
7. Не берём: произвольную вложенность `list`/`Many` и `mapValues`-линзы как замыкания: подформа = запись в
   записи с базовым смещением, список — массив записей с индексом (повторение полей `id` + номер строки).

### Набросок `WebForm` (не реализация)

```
MODULE WebForm;
	CONST maxField = 32; ok* = 0; empty* = 1; invalid* = 2; external* = 3;	(* коды ошибок поля *)
		required* = 0; disabled* = 1; readOnly* = 2; visible* = 3;		(* флаги поля *)
	TYPE
		Validator* = POINTER TO ABSTRACT RECORD END;
		Field* = RECORD
			kind*, off*, len*: INTEGER;		(* вид и смещение/размер в записи модели (через Meta) *)
			flags*: SET; dep*: SET;			(* dep — номера полей, от которых зависит охрана/валидатор *)
			val*: Validator;				(* NIL — без проверки *)
			attr*: INTEGER					(* номер подписи/подсказки в таблице вида *)
		END;
		Form* = RECORD n*: INTEGER; f*: ARRAY maxField OF Field END;
		State* = RECORD			(* живёт в сессии-акторе рядом с моделью *)
			changed*, shown*, bad*: SET;	(* изменено / показывать ошибку / поле с ошибкой *)
			err*: ARRAY maxField OF INTEGER;
			okAll*: BOOLEAN			(* результат формы: нет ошибок *)
		END;
	PROCEDURE (v: Validator) Check* (IN m: ANYREC; IN f: Field; OUT err: INTEGER), NEW, ABSTRACT;
	PROCEDURE NotEmpty* (): Validator;  PROCEDURE Match* (IN re: ARRAY OF CHAR): Validator;
	PROCEDURE Range* (lo, hi: LONGINT): Validator;
	PROCEDURE Add* (VAR f: Form; IN name: ARRAY OF CHAR; kind: INTEGER; v: Validator; dep: SET; OUT i, res: INTEGER);
	PROCEDURE Group* (VAR f: Form; from, to: INTEGER; visibleWhen: INTEGER);	(* зависимая группа *)
	PROCEDURE Set* (IN f: Form; VAR m: ANYREC; VAR s: State; i: INTEGER; IN val: ARRAY OF CHAR; OUT res: INTEGER);
				(* письмо Input: запись по смещению, пересчёт зависимых, changed/bad/okAll *)
	PROCEDURE SetError* (VAR s: State; i, code: INTEGER);			(* внешняя ошибка актора *)
	PROCEDURE Revalidate* (IN f: Form; IN m: ANYREC; VAR s: State);	(* все поля; submit *)
	PROCEDURE Render* (IN f: Form; IN m: ANYREC; IN s: State; VAR w: WebReply.Html);	(* вид: поток в буфер *)
	PROCEDURE Diff* (IN f: Form; IN m: ANYREC; VAR s: State; OUT d: WebElm.Diff);	(* по changed, затем сброс *)
END WebForm.
```

Связь с планом «сессия = актор с записью формы, привязки `@.name`»: `@.name` разрешается в `Field.off` при
сборке (`Add`), `State` — поле записи сессии; `WebElm.Program.Update` вызывает `Set`/`Revalidate`, `View` — `Diff`.

## Комбинаторы стриминга (сверено по исходникам 03.12)

Читано: AsyncRx (`FSharp.Control.AsyncRx`/Fable.Reactive, 5b81742), AsyncSeq (3c5ea85), Oxpecker `WriteHtmlChunked`
(31689f4), Giraffe (41d0560), Saturn Channels, Elmish.Bridge (13d2d45), WebSharper `View`, Feliz.UseElmish.

### Что в них есть

- **AsyncRx** — push: `IAsyncObserver { OnNextAsync; OnErrorAsync; OnCompletedAsync }` и
  `IAsyncObservable { SubscribeAsync(observer) -> Async<IReactiveDisposable> }` (`src/Types.fs:8-14`);
  оператор = функция `AsyncStream<A,B> = Observable<A> -> Observable<B>` (`:21`). Операторы: `Filter.fs`,
  `Transform.fs` (map `:39`, switchLatest `:90`, flatMapLatest `:189`), `Combine.fs` (`combineLatest` `:159`, `withLatestFrom` `:228`), `AsyncObservable.fs` (merge `:122`),
  `Aggregate.fs`, scan (`AsyncObservable.fs:88`), `Timeshift.fs` (`debounce` `:74`, `throttle`, delay). **Таймерные
  операторы (`debounce`) внутри сами заводят актор-почтовый ящик** (`Actor.spawn`, `Timeshift.fs:83`) с
  номером поколения (`generation`) — отмена по сравнению поколений. `ActorInterop.fs` — стыковка с акторами.
  Обратного давления нет: `OnNextAsync` возвращает `Async<unit>` — «давление» только тем, что отправитель
  дожидается ответа.
- **AsyncSeq** — pull: `IAsyncSeqEnumerator { MoveNext : unit -> Async<'T option> }` (`AsyncSeq.fs:26`);
  `mapAsync` (`:1088`), `mapAsyncParallelThrottled` (`:1177`, ограничение параллелизма), `scan` (`:1754`),
  `zip` (`:2062`). Давление естественное: следующий элемент считается по запросу `MoveNext`.
  TaskSeq — то же на `Task`; `Oxpecker.WriteHtmlChunked(IAsyncEnumerable)` (`HttpContextExtensions.fs:339`) —
  ответ HTTP по частям из pull-последовательности с проверкой `RequestAborted` после каждого `MoveNext`.
- **Giraffe/Oxpecker**: SSE нет; запись по частям — `ctx.Response.Body/BodyWriter`; `Response.HasStarted`
  (`Core.fs:104`) — после начала ответа цепочка уходит в `final`.
- **Saturn Channels**: WebSocket-топики: `Join`, `HandleMessage`, `Terminate`, хаб `SendMessageToClients(path,
  topic, payload)` (`Channels.fs:46-55`).
- **Elmish.Bridge**: `ServerHub` — один `MailboxProcessor` (`Server/Library.fs:31-45`), сообщения `ServerBroadcast`,
  `ClientBroadcast`, `AddClient` (`:20-26`); серверный Elm-цикл на каждого клиента, `Msg` сервер↔клиент по
  WebSocket. То есть «сессия-актор + письма по сокету» — наш план, подтверждён.
- **Elmish `Sub`/`Cmd.OfAsync`** (Bolero `Cmd.fs:52-85`, UseElmish `:153`): подписка — функция `dispatch -> disposable`;
  у нас — письма и ключ.
- **WebSharper `View.Map/Map2/Join/SnapshotOn`** (`Reactive.fs:231-387`): производные значения с отменой
  («устарело»); `MapAsync` (`:262`) — результат позже, устаревший отбрасывается.

### Таблица: оператор → CP

| Оператор | Звено у нас |
|---|---|
| источник (`Observable.create`, `AsyncSeq.ofSeq`) | актор-источник: письма `Item` приёмнику; HTTP-вход — `Conn` → письмо |
| `map/filter/take/scan` | звено цепочки `ActorSeq`/`ActorRx` (запись + метод), без письма между звеньями |
| `merge` | `Flow.Connect` второго источника (`In` до 8 источников, `ActorFlow`) |
| `combineLatest/zip` | запись из последних значений `last[i]` + маска `have: SET`; выдача по маске |
| `debounce/throttle` | звено с **напоминанием** актора (`VR.Reminder`, `VW.Arm`) и номером поколения, как в AsyncRx |
| `switchLatest/flatMapLatest` | поле `gen` в записи; письмо результата со старым `gen` отбрасывается (то же, что `MapAsync`) |
| `bufferByCount/window` | `ActorVWindow` (`VW.Add/Due`) |
| подписка `Sub` | `VS.Subscribe(stream, me, pos)`/`Hub` + ключ; `Closed` → отписка; догоняние — `VS.Resume` |
| `Cmd.OfAsync` | письмо без ожидания с номером и тайм-аутом (решение 5); ответ — письмо `Result{key}` |
| обратное давление | `ActorFlow`: `Demand(n)`/кредит `Emit`; для вида — conflate (последнее значение выигрывает) |
| SSE/WS-вывод | приёмник-актор: `WebSse.Hub.Publish` / `WsActor`; `Heartbeat`; медленный клиент — кредит, не очередь |
| частичный ответ HTTP | `Source` + `Conn.BeginStream/StreamWrite` (есть) |

### Что у нас уже есть и чего не хватает

Есть: `ActorSeq` (pull-звенья), `ActorRx` (push внутри актора), `ActorFlow` (кредит), `ActorVStream` (подписчики,
журнал, догоняние), `ActorVWindow`, `WebSse.Hub` (`Publish`, `Heartbeat`), `WsServer/WsActor`. Не хватает:
(а) **моста «поток → соединение»** с кредитом: приёмник-актор SSE/WS, которому `Flow` даёт `Demand` по готовности
сокета; (б) операторов `Debounce/Throttle/SwitchLatest/CombineLatest` как звеньев (напоминание + `gen`);
(в) `Sub` как записи (источник, ключ) с пересчётом при смене модели; (г) запрос без ожидания (решение 5).

### Набросок `WebStream` (не реализация)

```
MODULE WebStream;
	CONST item* = 0; done* = 1; fail* = 2;
	TYPE
		Stage* = POINTER TO ABSTRACT RECORD END;	(* звено: запись + метод, как Seq.Mapper *)
		Chain* = RECORD n: INTEGER; s: ARRAY 16 OF Stage END;
		Sink* = POINTER TO ABSTRACT RECORD END;	(* приёмник: сокет/SSE/актор *)
		Sub* = RECORD source*: INTEGER; key*: LONGINT; pos*: LONGINT END;
	PROCEDURE (s: Stage) Push* (IN x: ANYREC; VAR out: Chain; at: INTEGER; OUT res: INTEGER), NEW, ABSTRACT;
	PROCEDURE (k: Sink) Offer* (IN x: ANYREC; OUT ok: BOOLEAN), NEW, ABSTRACT;	(* FALSE — нет кредита *)
	PROCEDURE Add* (VAR c: Chain; s: Stage; OUT res: INTEGER);	(* сборка цепочки *)
	PROCEDURE Map* (f: Mapper): Stage;  PROCEDURE Filter* (p: Pred): Stage;  PROCEDURE Scan* (...): Stage;
	PROCEDURE Debounce* (ms: INTEGER; reminder: INTEGER): Stage;	(* поколение + VR.Reminder *)
	PROCEDURE Throttle* (ms: INTEGER; reminder: INTEGER): Stage;
	PROCEDURE SwitchLatest* (): Stage;  PROCEDURE CombineLatest* (n: INTEGER): Stage;
	PROCEDURE Conflate* (): Stage;				(* обратное давление «последнее выигрывает» *)
	PROCEDURE ToSse* (c: WebServer.Conn; hub: WebSse.Hub): Sink;
	PROCEDURE ToWs* (c: WebServer.Conn): Sink;
	PROCEDURE Subscribe* (IN s: Sub; me: ActorV.Id; OUT ok: BOOLEAN);	(* VS/Hub; письмом *)
	PROCEDURE Unsubscribe* (IN s: Sub; me: ActorV.Id);
END WebStream.
```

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

## Решения владельца (решено 03.12)

1. Порядок: сначала `WebChain` + `WebReply`, потом `WebElm`. Перед `WebElm` — пачка отправлений внешней нити
   `ActorV` (явный режим `BeginBatch`/`EndBatch`/`Flush`).
2. `skip` — только внутри группы маршрутов; выбор маршрута — по таблице при старте.
3. Разметка: потоковый вывод в буфер как нижний слой + шаблоны с дырами/привязками поверх.
4. Обратная печать маршрутов — в первой версии (двусторонняя таблица `Parse`/`Print`).
5. Запрос без ожидания — в ядре `ActorV` (ответ письмом с номером, тайм-аут; это же `Cmd` для Elm);
   `Ask` в обработчике виртуального актора — трап.
6. Сверка по исходникам — сделана 03.12 (пометки в заголовках разделов); «по документации» осталось только у
   Falco, Elmish basics и общих описаний Giraffe/Oxpecker.

## Что осталось выяснить (вопросы владельцу)

1. `WebForm`: одна ли запись-описатель поля (вид + привязка + валидатор) или три отдельных массива
   (поля / валидаторы / вид)? Рекомендация: описатели полей отдельно, вид отдельно (см. «Комбинаторы форм»).
2. Зависимость полей: только «пересчёт охраны по индексам» (рекомендация) или ещё условное появление
   вложенных групп (аналог `Form.andThen` / `Dependent`)?
3. Обратное давление для SSE/WS-подписчика: кредит `Demand(n)` (`ActorFlow`) или «последнее значение выигрывает»
   (conflate) как умолчание для панелей? Рекомендация: conflate для вида, кредит для лент.
4. Дребезг/throttle: таймер — через напоминание актора (`VR.Reminder`, как `VW.Arm`), а не через поток-объект.
   Согласовать, что звенья `Debounce/Throttle` живут в `ActorSeq` как стадии с напоминанием.


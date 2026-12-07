# Web: сервер, маршруты, ответы

Руководство по подсистеме `Web` (ядро active). Интерфейсы `WebChain` и `WebReply` — слой 1 мини-фреймворка, не согласованы окончательно
и могут измениться (ADR 0092). `WebServer` (соединение — запись-автомат, ADR 0076), `WebSse`, `WebWsServer`, `WebStatic`, `WebTls` описаны в ADR и в
заголовках модулей.

Сжатие сообщений WebSocket (permessage-deflate, RFC 7692, ADR 0131): сервер — `Endpoint.SetDeflate(level, minLen, takeover)`, клиент —
`WebWsClient.OpenOpt` с `Options.deflate`; по умолчанию выключено; через h2 работает без настройки (заголовки CONNECT проходят как есть).

## 1. Что где

| Модуль | Назначение |
|---|---|
| `WebServer` | HTTP/1.1: `Server`, `Conn`, `Handler.Serve`, `Handle(префикс, методы, точно, обработчик)` |
| `WebChain` | таблица маршрутов, цепочка звеньев, группы, параметры пути, обратная печать |
| `WebReply` | ответ `Reply`, буфер тела `Body`, потоковая разметка `Html` и JSON `Json` |
| `ObxWebApp` | пример: `Obx/Docu/ru/WebApp.md` |

Сверху вниз: `WebChain` ─► `WebReply` ─► `WebServer` ─► сокет. `WebChain` подключается к серверу как обычный `Handler`
(`WebChain.Mount(srv, "/", table)`), остальные маршруты `srv.Handle` живут рядом: побеждает самый длинный префикс.

## 2. Быстрый старт

```
srv := WebServer.NewServer();
tab := WebChain.NewTable(); none.Init;
tab.Add(WebChain.root, {WebHttp.mGet}, "/users/{id:i}", "user", none, userStep, r, res);
WebChain.Mount(srv, "/", tab);
IF srv.Listen("127.0.0.1:8080") THEN END
```

Звено — запись с методом:

```
User = POINTER TO RECORD (WebChain.Step) END;

PROCEDURE (s: User) Run* (VAR c: WebChain.Ctx): INTEGER;
	VAR j: WebReply.Json; v: LONGINT;
BEGIN
	IF ~c.Int(0, v) THEN RETURN WebChain.skip END;
	c.rep.StartJson(200, j);
	j.BeginObj; j.Key("id"); j.Int(v); j.EndObj;
	RETURN WebChain.done
END Run;
```

## 3. Исход звена и цепочка

Звено возвращает одно из трёх:

- `next` — идём к следующему звену маршрута; после последнего «дальше» — 404 (никто не ответил);
- `done` — ответ в `c.rep` дан, цепочка кончена; `Dispatch` отправит его одним `Send`;
- `skip` — «не моё»: пробуется следующий подходящий маршрут **той же группы**; нет такого — 404.

`Step.After(VAR c)` (необязательный, по умолчанию пустой) зовётся после цепочки в обратном порядке для всех звеньев, что
запускались (даже при `skip`): журнал, замер времени. Ответ ещё не отправлен — можно дописать заголовок и прочесть `c.rep.status`.

Цепочка собирается при старте: `Chain.Init`, `Chain.Add(звено, res)` (до `maxSteps` = 16). Маршрут — звенья группы, затем
собственная цепочка маршрута, затем обработчик (последнее звено); всего не больше 32.

Развилка по условию — звено `Branch`: `WebChain.NewBranch(cond, yes, no)`, где `cond` — запись `Cond` с методом
`Test(IN c: Ctx): BOOLEAN`, а `yes`/`no` — цепочки. После выбранной цепочки результат её последнего звена становится исходом
`Branch`. `After` звеньев внутри `Branch` не вызывается.

## 4. Маршруты

Шаблон: `/` и сегменты через `/`; сегмент — литерал, `{имя:i}` (целое со знаком, до 18 цифр) или `{имя}` (непустая строка). Порядок
перебора в узле дерева: литералы, затем `{:i}`, затем `{}` — `/users/me` берёт литерал, `/users/42` — целое, `/users/bob` — строку.
Пустой сегмент, `//`, хвостовой `/` (кроме пути `/`), скобка внутри литерала — `badPattern`; повтор пути с пересекающимся
методом — `duplicate`. Метод — множество `{WebHttp.mGet, ...}` (`WebChain.anyMethod` — все).

Путь сопоставляется побайтно без раскодирования, строка запроса (`?`) в путь не входит. HEAD идёт в маршрут GET, если у пути нет
своего HEAD. Если путь есть, а метода нет — 405 с `Allow`.

`Table.SetNotFound(звено)` ставит страницу «не найдено» вместо текста по умолчанию.

### Группы

```
pipe.Init; pipe.Add(journal, res); pipe.Add(auth, res);
tab.Group("/api", pipe, g, res);
tab.Add(g, {WebHttp.mGet}, "/users/{id:i}", "user", none, userStep, r, res);   (* путь: /api/users/{id:i} *)
```

Группа — префикс плюс общая цепочка (именованный пайплайн). Группа `WebChain.root` — без префикса и без звеньев. Групп до 16.
`skip` не выходит из группы: маршрут `/s2/a/{s}` корня не будет опробован после `skip` маршрута группы `/s2`.

### Параметры

`Ctx.par` хранит смещения и длины в буфере входа соединения (`c.conn.w.in`): копий нет. Доступ:

- `c.Int(i, OUT v): BOOLEAN` — параметр `i` как `LONGINT`;
- `c.Str(i, OUT s): BOOLEAN` — строка, `%XX` раскодирован (FALSE — не влезло);
- `c.conn.w.in^`, `c.par.beg[i]`, `c.par.len[i]` — сырые байты (например, для `Html.TextBytes`);
- `c.Method()`, `c.Header(имя, OUT beg, len)`, `c.HeaderIs(имя, значение)`, `c.PathStart()`.

### Обратная печать

Маршрут называется при `Add` (имя `""` — без имени); `tab.Find(имя)` даёт номер, `Add` его возвращает.

```
a.Reset; a.Int(42);
c.Print(rUser, a, url, res);      (* /api/users/42 *)
a.Reset; a.Str("x y"); a.Int(7);
tab.Print(rFile, a, url, res);    (* /files/x%20y/7 *)
```

Параметры — в порядке шаблона; вид аргумента обязан совпасть с видом параметра (`badArg` иначе). Не влезло в `url` — `badArg` и пустая строка.

## 5. Ответ: WebReply

`Reply` — одна запись на запрос (в `Ctx.rep`). Методы:

| Метод | Действие |
|---|---|
| `Text(status, s)` | текст |
| `StartHtml(status, VAR h)`, `StartJson(status, VAR j)` | статус, тип, писатель в тело |
| `Redirect(status, url)` | `Location`, пустое тело |
| `Status(code, text)`, `NotFound`, `Ok` | короткие ответы |
| `Header(name, value)` | заголовок (до 4; имя до 23, значение до 159 знаков) |
| `Stream(status, ctype, len, src)` | тело из `WebServer.Source` |
| `Detach` | ответ даст обработчик позже (`c.conn.Defer`) |
| `Send(conn)` | единственная запись в соединение; `Dispatch` зовёт его сам |

Методы содержимого заменяют статус, тип и тело; заголовки остаются. `Clear` снимает всё.

**Разметка.** `Html`: `Open(тег)`, `Attr(имя, значение)`, `AttrInt`, `Text`, `TextBytes`, `Int`, `Raw`, `Leaf(тег)` (без закрывающего),
`Close`, `CloseAll`. `Attr` ставится сразу после `Open`/`Leaf`, до содержимого. `Text` и значения атрибутов экранируются; `Raw` — нет (только доверенный
текст). Закрывающий тег берёт имя из тела: стека строк нет.

**JSON.** `Json`: `BeginObj/EndObj`, `BeginArr/EndArr`, `Key`, `Str`, `StrBytes`, `Int`, `Bool`, `Null`. Запятые и экранирование ставит сам.

Тело — `Body` (растущий буфер; таблица заводит один на всех, он живёт между запросами; предел 64 МиБ, дальше 500).

## 6. Выделения и один поток

Всё, что на запрос, лежит на стеке (`Ctx`, `Reply`, `Probe`, `Params`) или в буферах, которые растут только пока не прогреты.
`Web_devChain.TestProcNoAllocationsInSteadyState` и `Web_devReply.…` считают `Kernel.AllocCount` вокруг сотен запросов через сокет:
0. Таблица строится до `Listen` и читается главной нитью сервера; звенья не должны хранить указатели на `Ctx` и `Reply`.

## 7. Тесты и порчи

`Web_devReply`, `Web_devChain`, `Obx_devWebApp` (в `tools/tests.txt`, на Windows — `tools/tests-win.txt`). `WebChain.mutations` и
`WebReply.mutations` — порчи для тестов (`mutSkipAnyGroup`, `mutLitPrefix`, `mutTextRaw` …); тест `TestMut…` включает порчу, строит таблицу заново и
проверяет, что сценарий краснеет. Замер: `tools/web-bench/chain.sh`, цифры — `docs/web-bench.md`.

## 8. WebElm: сессия в стиле Elm (ADR 0099)

Сессия браузера — актор `ActorV`; модель — запись без указателей, расширение `WebElm.Model`. Три метода: `Start` (init), `Update(self, m): BOOLEAN`
(`m` — `WebElm.Event`, `WebElm.Due` или письмо другого актора; TRUE — перерисовать) и `View(h)` (разметка `WebReply.Html`). Приложение:
`app := WebElm.NewApp(sample, "Название"); WebElm.Mount(srv, "/elm/", app)`; исполнитель ActorV — последовательный (`ActorV.Attach`).
Транспорт — WebSocket, `?t=sse` — SSE + POST. Слияние видов по умолчанию, `app.SetCredit(n)` — кредит, `Debounce`/`Throttle` — таймер актора,
`app.Broadcast(m)` — письмо всем сессиям. Пример `ObxWebElm` (`ObxWebElm.Run`, http://127.0.0.1:8080/elm/); тесты `Web_devElm` (порчи
`WebElm.mutations`), `Obx_devWebElm`. Описание форм отдельно от вида — `WebForm` (§9).

## 9. WebForm: формы поверх WebElm (ADR 0101)

Форма — две части. `WebForm.Form` — описание (поля `Add`, правила `Required`, `MinLen`, `MaxLen`, `Range`, `Email`, `Same`, `MustCheck`,
варианты списка `Option`, условия видимости `ShowWhen`/`AndWhen`/`OrWhen` и `Group`/`AndGroup`/`OrGroup`, зависимая проверка `Less`): строится один раз при старте, читается всеми сессиями. `WebForm.State` — состояние формы
одной сессии, запись без указателей: поле модели `WebElm.Model`. В `Update` — `case s.Handle(form, m) OF hEdit, hSubmit` (форма занимает коды
`base .. base + 128`: `base + i` — ввод в поле i, `base + 128` — отправка; до 128 полей); в `View` — `s.Render(form, h)` и `s.WriteJson(form, j)`. Ошибки — по полям
(`s.err[i]`, видны, если поле трогали или форму отправляли), зависимость «проверка поля i читает поле j» (`Same`) перепроверяет i при вводе в j,
скрытое поле не рисуется, не проверяется и не пишется в JSON. Ошибку, которую знает только актор, ставит `s.SetError`. Пример `ObxWebForm`
(`ObxWebForm.Run`, http://127.0.0.1:8080/reg/); тесты `Web_devForm` (порчи `WebForm.mutations`), `Obx_devWebForm`. Окно BlackBox из того же описания — `ObxWebFormWin.OpenRegistration` (ADR 0108, тест `Obx_devWebFormWin`).
Поля из записи без ручного описания — `form.FromRecord(sample)` (ADR 0126): `Meta` читает экспортированные поля `INTEGER`, `SHORTINT`, `BYTE`, `BOOLEAN`, `ARRAY OF CHAR` один раз, значения переносят `s.Load(form, rec)` и `s.Store(form, rec)` (по смещениям, без выделений; `Store` пишет только видимые поля принятой формы). Несколько форм на странице — разные `base` (`WebForm.Disjoint`, `form.Owns(e)`) и приставки id `form.SetId("p")`. Несколько окон BlackBox — `ObxWebFormWin` (до `maxWin`, `Build(f, v, w)`, `win[w]`, `SendWin(w)`). Файлы: вид поля `WebForm.file`, `MaxSize`, `s.SetFile`; загрузка multipart потоком — `WebUpload.NewHandler(получатель, maxTotal, maxFile, maxField, maxParts)` на `WebMultipart` (граница между кусками, ноль выделений) и потоковое тело `WebServer` (`Handler.BodyLimit`/`Chunk`, `Conn.Abort`, `Conn.Streamed`: тело не копится в буфере соединения, `maxBody` не действует; HTTP/2 — так же, поток запроса идёт в `Chunk` по мере прихода DATA, ADR 0133; заключительные поля после chunked-тела HTTP/1.1 и HTTP/2 — `Conn.RequestTrailer`). Пример `ObxWebMulti`; тесты `Web_devMultipart`, `Web_devUpload`, `Obx_devWebMulti`.
Разница видов вместо вида целиком — `app.SetDiff(TRUE)` до `Mount` (`WebElm`, ADR 0108): сервер шлёт общее начало и конец в байтах и новую середину.

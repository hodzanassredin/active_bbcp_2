# 0147. Сервер QUIC/HTTP/3 на Windows и i386: UDP в Os, один `WebQuicServer`

Статус: принято (решения исполнителя 08.12.2026; ветка `udpwin`). Хвост ADR 0132 и 0145 («UDP — только Linux»), пункт 5
очереди в `docs/current-tasks.md`.

## Контекст

Транспорт `WebQuic` и `WebH3` не делают ввода-вывода и собирались везде, но сокет был только у `LinQuicUdp` (amd64: `ssize_t`
как `LONGINT`, `SOCK_NONBLOCK`) и `LinQuicServer`. На Windows и на i386 сервера HTTP/3 не было. TCP к этому времени уже жил в
общем фасаде `Os` (ADR 0093) с делегатами `LinOs` (amd64 и i386) и `WinOs`, а `Poller` на Windows ждёт сокеты через `WSAPoll`.

## Решения

1. **UDP — в `Os`, рядом с TCP.** Три метода хука: `UdpOpen(ip, port, OUT bound)` (привязка, порт 0 — любой, назначенный —
   в `bound`), `UdpSend(fd, a, n, ip, port)`, `UdpRecv(fd, a, n, OUT ip, port)`; адрес — как у TCP (четыре байта в порядке
   сети), закрытие — `NetClose`, ожидание — `NetPoll` или `Poller`. Коды: `UdpRecv` -1 — пусто, -2 — ошибка; длинная
   датаграмма обрезается до буфера (на Windows `WSAEMSGSIZE` даёт ту же картину, что Linux). Выделений нет.
2. **WinSock: `WSAECONNRESET` на UDP не ошибка сокета.** Windows сообщает им ICMP «порт недоступен» на прежнюю отправку;
   `WinOs.UdpRecv` пропускает такой отказ (до 16 подряд) и берёт следующую датаграмму. Иначе один ушедший клиент глушил бы
   приём сервера.
3. **Один сервер `WebQuicServer` (Web/ModActive) вместо `LinQuicServer` и `LinQuicUdp`.** Тот же интерфейс (`Start`,
   `StartExt`, `RequireRetry`, `Count`, `Stop`, поля `port`, `received`, `sent`); адрес привязки — `Ip(a, b, c, d)`; адрес
   второй стороны для `WebQuic` — `Peer(ip, port)` (IP без знака × 65536 + порт, как раньше). Добавлен `Step` — один шаг без
   `Poller` и таймера (приём, сроки, запросы, отправка): им пользуется тест и свой цикл. Старые Linux-модули удалены:
   других пользователей, кроме `Web_devH3Serve`/`Web_devWtServe` и сценариев, не было.
4. **Примеры-серверы переносимы.** `Web_devH3Serve` и `Web_devWtServe` берут порт через `Os.hook.EnvInt("WEB_PORT")` вместо
   `getenv` LinLibc.
5. **Внешняя сверка в трёх мирах.** `tools/test-web-h3.sh --world 64|32|win64`: сервер в выбранном мире (i386 —
   `build/BB32LIN-active`, Windows — `build/BB64WIN-active` под wine), клиенты aioquic (`h3-check.py`, `quic-check.py`) и
   curl — на Linux. `Web_devH3Serve` собирается вместе с тестом `Web_devQuicServer` во всех трёх мирах.

6. **Дефект `WebQuic.Stream`, найденный сверкой под wine.** `Put` сдвигал конец принятого `rhigh` до `GrowRecv`, а
   `GrowRecv` и сдвиг после чтения (`Take`) переносили `rhigh - rbase` байт — больше старого буфера. На Linux это тихое
   чтение соседней кучи (и запись за концом в `Take`, если пустой FIN ушёл за буфер), на Windows — нарушение доступа на
   границе выделенной памяти: сервер падал на загрузке 2 МБ (aioquic `POST /up`) примерно раз в 3–10 прогонов. Теперь
   переносится не больше старого буфера, `rhigh` сдвигается после копирования, `Copy` проверяет границы (`ASSERT` 20 —
   `S.MOVE` их не проверяет), сдвиг в `Take` идёт через `Copy`.

## Проверки

- `System_devOs.TestProcUdpLoopback` (Linux amd64, i386, wine): порт 0, адрес и порт отправителя, границы датаграмм, ответ
  отправителю, обрезка длинной, пусто = -1. Красный на базе (нет методов UDP в `Os`).
- `Web_devQuicServer` (три мира): настоящий UDP на 127.0.0.1 — рукопожатие и сессия HTTP/3, GET, POST 10 000 байт эхом, два
  клиента с разных портов. Красный на базе (нет модуля).
- `Web_devQuic.TestEmptyFinBeforeData`, `TestEmptyFinBeyondBuffer`: пустой FIN приходит раньше данных. С проверкой границ
  в `Copy` прежний код ловится трапом 20 во всех тестах `Web_devQuic` (рост буфера на рукопожатии).
- Порчи: без ограничения переноса в `GrowRecv` — 2 теста, в `Take` — 1, порт отправителя без `htons` — `System_devOs` и
  все 3 `Web_devQuicServer`. Не ловятся (сознательно): снятие самого `ASSERT` в `Copy`, порядок `rhigh` в `Put` при
  ограниченном переносе (эквивалентная порча).
- Прогоны — в разделе `docs/current-tasks.md` за 08.12.2026.

## Не сделано

- IPv6; `IP_PKTINFO` (ответ с того адреса, на который пришло, при привязке к 0.0.0.0); GSO/пачки `sendmmsg`.
- Проверка на настоящей машине Windows (только wine), как и у прочих сетевых модулей (ADR 0127).

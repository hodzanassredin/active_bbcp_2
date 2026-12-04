# Web: server, routes, replies

Short English note; the full guide is in Russian: `Web/Docu/ru/Web.md`. The interfaces of `WebChain` and `WebReply` are not agreed and
may change (ADR 0092).

- `WebServer` — HTTP/1.1 server, connection as an automaton record; `Handler.Serve`, `Handle(prefix, methods, exact, handler)`.
- `WebChain` — route table built at start (segment tree: literal, `{id:i}` integer, `{name}` string), chain of steps
  (`Step.Run` returns `next`/`done`/`skip`; `skip` only inside a route group), groups with a shared pipeline, `Branch`
  step, reverse printing of routes (`Table.Print`). `WebChain.Mount(srv, "/", table)` plugs the table into a server.
- `WebReply` — `Reply` record (status, type, headers, body), growing `Body`, streaming markup (`Html`: Open/Attr/Text/Close with
  escaping) and `Json` writers; `Reply.Send` is the only write into the connection.
- Zero heap allocations per request in steady state (`Kernel.AllocCount` in the tests).
- Example: `ObxWebApp`; tests `Web_devChain`, `Web_devReply`, `Obx_devWebApp`; bench `tools/web-bench/chain.sh`.

`WebWsActor` (мост WebSocket → актор ActorV): актору `ActorV` сообщение до `maxData` приходит одним `Letter`; актор-задаче `ActorVTask` (ящик 256 байт) мост `NewTask(to, maxLen)` режет длинное на `Chunk`, а сборка — `Assemble` (буфер вызывающего); см. заголовок модуля и `Actor/Docu/ru/Actors.md` §1.4.

`WebElm` (ADR 0099): Elm-style session on an `ActorV` actor per browser session: `Model` record + `Start`/`Update`/`View`, view as HTML into a module buffer, WebSocket or SSE + POST, conflation by default and explicit credit, `Debounce`/`Throttle` on an actor timer, zero allocations per event. Example `ObxWebElm`; tests `Web_devElm`, `Obx_devWebElm`.

# Web: server, routes, replies

Short English note; the full guide is in Russian: `Web/Docu/ru/Web.md`. The interfaces of `WebChain` and `WebReply` are not agreed and
may change (ADR 0092).

- `WebServer` — HTTP/1.1 server, connection as an automaton record; `Handler.Serve`, `Handle(prefix, methods, exact, handler)`.
- `WebServer` settings without code (ADR 0175): commands `WebServer.SetLimits/SetCompression/SetAltSvc/SetTimeouts/SetH2c/AllowEarlyUnsafe/SetTicketKeys/RotateTicketKey` act on `Main()` (run from DevCommanders or a startup text, e.g. `WebServer.SetLimits(1000, 8192, 65536, 1048576)`); process parameters `--WEB_MAXCONNS --WEB_MAXLINE --WEB_MAXHEADER --WEB_MAXBODY --WEB_CMPMIN --WEB_CMPLEVEL --WEB_ALTSVC --WEB_ALTMA --WEB_IDLEMS --WEB_IOMS --WEB_H2CUP --WEB_H2CPRIOR --WEB_EARLYUNSAFE --WEB_TICKETS --WEB_TICKETROT` are read by `NewServer`; a bad value goes to `cfgError` and the console, the server is unchanged.
- `WebChain` — route table built at start (segment tree: literal, `{id:i}` integer, `{name}` string), chain of steps
  (`Step.Run` returns `next`/`done`/`skip`; `skip` only inside a route group), groups with a shared pipeline, `Branch`
  step, reverse printing of routes (`Table.Print`). `WebChain.Mount(srv, "/", table)` plugs the table into a server.
- `WebReply` — `Reply` record (status, type, headers, body), growing `Body`, streaming markup (`Html`: Open/Attr/Text/Close with
  escaping) and `Json` writers; `Reply.Send` is the only write into the connection.
- Zero heap allocations per request in steady state (`Kernel.AllocCount` in the tests).
- Example: `ObxWebApp`; tests `Web_devChain`, `Web_devReply`, `Obx_devWebApp`; bench `tools/web-bench/chain.sh`.

`WebWsActor` (мост WebSocket → актор ActorV): актору `ActorV` сообщение до `maxData` приходит одним `Letter`; актор-задаче `ActorVTask` (ящик 256 байт) мост `NewTask(to, maxLen)` режет длинное на `Chunk`, а сборка — `Assemble` (буфер вызывающего); см. заголовок модуля и `Actor/Docu/ru/Actors.md` §1.4.

`WebElm` (ADR 0099): Elm-style session on an `ActorV` actor per browser session: `Model` record + `Start`/`Update`/`View`, view as HTML into a module buffer, WebSocket or SSE + POST, conflation by default and explicit credit, `Debounce`/`Throttle` on an actor timer, zero allocations per event. Example `ObxWebElm`; tests `Web_devElm`, `Obx_devWebElm`.

`WebForm` (ADR 0101): forms on WebElm: a pointer-free `Form` description (fields, rules, same-as dependencies by index, conditional groups) apart from the view; `State` in the session model; `Handle` takes WebElm events, `Render` draws into the WebReply buffer, `WriteJson` writes the submitted values; errors per field, external actor errors, zero allocations per event. Example `ObxWebForm`; tests `Web_devForm`, `Obx_devWebForm`. ADR 0108: up to 128 fields, AND/OR visibility conditions (`AndWhen`, `OrWhen`) and `Less`, a BlackBox dialog window from the same description (`ObxWebFormWin`), and `App.SetDiff` for diffs of views in `WebElm`. ADR 0126: fields from a record through Meta (`FromRecord`, `Load`/`Store`), several forms on one page (`SetId`, `Disjoint`) and several BlackBox windows, file fields (`file`, `MaxSize`, `SetFile`), streaming multipart uploads (`WebMultipart`, `WebUpload`; `WebServer` `Handler.BodyLimit`/`Chunk`: the body is not buffered, `maxBody` does not apply). Example `ObxWebMulti`; tests `Web_devMultipart`, `Web_devUpload`, `Obx_devWebMulti`.

`WebH2` / `WebHpack` (ADR 0106): HTTP/2 over ALPN `h2` (`CryptoTLS.Context.SetAlpn("h2,http/1.1")`, `WebH2.Install(srv)` before `Listen`): frames, streams, flow control, HPACK; streams run through the same `Handler`s via a virtual connection. No push, no h2c, no WebSocket over h2. Tests `Web_devHpack`, `Web_devH2`, `Web_devH2Tls`, `tools/test-web-h2.sh`.

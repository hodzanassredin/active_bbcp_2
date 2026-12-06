MODULE Web_devReloadWsl;
(** Свой WebWsServer.Listener на маршруте с обработчиком фреймворка (Endpoint), без CLOSE (ADR 0117): сторож
	WebServer спрашивает Endpoint.Delegates — модуль не выгружается, пока маршрут в таблице или открыт WebSocket. *)

	IMPORT WebHttp, WebServer, WebWsServer;

	TYPE
		L = POINTER TO RECORD (WebWsServer.Listener) END;

	VAR
		l: L; ep: WebWsServer.Endpoint;

	PROCEDURE (l: L) Open (ws: WebWsServer.Ws);
	BEGIN
		ws.SendText("hi wsl")
	END Open;

BEGIN
	NEW(l); ep := WebWsServer.NewEndpoint(l);
	WebServer.Main().Handle("/w", {WebHttp.mGet}, TRUE, ep)
END Web_devReloadWsl.

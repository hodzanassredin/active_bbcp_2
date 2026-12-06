MODULE Web_devReloadApp;
(** Модуль приложения для горячей перезагрузки (ADR 0116), версия 2 (то же имя модуля; код — в Web_dev/Code/ReloadAppB, tools/env.sh compile_alt; новое поле added перед n). Маршруты — в теле на
	WebServer.Main(), снятие — в CLOSE: /r/hello (ответ «v2»), /r/sse (поток SSE), сессии WebElm под /r/e/
	(Update прибавляет 10). Модуль никто не импортирует (refcnt = 0). *)

	IMPORT ActorV, WebHttp, WebServer, WebReply, WebElm;

	TYPE
		Hello = POINTER TO RECORD (WebServer.Handler) END;
		Sse = POINTER TO RECORD (WebServer.Handler) END;

		Model* = RECORD (WebElm.Model)
			added, n: INTEGER
		END;

	VAR
		srv: WebServer.Server;
		hello: Hello; sse: Sse;
		app: WebElm.App;
		sample: Model;

	PROCEDURE (h: Hello) Serve (c: WebServer.Conn);
	BEGIN
		c.ReplyStr(200, "text/plain", "v2")
	END Serve;

	PROCEDURE (h: Sse) Serve (c: WebServer.Conn);
		VAR x: ARRAY 16 OF BYTE;
	BEGIN
		c.BeginStream(200, "text/event-stream", NIL);
		x[0] := ORD("s"); x[1] := ORD("2"); x[2] := 10;
		c.StreamWrite(x, 0, 3)
	END Serve;

	PROCEDURE (VAR s: Model) Start* (IN self: ActorV.Ref);
	BEGIN
		s.n := 0
	END Start;

	PROCEDURE (VAR s: Model) Update* (IN self: ActorV.Ref; IN m: ActorV.Msg): BOOLEAN;
	BEGIN
		WITH m: WebElm.Event DO INC(s.n, 10); RETURN TRUE
		ELSE RETURN FALSE
		END
	END Update;

	PROCEDURE (VAR s: Model) View* (VAR h: WebReply.Html);
	BEGIN
		h.Open("p"); h.Raw("n="); h.Int(s.n); h.Raw(" v2;"); h.Close
	END View;

BEGIN
	srv := WebServer.Main();
	NEW(hello); srv.Handle("/r/hello", {WebHttp.mGet}, TRUE, hello);
	NEW(sse); srv.Handle("/r/sse", {WebHttp.mGet}, TRUE, sse);
	app := WebElm.NewApp(sample, "reload"); WebElm.Mount(srv, "/r/e/", app)
CLOSE
	IF srv.Unhandle("/r/hello", hello) THEN END;
	IF srv.Unhandle("/r/sse", sse) THEN END;
	WebElm.Unmount(app, sample)
END Web_devReloadApp.

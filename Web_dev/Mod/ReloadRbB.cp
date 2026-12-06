MODULE Web_devReloadRb;
(** Модуль приложения для отката перезагрузки (ADR 0117), версия 2 (тот же MODULE, код в Web_dev/Code/ReloadRbB): модель сессии держит процедурную переменную op
	на код этого модуля — ActorV.Swap отказывает (swapDesc), WebReload откатывает: новая версия выгружается, её CLOSE
	возвращает прежний обработчик /rb/hello. Сессии WebElm под /rb/e/ (Update — op: +1). *)

	IMPORT ActorV, WebHttp, WebServer, WebReply, WebElm;

	TYPE
		Hello = POINTER TO RECORD (WebServer.Handler) END;
		Op = PROCEDURE (x: INTEGER): INTEGER;
		Model* = RECORD (WebElm.Model)
			n: INTEGER; op: Op
		END;

	VAR
		srv: WebServer.Server;
		hello: Hello;
		app: WebElm.App;
		sample: Model;

	PROCEDURE Step (x: INTEGER): INTEGER;
	BEGIN
		RETURN x + 10
	END Step;

	PROCEDURE (h: Hello) Serve (c: WebServer.Conn);
	BEGIN
		c.ReplyStr(200, "text/plain", "rb2")
	END Serve;

	PROCEDURE (VAR s: Model) Start* (IN self: ActorV.Ref);
	BEGIN
		s.n := 0; s.op := Step
	END Start;

	PROCEDURE (VAR s: Model) Update* (IN self: ActorV.Ref; IN m: ActorV.Msg): BOOLEAN;
	BEGIN
		WITH m: WebElm.Event DO s.n := s.op(s.n); RETURN TRUE
		ELSE RETURN FALSE
		END
	END Update;

	PROCEDURE (VAR s: Model) View* (VAR h: WebReply.Html);
	BEGIN
		h.Open("p"); h.Raw("n="); h.Int(s.n); h.Raw(" rb2;"); h.Close
	END View;

BEGIN
	srv := WebServer.Main();
	NEW(hello); srv.Handle("/rb/hello", {WebHttp.mGet}, TRUE, hello);
	app := WebElm.NewApp(sample, "rb"); WebElm.Mount(srv, "/rb/e/", app)
CLOSE
	IF srv.Unhandle("/rb/hello", hello) THEN END;
	WebElm.Unmount(app, sample)
END Web_devReloadRb.

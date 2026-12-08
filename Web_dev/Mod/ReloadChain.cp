MODULE Web_devReloadChain;
(** Звено и условие WebChain — код приложения внутри развилки фреймворка (ADR 0154), без CLOSE: сторож WebServer
	спрашивает WebChain.Handler.Delegates — модуль не выгружается, пока маршрут /c в таблице. *)

	IMPORT WebHttp, WebServer, WebChain;

	TYPE
		Hi = POINTER TO RECORD (WebChain.Step) END;
		Yes = POINTER TO RECORD (WebChain.Cond) END;

	VAR t: WebChain.Table;

	PROCEDURE (s: Hi) Run (VAR c: WebChain.Ctx): INTEGER;
	BEGIN
		RETURN WebChain.next
	END Run;

	PROCEDURE (k: Yes) Test (IN c: WebChain.Ctx): BOOLEAN;
	BEGIN
		RETURN TRUE
	END Test;

	PROCEDURE Init;
		VAR pipe, yes, no: WebChain.Chain; st: Hi; k: Yes; r, res: INTEGER;
	BEGIN
		NEW(st); NEW(k);
		pipe.Init; yes.Init; no.Init; yes.Add(st, res);
		t := WebChain.NewTable();
		t.Add(WebChain.root, {WebHttp.mGet}, "/x", "", pipe, WebChain.NewBranch(k, yes, no), r, res);
		WebChain.Mount(WebServer.Main(), "/c", t)
	END Init;

BEGIN
	Init
END Web_devReloadChain.

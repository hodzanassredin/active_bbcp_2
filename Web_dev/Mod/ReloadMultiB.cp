MODULE Web_devReloadMulti;
(** Модуль с тремя приложениями WebElm (ADR 0117), версия 2 (тот же MODULE, код в Web_dev/Code/ReloadMultiB; Update +10 и +20): /m/a/ и /m/b/ — модель ModelA (одно имя типа, пара — по
	порядку NewApp), /m/c/ — ModelC. Замена тем же именем переносит сессии всех трёх одним ActorV.SwapKinds. *)

	IMPORT ActorV, WebServer, WebReply, WebElm;

	TYPE
		ModelA* = RECORD (WebElm.Model) n: INTEGER END;
		ModelC* = RECORD (WebElm.Model) n: INTEGER END;

	VAR
		srv: WebServer.Server;
		appA, appB, appC: WebElm.App;
		sa: ModelA; sc: ModelC;

	PROCEDURE (VAR s: ModelA) Update* (IN self: ActorV.Ref; IN m: ActorV.Msg): BOOLEAN;
	BEGIN
		WITH m: WebElm.Event DO INC(s.n, 10); RETURN TRUE
		ELSE RETURN FALSE
		END
	END Update;

	PROCEDURE (VAR s: ModelA) View* (VAR h: WebReply.Html);
	BEGIN
		h.Open("p"); h.Raw("a n="); h.Int(s.n); h.Raw(" m2;"); h.Close
	END View;

	PROCEDURE (VAR s: ModelC) Update* (IN self: ActorV.Ref; IN m: ActorV.Msg): BOOLEAN;
	BEGIN
		WITH m: WebElm.Event DO INC(s.n, 20); RETURN TRUE
		ELSE RETURN FALSE
		END
	END Update;

	PROCEDURE (VAR s: ModelC) View* (VAR h: WebReply.Html);
	BEGIN
		h.Open("p"); h.Raw("c n="); h.Int(s.n); h.Raw(" m2;"); h.Close
	END View;

BEGIN
	srv := WebServer.Main();
	appA := WebElm.NewApp(sa, "ma"); WebElm.Mount(srv, "/m/a/", appA);
	appB := WebElm.NewApp(sa, "mb"); WebElm.Mount(srv, "/m/b/", appB);
	appC := WebElm.NewApp(sc, "mc"); WebElm.Mount(srv, "/m/c/", appC)
CLOSE
	WebElm.Unmount(appA, sa); WebElm.Unmount(appB, sa); WebElm.Unmount(appC, sc)
END Web_devReloadMulti.

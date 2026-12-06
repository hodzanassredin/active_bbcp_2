MODULE Web_devReloadNoClose;
(** Порча «забытый CLOSE» (ADR 0116): маршрут /nc ставится в теле, CLOSE нет — сторож WebServer не даёт выгрузить. *)

	IMPORT WebHttp, WebServer;

	TYPE
		H = POINTER TO RECORD (WebServer.Handler) END;

	VAR h: H;

	PROCEDURE (h: H) Serve (c: WebServer.Conn);
	BEGIN
		c.ReplyStr(200, "text/plain", "nc")
	END Serve;

BEGIN
	NEW(h); WebServer.Main().Handle("/nc", {WebHttp.mGet}, TRUE, h)
END Web_devReloadNoClose.

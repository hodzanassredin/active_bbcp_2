MODULE Web_devReloadHalf;
(** Порча «CLOSE снимает не всё» (ADR 0116): два маршрута в теле, CLOSE снимает только /h1 — повторный опрос
	сторожей после CLOSE (Kernel.UnloadMod) не даёт выгрузить, /h2 отвечает живым кодом. *)

	IMPORT WebHttp, WebServer;

	TYPE
		H = POINTER TO RECORD (WebServer.Handler) END;

	VAR h1, h2: H;

	PROCEDURE (h: H) Serve (c: WebServer.Conn);
	BEGIN
		c.ReplyStr(200, "text/plain", "half")
	END Serve;

BEGIN
	NEW(h1); WebServer.Main().Handle("/h1", {WebHttp.mGet}, TRUE, h1);
	NEW(h2); WebServer.Main().Handle("/h2", {WebHttp.mGet}, TRUE, h2)
CLOSE
	IF WebServer.Main().Unhandle("/h1", h1) THEN END
END Web_devReloadHalf.

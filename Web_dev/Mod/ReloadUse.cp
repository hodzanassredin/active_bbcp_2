MODULE Web_devReloadUse;
(** Модуль приложения, импортирующий Web_devReloadLib (ADR 0201): маршрут /u отвечает текстом библиотеки. Тело
	ставит маршрут на WebServer.Main(), CLOSE снимает. Новая версия библиотеки видна маршруту, только если модуль
	перезагружен вместе с ней (WebReload.ReloadSet). *)

	IMPORT WebHttp, WebServer, Lib := Web_devReloadLib;

	TYPE
		H = POINTER TO RECORD (WebServer.Handler) END;

	VAR h: H;

	PROCEDURE (h: H) Serve (c: WebServer.Conn);
		VAR s: ARRAY 16 OF SHORTCHAR;
	BEGIN
		Lib.Text(s); c.ReplyStr(200, "text/plain", s)
	END Serve;

BEGIN
	NEW(h); WebServer.Main().Handle("/u", {WebHttp.mGet}, TRUE, h)
CLOSE
	IF WebServer.Main().Unhandle("/u", h) THEN END
END Web_devReloadUse.

MODULE Web_devWtUnloadH2;
(** Мишень Web_devWtUnload: свой слушатель WebTransport на маршруте /wt через WebTransportH2.Endpoint (обработчик
	фреймворка), без CLOSE: сторож WebServer спрашивает Endpoint.Delegates — модуль не выгружается, пока маршрут в
	таблице. *)

	IMPORT WebHttp, WebServer, T := WebTransport, WebTransportH2;

	TYPE L = POINTER TO RECORD (T.Listener) END;

	PROCEDURE Init;
		VAR l: L;
	BEGIN
		NEW(l);
		WebServer.Main().Handle("/wt", {WebHttp.mGet}, TRUE, WebTransportH2.NewEndpoint(l, 8))
	END Init;

BEGIN
	Init
END Web_devWtUnloadH2.

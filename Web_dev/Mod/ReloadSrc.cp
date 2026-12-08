MODULE Web_devReloadSrc;
(** Источник тела ответа — код приложения (ADR 0154), без CLOSE и без маршрутов: его отдаёт обёртка фреймворка
	(в тесте — Web_devReload.Relay), сторож WebServer спрашивает Source.Delegates — модуль не выгружается, пока тело
	идёт. *)

	IMPORT WebServer, Box := Web_devReloadBox;

	TYPE
		Gen = POINTER TO RECORD (WebServer.Source) END;

	VAR g: Gen;

	PROCEDURE (s: Gen) Fill (VAR x: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER; OUT eof: BOOLEAN);
	BEGIN
		n := max; eof := FALSE
	END Fill;

BEGIN
	NEW(g); Box.src := g
END Web_devReloadSrc.

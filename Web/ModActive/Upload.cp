MODULE WebUpload;
(** Загрузка файлов: обработчик WebServer для multipart/form-data с потоковым телом (ADR 0126). Тело не копится в
	буфере соединения: сервер отдаёт принятые байты кусками (Handler.Chunk), разбор WebMultipart идёт по ним на месте,
	получатель (Receiver) видит срезы входного буфера. Память на загрузку — буфер соединения (64 КиБ) и парсер в Work;
	выделений на кусок нет, предел размера не зависит от maxBody сервера.

	Получатель — расширение Receiver: Begin (началась часть: поле или файл — принять или отвергнуть), Data (байты),
	End (часть кончилась), Done (все части получены — ответить). Пределы (maxTotal на тело, maxFile, maxField, maxParts)
	задаются при создании: сверх предела — 413 и закрытие соединения, до того как лишнее принято. Ответ на тело, не
	разобранное как multipart/form-data, — 415; неверное тело — 400; отказ получателя — 422.

	HTTP/2 (ADR 0133) принимает тело так же потоком: DATA идут в Chunk по мере прихода, предел maxTotal действует и для h2.
	Исключение — h2c по Upgrade (RFC 7540, 3.2): запрос уже принят целиком (в пределах maxBody сервера), Serve разбирает его
	теми же средствами одним куском. Заключительные поля запроса (после chunked-тела HTTP/1.1 или HTTP/2) получатель читает в
	Done через Conn.RequestTrailer. Ответ при успехе — Receiver.Done (по умолчанию 200 «ok»).

	Запуск: srv.Handle("/upload", {WebHttp.mPost}, TRUE, WebUpload.NewHandler(получатель, пределы)). *)

	IMPORT WebHttp, WebMultipart, WebServer, Kernel;

	CONST
		mutNoStream* = 0;	(** порча (для тестов): тело копится целиком, потокового приёма нет *)

	TYPE
		Receiver* = POINTER TO ABSTRACT RECORD (WebMultipart.Sink) END;

		Handler* = POINTER TO RECORD (WebServer.Handler)
			rcv: Receiver;
			maxTotal, maxFile, maxField, maxParts: INTEGER;
			uploads-, failed-, chunks-: INTEGER;
			bytes-: LONGINT
		END;

	VAR
		mutations*: SET;	(** порчи для тестов *)

	PROCEDURE (r: Receiver) Done* (c: WebServer.Conn), NEW, EXTENSIBLE;
	(** Все части получены, тело кончилось верно. Ответить: c.Reply* (или c.Defer). *)
	BEGIN
		c.ReplyStr(200, "text/plain", "ok")
	END Done;

	PROCEDURE NewHandler* (rcv: Receiver; maxTotal, maxFile, maxField, maxParts: INTEGER): Handler;
		(** Обработчик загрузки. maxTotal — байт тела целиком (больше — 413), maxFile — байт в одном файле, maxField — в
			текстовом поле, maxParts — частей. *)
		VAR h: Handler;
	BEGIN
		ASSERT(rcv # NIL, 20); ASSERT((maxTotal > 0) & (maxFile > 0) & (maxField > 0) & (maxParts > 0), 21);
		NEW(h); h.rcv := rcv;
		h.maxTotal := maxTotal; h.maxFile := maxFile; h.maxField := maxField; h.maxParts := maxParts;
		RETURN h
	END NewHandler;

	PROCEDURE (h: Handler) Delegates* (mod: Kernel.Module): BOOLEAN;
		(* получатель — код приложения: сторож выгрузки держит его модуль (ADR 0117) *)
	BEGIN
		RETURN Kernel.TypeOf(h.rcv^).mod = mod
	END Delegates;

	PROCEDURE (h: Handler) Start (c: WebServer.Conn): BOOLEAN, NEW;
		(* запрос — POST multipart/form-data с границей: парсер соединения готов *)
		VAR b, n: INTEGER; bnd: ARRAY WebMultipart.maxBnd + 1 OF SHORTCHAR;
	BEGIN
		IF c.Method() # WebHttp.mPost THEN RETURN FALSE END;
		IF ~c.HeaderValue("content-type", b, n) THEN RETURN FALSE END;
		IF ~WebMultipart.Boundary(c.w.in^, b, n, bnd) THEN RETURN FALSE END;
		RETURN c.w.mp.Init(bnd, h.maxFile, h.maxField, h.maxParts)
	END Start;

	PROCEDURE (h: Handler) BodyLimit* (c: WebServer.Conn): INTEGER;
	BEGIN
		IF (mutNoStream IN mutations) OR ~h.Start(c) THEN RETURN 0 END;
		RETURN h.maxTotal
	END BodyLimit;

	PROCEDURE (h: Handler) Chunk* (c: WebServer.Conn; IN x: ARRAY OF BYTE; beg, end: INTEGER);
	BEGIN
		INC(h.chunks); INC(h.bytes, end - beg);
		IF c.w.mp.Feed(x, beg, end, h.rcv) = WebMultipart.error THEN
			INC(h.failed); c.Abort(c.w.mp.status)
		END
	END Chunk;

	PROCEDURE (h: Handler) Serve* (c: WebServer.Conn);
		VAR res: INTEGER;
	BEGIN
		IF c.Streamed() THEN
			IF c.w.mp.Complete() THEN INC(h.uploads); h.rcv.Done(c)
			ELSE INC(h.failed); c.ReplyStr(400, "text/plain", "multipart body is incomplete") END
		ELSIF (c.w.bodyLen > 0) & h.Start(c) THEN
			(* тело целиком в буфере (HTTP/2 или порча mutNoStream) *)
			res := c.w.mp.Feed(c.w.in^, c.w.bodyBeg, c.w.bodyBeg + c.w.bodyLen, h.rcv);
			INC(h.chunks); INC(h.bytes, c.w.bodyLen);
			IF c.w.mp.Complete() THEN INC(h.uploads); h.rcv.Done(c)
			ELSE
				INC(h.failed);
				IF res = WebMultipart.error THEN
					c.ReplyStr(c.w.mp.status, "text/plain", "upload refused")
				ELSE c.ReplyStr(400, "text/plain", "multipart body is incomplete") END
			END
		ELSE
			INC(h.failed); c.ReplyStr(415, "text/plain", "multipart/form-data expected")
		END
	END Serve;

BEGIN
	mutations := {}
END WebUpload.

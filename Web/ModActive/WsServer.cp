MODULE WebWsServer;
(** WebSocket-сервер поверх WebServer (RFC 6455, без расширений).

	Endpoint — обработчик маршрута: проверяет рукопожатие, отвечает 101 и отдаёт соединение
	сессии Ws. Дальше соединение — автомат, как у HTTP: задач нет, буферы Work остаются на
	соединении. Входящие байты копятся в буфере сессии (кадр может прийти любыми кусками),
	целые кадры разбираются на месте: маска снимается в буфере, сообщение без фрагментов
	отдаётся слушателю прямо оттуда, фрагментированное собирается в буфере сообщения.

	Слушатель (Listener) получает Open, Message и Closed. Предел сообщения — maxMsg
	(при превышении закрытие с 1009), текст проверяется как UTF-8 (1007), нарушения
	протокола — 1002. Эхо ping делается самим сервером; клиент, молчащий дольше pingMs, получает
	ping, не ответивший за pongMs — закрывается (1001). *)

	IMPORT S := SYSTEM, Kernel, Services, WebServer, WebHttp, WebWs;

	CONST
		defMaxMsg = 1048576;

	TYPE
		Bytes = POINTER TO ARRAY OF BYTE;

		Listener* = POINTER TO ABSTRACT RECORD END;

		Ws* = POINTER TO RECORD (WebServer.Session)
			conn-: WebServer.Conn;
			ep: Endpoint;
			idx: INTEGER;
			buf: Bytes; bufLen: INTEGER;
			msg: Bytes; msgLen, msgOp, msgChk: INTEGER;	(* msgChk — до какого байта текст сообщения уже проверен (граница знака) *)
			closing, parsing: BOOLEAN;
			closeCode-: INTEGER;		(* код закрытия клиента; 1006 — оборвалось без Close *)
			lastRx, pingAt: LONGINT;
			user*: INTEGER
		END;

		WsArr = POINTER TO ARRAY OF Ws;

		Endpoint* = POINTER TO RECORD (WebServer.Handler)
			l: Listener;
			maxMsg*: INTEGER;
			pingMs*, pongMs*: LONGINT;
			list: WsArr; n-: INTEGER;
			tick: Beat;
			messages-, opened-: INTEGER
		END;

		Beat = POINTER TO RECORD (Services.Action)
			ep: Endpoint
		END;

	PROCEDURE (l: Listener) Open* (ws: Ws), NEW, EMPTY;
	PROCEDURE (l: Listener) Message* (ws: Ws; IN data: ARRAY OF BYTE; beg, len: INTEGER; binary: BOOLEAN), NEW, EMPTY;
	PROCEDURE (l: Listener) Closed* (ws: Ws), NEW, EMPTY;

	PROCEDURE (ep: Endpoint) Delegates* (mod: Kernel.Module): BOOLEAN;
	(* слушатель — код приложения: сторож выгрузки WebServer держит его модуль (ADR 0117) *)
	BEGIN
		RETURN (ep.l # NIL) & (Kernel.TypeOf(ep.l^).mod = mod)
	END Delegates;

	PROCEDURE (ws: Ws) Delegates* (mod: Kernel.Module): BOOLEAN;
	BEGIN
		RETURN (ws.ep # NIL) & ws.ep.Delegates(mod)
	END Delegates;

	PROCEDURE B (x: INTEGER): BYTE;
	BEGIN RETURN S.VAL(BYTE, x)
	END B;

	(* --- отправка ------------------------------------------------------------------------------ *)

	PROCEDURE (ws: Ws) Frame (op: INTEGER; IN x: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		VAR h: ARRAY 16 OF BYTE; pos, n: INTEGER;
	BEGIN
		IF ws.conn = NIL THEN RETURN END;
		pos := 0;
		n := WebWs.PutHeader(h, pos, TRUE, op, len, FALSE, 0);
		ws.conn.PutRaw(h, 0, n);
		IF (len > 0) & (ws.conn # NIL) THEN ws.conn.PutRaw(x, beg, len) END	(* PutRaw мог закрыть соединение *)
	END Frame;

	PROCEDURE (ws: Ws) SendBytes* (IN x: ARRAY OF BYTE; beg, len: INTEGER; binary: BOOLEAN), NEW;
		(** Целое сообщение одним кадром. *)
	BEGIN
		IF ws.closing THEN RETURN END;
		IF binary THEN ws.Frame(WebWs.opBin, x, beg, len) ELSE ws.Frame(WebWs.opText, x, beg, len) END
	END SendBytes;

	PROCEDURE (ws: Ws) SendText* (IN s: ARRAY OF SHORTCHAR), NEW;
		VAR n, i: INTEGER; b: Bytes;
	BEGIN
		n := 0; WHILE s[n] # 0X DO INC(n) END;
		NEW(b, n + 1);
		FOR i := 0 TO n - 1 DO b[i] := B(ORD(s[i])) END;
		ws.SendBytes(b^, 0, n, FALSE)
	END SendText;

	PROCEDURE (ws: Ws) Ping*, NEW;
		VAR none: ARRAY 1 OF BYTE;
	BEGIN
		IF ~ws.closing THEN ws.Frame(WebWs.opPing, none, 0, 0) END
	END Ping;

	PROCEDURE (ws: Ws) Shut (code: INTEGER), NEW;
		(* кадр Close с кодом и закрытие после записи *)
		VAR p: ARRAY 2 OF BYTE;
	BEGIN
		IF ws.closing THEN RETURN END;
		ws.closing := TRUE;
		IF code # WebWs.cNoStatus THEN
			p[0] := B(code DIV 256); p[1] := B(code MOD 256);
			ws.Frame(WebWs.opClose, p, 0, 2)
		ELSE
			ws.Frame(WebWs.opClose, p, 0, 0)
		END;
		IF ws.conn # NIL THEN ws.conn.CloseAfterFlush END
	END Shut;

	PROCEDURE (ws: Ws) Close* (code: INTEGER), NEW;
		(** Закрыть соединение с кодом (1000 — штатно). *)
	BEGIN
		ws.Shut(code)
	END Close;

	(* --- приём ---------------------------------------------------------------------------------- *)

	PROCEDURE Grow (VAR b: Bytes; used, need: INTEGER);
		VAR nb: Bytes; n, i: INTEGER;
	BEGIN
		IF (b # NIL) & (LEN(b^) >= need) THEN RETURN END;
		n := 1024;
		IF b # NIL THEN n := LEN(b^) END;
		WHILE n < need DO n := 2 * n END;
		NEW(nb, n);
		FOR i := 0 TO used - 1 DO nb[i] := b[i] END;
		b := nb
	END Grow;

	PROCEDURE (ws: Ws) Complete (IN x: ARRAY OF BYTE; beg, len: INTEGER; op: INTEGER), NEW;
		(* целое сообщение: проверка текста и слушателю *)
	BEGIN
		IF (op = WebWs.opText) & ~WebWs.ValidUtf8(x, beg, len) THEN ws.Shut(WebWs.cBadData); RETURN END;
		INC(ws.ep.messages);
		ws.ep.l.Message(ws, x, beg, len, op = WebWs.opBin)
	END Complete;

	PROCEDURE (ws: Ws) Control (op: INTEGER; beg, len: INTEGER), NEW;
		VAR code: INTEGER;
	BEGIN
		IF op = WebWs.opPing THEN
			ws.Frame(WebWs.opPong, ws.buf^, beg, len)
		ELSIF op = WebWs.opPong THEN
			ws.pingAt := 0
		ELSE	(* Close *)
			IF len = 0 THEN ws.closeCode := WebWs.cNoStatus; ws.Shut(WebWs.cNoStatus)
			ELSIF len = 1 THEN ws.Shut(WebWs.cProtocol)
			ELSE
				code := (ws.buf[beg] MOD 256) * 256 + ws.buf[beg + 1] MOD 256;
				ws.closeCode := code;
				IF ~WebWs.ValidCloseCode(code) THEN ws.Shut(WebWs.cProtocol)
				ELSIF ~WebWs.ValidUtf8(ws.buf^, beg + 2, len - 2) THEN ws.Shut(WebWs.cBadData)
				ELSE ws.Shut(code) END
			END
		END
	END Control;

	PROCEDURE (ws: Ws) CheckMsg (): BOOLEAN, NEW;
		(* проверить новые байты сообщения с границы знака; запомнить новую границу *)
		VAR tail: INTEGER;
	BEGIN
		IF ~WebWs.ValidUtf8Prefix(ws.msg^, ws.msgChk, ws.msgLen - ws.msgChk) THEN RETURN FALSE END;
		tail := WebWs.Utf8Tail(ws.msg^, ws.msgChk, ws.msgLen - ws.msgChk);
		ws.msgChk := ws.msgLen - tail;
		RETURN TRUE
	END CheckMsg;

	PROCEDURE (ws: Ws) EarlyUtf8 (op, hl, maskAt, avail: INTEGER), NEW;
		(* быстрый отказ на недоставленном кадре: уже пришедшее начало короткой порции текста проверяется
		   сразу (Autobahn 6.4.3/6.4.4); большие порции не проверяем, чтобы не гонять один и тот же участок *)
		VAR tmp: ARRAY 4096 + 16 OF BYTE; i: INTEGER; text: BOOLEAN;
	BEGIN
		IF (avail <= 0) OR (avail > 4096) THEN RETURN END;
		text := (op = WebWs.opText) OR ((op = WebWs.opCont) & (ws.msgOp = WebWs.opText) & (ws.msgChk = ws.msgLen));
		IF ~text THEN RETURN END;
		FOR i := 0 TO hl + avail - 1 DO tmp[i] := ws.buf[i] END;
		WebWs.Unmask(tmp, maskAt, hl, avail);
		IF ~WebWs.ValidUtf8Prefix(tmp, hl, avail) THEN ws.Shut(WebWs.cBadData) END
	END EarlyUtf8;

	PROCEDURE (ws: Ws) Parse, NEW;
		VAR r, op, hl, maskAt, total, i: INTEGER; fin: BOOLEAN; pl: LONGINT; maxPl: LONGINT;
	BEGIN
		WHILE (ws.bufLen > 0) & ~ws.closing & (ws.conn # NIL) DO
			maxPl := ws.ep.maxMsg;
			r := WebWs.ParseHeader(ws.buf^, 0, ws.bufLen, maxPl, TRUE, fin, op, hl, pl, maskAt);
			IF r = WebWs.need THEN RETURN END;
			IF r = WebWs.bad THEN ws.Shut(WebWs.cProtocol); RETURN END;
			IF r = WebWs.tooBig THEN ws.Shut(WebWs.cTooBig); RETURN END;
			total := hl + SHORT(pl);
			IF total > ws.bufLen THEN
				ws.EarlyUtf8(op, hl, maskAt, ws.bufLen - hl);
				IF ws.closing OR (ws.conn = NIL) THEN RETURN END;
				Grow(ws.buf, ws.bufLen, total);
				RETURN
			END;
			WebWs.Unmask(ws.buf^, maskAt, hl, SHORT(pl));
			IF op >= 8 THEN ws.Control(op, hl, SHORT(pl))
			ELSIF op = WebWs.opCont THEN
				IF ws.msgOp < 0 THEN ws.Shut(WebWs.cProtocol)
				ELSIF ws.msgLen + SHORT(pl) > ws.ep.maxMsg THEN ws.Shut(WebWs.cTooBig)
				ELSE
					Grow(ws.msg, ws.msgLen, ws.msgLen + SHORT(pl));
					FOR i := 0 TO SHORT(pl) - 1 DO ws.msg[ws.msgLen + i] := ws.buf[hl + i] END;
					INC(ws.msgLen, SHORT(pl));
					IF (ws.msgOp = WebWs.opText) & ~fin & ~ws.CheckMsg() THEN
						ws.Shut(WebWs.cBadData)	(* быстрый отказ: первое же плохое место *)
					ELSIF fin THEN
						i := ws.msgOp; ws.msgOp := -1;
						ws.Complete(ws.msg^, 0, ws.msgLen, i); ws.msgLen := 0
					END
				END
			ELSE	(* Text, Bin *)
				IF ws.msgOp >= 0 THEN ws.Shut(WebWs.cProtocol)
				ELSIF fin THEN ws.Complete(ws.buf^, hl, SHORT(pl), op)
				ELSE
					ws.msgOp := op; Grow(ws.msg, 0, SHORT(pl));
					FOR i := 0 TO SHORT(pl) - 1 DO ws.msg[i] := ws.buf[hl + i] END;
					ws.msgLen := SHORT(pl);
					ws.msgChk := 0;
					IF (op = WebWs.opText) & ~ws.CheckMsg() THEN ws.Shut(WebWs.cBadData) END
				END
			END;
			(* кадр съеден: сдвиг буфера *)
			IF (ws.conn # NIL) THEN
				FOR i := total TO ws.bufLen - 1 DO ws.buf[i - total] := ws.buf[i] END;
				DEC(ws.bufLen, total)
			END
		END
	END Parse;

	PROCEDURE (ws: Ws) Data* (c: WebServer.Conn; IN x: ARRAY OF BYTE; beg, len: INTEGER);
		VAR i: INTEGER;
	BEGIN
		IF ws.closing THEN RETURN END;
		ws.lastRx := Kernel.Time(); ws.pingAt := 0;
		Grow(ws.buf, ws.bufLen, ws.bufLen + len);
		FOR i := 0 TO len - 1 DO ws.buf[ws.bufLen + i] := x[beg + i] END;
		INC(ws.bufLen, len);
		IF ws.parsing THEN RETURN END;	(* вложенный вызов из PutRaw → Pump: разберёт внешний цикл *)
		ws.parsing := TRUE; ws.Parse; ws.parsing := FALSE
	END Data;

	PROCEDURE (ws: Ws) Closed* (c: WebServer.Conn);
		VAR ep: Endpoint; last: Ws;
	BEGIN
		ep := ws.ep;
		IF (ws.idx >= 0) & (ws.idx < ep.n) & (ep.list[ws.idx] = ws) THEN
			last := ep.list[ep.n - 1]; ep.list[ws.idx] := last; last.idx := ws.idx;
			ep.list[ep.n - 1] := NIL; DEC(ep.n)
		END;
		IF ws.closeCode = 0 THEN ws.closeCode := 1006 END;
		ws.conn := NIL;
		ep.l.Closed(ws)
	END Closed;

	(* --- сердцебиение --------------------------------------------------------------------------- *)

	PROCEDURE (a: Beat) Do;
		VAR i: INTEGER; now: LONGINT; ws: Ws; ep: Endpoint;
	BEGIN
		ep := a.ep; now := Kernel.Time();
		FOR i := ep.n - 1 TO 0 BY -1 DO
			IF i < ep.n THEN
				ws := ep.list[i];
				IF ~ws.closing THEN
					IF (ws.pingAt # 0) & (now - ws.pingAt > ep.pongMs) THEN ws.Shut(WebWs.cGoingAway)
					ELSIF (ws.pingAt = 0) & (ep.pingMs > 0) & (now - ws.lastRx > ep.pingMs) THEN
						ws.pingAt := now; ws.Ping
					END
				END
			END
		END;
		IF ep.tick # NIL THEN Services.DoLater(a, Services.Ticks() + Services.resolution DIV 2) END
	END Do;

	(* --- рукопожатие ---------------------------------------------------------------------------- *)

	PROCEDURE (ep: Endpoint) Serve* (c: WebServer.Conn);
		VAR w: WebServer.Work; b, n: INTEGER; key: ARRAY 64 OF SHORTCHAR; acc: ARRAY 40 OF SHORTCHAR;
			resp: ARRAY 256 OF BYTE; pos, i: INTEGER; ws: Ws; ok: BOOLEAN; nl: WsArr;
	BEGIN
		w := c.w;
		IF ~(c.HeaderValue("upgrade", b, n) & WebHttp.HasToken(w.in^, b, n, "websocket"))
				OR ~(c.HeaderValue("connection", b, n) & WebHttp.HasToken(w.in^, b, n, "upgrade")) THEN
			c.ReplyStr(400, "text/plain", "WebSocket upgrade required"); RETURN
		END;
		IF ~(c.HeaderValue("sec-websocket-version", b, n) & WebHttp.NameIs(w.in^, b, n, "13")) THEN
			c.AddHeader("Sec-WebSocket-Version", "13"); c.ReplyStr(426, "text/plain", "Upgrade Required"); RETURN
		END;
		IF ~c.HeaderValue("sec-websocket-key", b, n) OR (n # 24) THEN
			c.ReplyStr(400, "text/plain", "bad Sec-WebSocket-Key"); RETURN
		END;
		FOR i := 0 TO n - 1 DO key[i] := SHORT(CHR(w.in[b + i] MOD 256)) END;
		key[n] := 0X;
		WebWs.AcceptKey(key, acc);
		NEW(ws); ws.ep := ep; ws.msgOp := -1; ws.lastRx := Kernel.Time(); ws.conn := c;
		ws.idx := ep.n;
		IF ep.n = LEN(ep.list^) THEN
			NEW(nl, 2 * ep.n);
			FOR i := 0 TO ep.n - 1 DO nl[i] := ep.list[i] END;
			ep.list := nl
		END;
		ep.list[ep.n] := ws; INC(ep.n); INC(ep.opened);
		pos := 0;
		ok := WebHttp.Put(resp, pos, "HTTP/1.1 101 Switching Protocols" + 0DX + 0AX + "Upgrade: websocket" + 0DX + 0AX
			+ "Connection: Upgrade" + 0DX + 0AX + "Sec-WebSocket-Accept: ")
			& WebHttp.Put(resp, pos, acc) & WebHttp.PutCrlf(resp, pos) & WebHttp.PutCrlf(resp, pos);
		c.Upgrade(ws);
		c.PutRaw(resp, 0, pos);
		IF ep.tick = NIL THEN
			NEW(ep.tick); ep.tick.ep := ep;
			Services.DoLater(ep.tick, Services.Ticks() + Services.resolution DIV 2)
		END;
		ep.l.Open(ws)
	END Serve;

	PROCEDURE NewEndpoint* (l: Listener): Endpoint;
		VAR ep: Endpoint;
	BEGIN
		NEW(ep); ep.l := l; ep.maxMsg := defMaxMsg; ep.pingMs := 30000; ep.pongMs := 10000;
		NEW(ep.list, 16);
		RETURN ep
	END NewEndpoint;

END WebWsServer.

MODULE WebH2Client;
(** Клиент HTTP/2 (RFC 9113) для задач: запрос «блокирует» задачу, не главный цикл (как WebClient).

	- https:// — TLS (WebTls) с ALPN h2, сертификат сервера проверяется; http:// — h2c по приглашению клиента (Open) или по
	  Upgrade (OpenUpgrade, RFC 7540, 3.2);
	- одно соединение — много последовательных запросов (Do); окна управления потоком в обе стороны, SETTINGS, PING, GOAWAY,
	  RST_STREAM, CONTINUATION; промежуточные ответы 1xx пропускаются (число — Response.interim), заключительные поля —
	  Response.trailers; Server Push выключен (SETTINGS_ENABLE_PUSH = 0);
	- расширенный CONNECT (RFC 8441): OpenTunnel открывает поток «CONNECT :protocol websocket», байты потока — Stream.Write и
	  Stream.Read; кадры WebSocket собирает вызывающий (WebWs);
	- сжатие (ADR 0202): ответ с Content-Encoding распаковывается; тело запроса сжимается по reqEnc/reqMin (как WebClient),
	  ответ 415 на сжатое тело — один повтор без сжатия;
	- три срока: соединение (connectMs), ожидание данных (readMs), весь запрос (totalMs).

	Вызывать только из задачи (Tasks). Один поток запроса за раз; туннели можно держать открытыми рядом с запросами. *)

	IMPORT S := SYSTEM, Kernel, Tasks, Poller, AsyncIO, CommStreams, CommTCP, CryptoTLS, WebHttp, WebHpack, WebTls, WebEncoding;

	CONST
		(* Response.err, результаты операций *)
		ok* = 0; errUrl* = 1; errConnect* = 2; errTimeout* = 3; errProto* = 4; errTooBig* = 5; errClosed* = 6;
		errReset* = 7; errGoaway* = 8; errUnsupported* = 9; errNotH2* = 10;
		errEncoding* = 11;							(* Content-Encoding заявлен (gzip, deflate, br, zstd), но тело не распаковывается *)

		tData = 0; tHeaders = 1; tPriority = 2; tRst = 3; tSettings = 4; tPush = 5; tPing = 6; tGoaway = 7;
		tWindow = 8; tCont = 9;
		flEnd = 1; flAck = 1; flEndHdr = 4; flPadded = 8; flPrio = 32;

		maxStreams = 16;
		recvFrame = 16384;				(* наибольший кадр, который принимаем (значение по умолчанию) *)
		ourWindow = 1048576;				(* SETTINGS_INITIAL_WINDOW_SIZE клиента *)
		winMax = 7FFFFFFFH;
		defBody = 16 * 1024 * 1024;
		upgradeSettings = "AAIAAAAAAAQAEAAA";	(* base64url: ENABLE_PUSH = 0, INITIAL_WINDOW_SIZE = 1048576 *)

		(* состояние потока *)
		stOpen = 0; stEnded = 1; stReset = 2;

		mutNoPeerLimit* = 0;		(** порча (для тестов): SETTINGS_HEADER_TABLE_SIZE сервера не доходит до кодировщика *)

	TYPE
		Bytes* = POINTER TO ARRAY OF BYTE;

		Response* = POINTER TO RECORD
			err-: INTEGER;
			status-: INTEGER;
			head-: Bytes; headLen-: INTEGER;			(* поля ответа строками «имя: значение» CRLF, имена строчные *)
			body-: Bytes; bodyLen-: INTEGER;
			trailers-: Bytes; trailLen-: INTEGER;		(* заключительные поля так же *)
			interim-: INTEGER;							(* промежуточных ответов 1xx *)
			decoded-: BOOLEAN							(* тело распаковано по Content-Encoding (поля Content-Encoding и Content-Length сняты) *)
		END;

		(** Поток HTTP/2: запрос с ответом или туннель расширенного CONNECT. *)
		Stream* = POINTER TO RECORD
			conn: Conn;
			id: INTEGER;
			state: INTEGER;
			resetCode: INTEGER;
			sendWin: LONGINT;
			recvPend: INTEGER;
			gotFinal: BOOLEAN;				(* окончательные заголовки ответа получены *)
			failed: INTEGER;				(* ok или errTooBig *)
			r: Response;
			tunnel: BOOLEAN;
			rx: Bytes; rxPos, rxLen: INTEGER	(* туннель: принятые, ещё не прочитанные байты *)
		END;

		Conn* = POINTER TO RECORD
			s: CommStreams.Stream;
			authority: ARRAY 160 OF SHORTCHAR;
			scheme: ARRAY 8 OF SHORTCHAR;
			readMs*, totalMs*: LONGINT;
			maxBody*: INTEGER;
			compress*: BOOLEAN;							(* просить gzip, deflate, br и zstd и распаковывать ответ; по умолчанию да (ADR 0128, 0202) *)
			reqEnc*, reqMin*: INTEGER;				(* сжатие тела запроса: кодирование (WebEncoding, none — нет) и наименьшая длина тела *)
			codec: WebEncoding.Codec;
			connectProto-: BOOLEAN;			(* сервер объявил SETTINGS_ENABLE_CONNECT_PROTOCOL *)
			gotSettings: BOOLEAN;
			goaway-: INTEGER;				(* код GOAWAY сервера; -1 — не было *)
			goawayLast-: INTEGER;
			closed-: BOOLEAN;
			requests-: INTEGER;
			rx: Bytes; rxPos, rxEnd: INTEGER;
			dec: WebHpack.Decoder;
			he: WebHpack.Encoder;			(* динамическая таблица заголовков запросов (ADR 0133), одна на соединение *)
			headBlock-: INTEGER;			(* длина блока заголовков последнего запроса, байт *)
			fields: WebHpack.Fields;
			sendWin, peerInit: LONGINT;
			peerMax: INTEGER;
			recvPend: INTEGER;
			streams: ARRAY maxStreams OF Stream;
			nstreams: INTEGER;
			nextId: INTEGER;
			hb: Bytes; hbLen: INTEGER; hbStream, hbFlags: INTEGER;
			enc: Bytes;
			out: ARRAY 9 + 16384 OF BYTE
		END;

	VAR
		mutations*: SET;	(** порчи для тестов *)

	PROCEDURE B (x: INTEGER): BYTE;
	BEGIN RETURN S.VAL(BYTE, x)
	END B;

	PROCEDURE Put32 (VAR b: ARRAY OF BYTE; pos, v: INTEGER);
	BEGIN
		b[pos] := B(ASH(v, -24) MOD 256); b[pos + 1] := B(ASH(v, -16) MOD 256);
		b[pos + 2] := B(ASH(v, -8) MOD 256); b[pos + 3] := B(v MOD 256)
	END Put32;

	PROCEDURE Get32 (IN b: ARRAY OF BYTE; pos: INTEGER): INTEGER;
		(* 31 бит: старший бит отбрасывается *)
	BEGIN
		RETURN (((b[pos] MOD 128) * 256 + b[pos + 1] MOD 256) * 256 + b[pos + 2] MOD 256) * 256 + b[pos + 3] MOD 256
	END Get32;

	PROCEDURE Left (deadline: LONGINT): LONGINT;
		VAR l: LONGINT;
	BEGIN
		l := deadline - Kernel.Time();
		IF l < 0 THEN l := 0 END;
		RETURN l
	END Left;

	PROCEDURE Min (a, b: LONGINT): LONGINT;
	BEGIN
		IF a < b THEN RETURN a ELSE RETURN b END
	END Min;

	PROCEDURE Grow (VAR b: Bytes; used, need: INTEGER);
		VAR nb: Bytes; n: INTEGER;
	BEGIN
		IF (b # NIL) & (LEN(b^) >= need) THEN RETURN END;
		n := 1024;
		IF b # NIL THEN n := 2 * LEN(b^) END;
		WHILE n < need DO n := 2 * n END;
		NEW(nb, n);
		IF used > 0 THEN S.MOVE(S.ADR(b[0]), S.ADR(nb[0]), used) END;
		b := nb
	END Grow;

	(* --- ввод-вывод со сроками ------------------------------------------------------------------ *)

	PROCEDURE (c: Conn) WriteAll (IN x: ARRAY OF BYTE; len: INTEGER; deadline: LONGINT): INTEGER, NEW;
		VAR k, w, fd: INTEGER; l: LONGINT;
	BEGIN
		k := 0;
		WHILE k < len DO
			c.s.WriteBytes(x, k, len - k, w); INC(k, w);
			IF k < len THEN
				IF ~c.s.IsConnected() THEN c.closed := TRUE; RETURN errClosed END;
				l := Left(deadline);
				IF l = 0 THEN RETURN errTimeout END;
				fd := c.s.Handle();
				IF fd < 0 THEN Tasks.Sleep(1) ELSE AsyncIO.WaitFdFor(fd, Poller.Out, Min(l, 1000)) END
			END
		END;
		RETURN ok
	END WriteAll;

	PROCEDURE (c: Conn) Fill (deadline: LONGINT): INTEGER, NEW;
		(* дочитать хотя бы байт в c.rx; ok / errTimeout / errClosed *)
		VAR n, fd: INTEGER; left: LONGINT;
	BEGIN
		IF c.rxPos > 0 THEN
			IF c.rxPos < c.rxEnd THEN S.MOVE(S.ADR(c.rx[c.rxPos]), S.ADR(c.rx[0]), c.rxEnd - c.rxPos) END;
			DEC(c.rxEnd, c.rxPos); c.rxPos := 0
		END;
		Grow(c.rx, c.rxEnd, c.rxEnd + 1);
		IF c.rxEnd = LEN(c.rx^) THEN Grow(c.rx, c.rxEnd, 2 * c.rxEnd) END;
		LOOP
			c.s.ReadBytes(c.rx^, c.rxEnd, LEN(c.rx^) - c.rxEnd, n);
			IF n > 0 THEN INC(c.rxEnd, n); RETURN ok END;
			IF ~c.s.IsConnected() THEN c.closed := TRUE; RETURN errClosed END;
			left := Left(deadline);
			IF left = 0 THEN RETURN errTimeout END;
			fd := c.s.Handle();
			IF fd < 0 THEN Tasks.Sleep(1) ELSE AsyncIO.WaitFdFor(fd, Poller.In, left) END
		END
	END Fill;

	(* --- кадры --------------------------------------------------------------------------------- *)

	PROCEDURE (c: Conn) Send (typ, flags, sid, n: INTEGER; deadline: LONGINT): INTEGER, NEW;
		(* кадр с нагрузкой c.out[9, 9+n) *)
	BEGIN
		c.out[0] := B(ASH(n, -16) MOD 256); c.out[1] := B(ASH(n, -8) MOD 256); c.out[2] := B(n MOD 256);
		c.out[3] := B(typ); c.out[4] := B(flags); Put32(c.out, 5, sid);
		RETURN c.WriteAll(c.out, 9 + n, deadline)
	END Send;

	PROCEDURE (c: Conn) Window (sid, inc: INTEGER; deadline: LONGINT), NEW;
		VAR res: INTEGER;
	BEGIN
		Put32(c.out, 9, inc); res := c.Send(tWindow, 0, sid, 4, deadline)
	END Window;

	PROCEDURE (c: Conn) Rst (sid, code: INTEGER; deadline: LONGINT), NEW;
		VAR res: INTEGER;
	BEGIN
		Put32(c.out, 9, code); res := c.Send(tRst, 0, sid, 4, deadline)
	END Rst;

	PROCEDURE (c: Conn) Find (id: INTEGER): Stream, NEW;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO c.nstreams - 1 DO
			IF c.streams[i].id = id THEN RETURN c.streams[i] END
		END;
		RETURN NIL
	END Find;

	PROCEDURE (c: Conn) Unlist (st: Stream), NEW;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO c.nstreams - 1 DO
			IF c.streams[i] = st THEN
				c.streams[i] := c.streams[c.nstreams - 1]; c.streams[c.nstreams - 1] := NIL; DEC(c.nstreams);
				RETURN
			END
		END
	END Unlist;

	PROCEDURE AddLine (VAR b: Bytes; VAR len: INTEGER; IN f: WebHpack.Fields; i: INTEGER);
		(* поле i строкой «имя: значение» CRLF в b *)
		VAR need: INTEGER;
	BEGIN
		need := len + f.nl[i] + f.vl[i] + 4;
		Grow(b, len, need);
		S.MOVE(S.ADR(f.buf[f.nb[i]]), S.ADR(b[len]), f.nl[i]); INC(len, f.nl[i]);
		b[len] := 58; b[len + 1] := 32; INC(len, 2);
		IF f.vl[i] > 0 THEN S.MOVE(S.ADR(f.buf[f.vb[i]]), S.ADR(b[len]), f.vl[i]); INC(len, f.vl[i]) END;
		b[len] := 13; b[len + 1] := 10; INC(len, 2)
	END AddLine;

	PROCEDURE (c: Conn) Block (deadline: LONGINT): INTEGER, NEW;
		(* блок заголовков c.hb[0, hbLen) целиком: разбор и запись в поток *)
		VAR st: Stream; res, i, k, status: INTEGER; r: Response; endStream: BOOLEAN;
	BEGIN
		c.fields.Clear;
		res := c.dec.Decode(c.hb^, 0, c.hbLen, c.fields);
		IF res # WebHpack.ok THEN RETURN errProto END;
		st := c.Find(c.hbStream);
		endStream := ODD(c.hbFlags);
		c.hbStream := 0;
		IF st = NIL THEN RETURN ok END;		(* поток уже сброшен нами; состояние сжатия обновлено, поля не нужны *)
		r := st.r;
		status := -1;
		FOR i := 0 TO c.fields.n - 1 DO
			IF (c.fields.nl[i] = 7) & WebHttp.NameIs(c.fields.buf^, c.fields.nb[i], 7, ":status") THEN
				status := 0;
				FOR k := 0 TO c.fields.vl[i] - 1 DO
					status := status * 10 + (c.fields.buf[c.fields.vb[i] + k] MOD 256 - 48)
				END
			END
		END;
		IF status < 0 THEN
			(* без :status — заключительные поля, после окончательных заголовков *)
			IF ~st.gotFinal THEN RETURN errProto END;
			FOR i := 0 TO c.fields.n - 1 DO
				IF c.fields.buf[c.fields.nb[i]] # 58 THEN AddLine(r.trailers, r.trailLen, c.fields, i) END
			END
		ELSIF status < 200 THEN
			INC(r.interim)
		ELSE
			IF st.gotFinal THEN RETURN errProto END;
			st.gotFinal := TRUE; r.status := status;
			FOR i := 0 TO c.fields.n - 1 DO
				IF c.fields.buf[c.fields.nb[i]] # 58 THEN AddLine(r.head, r.headLen, c.fields, i) END
			END
		END;
		IF endStream THEN st.state := stEnded END;
		RETURN ok
	END Block;

	PROCEDURE (c: Conn) OnData (flags, sid, p0, len: INTEGER; deadline: LONGINT): INTEGER, NEW;
		VAR st: Stream; pad, dl, k: INTEGER; r: Response;
	BEGIN
		IF sid = 0 THEN RETURN errProto END;
		dl := len; k := p0; pad := 0;
		IF flags DIV flPadded MOD 2 = 1 THEN
			IF len < 1 THEN RETURN errProto END;
			pad := c.rx[p0] MOD 256; INC(k); dl := len - 1;
			IF pad > dl THEN RETURN errProto END;
			dl := dl - pad
		END;
		INC(c.recvPend, len);
		IF c.recvPend >= ourWindow DIV 4 THEN c.Window(0, c.recvPend, deadline); c.recvPend := 0 END;
		st := c.Find(sid);
		IF st = NIL THEN RETURN ok END;
		IF st.state # stOpen THEN RETURN ok END;
		IF dl > 0 THEN
			IF st.tunnel THEN
				Grow(st.rx, st.rxLen, st.rxLen + dl);
				S.MOVE(S.ADR(c.rx[k]), S.ADR(st.rx[st.rxLen]), dl); INC(st.rxLen, dl)
			ELSE
				r := st.r;
				IF r.bodyLen + dl > c.maxBody THEN
					st.failed := errTooBig; st.state := stReset;
					c.Rst(sid, 8, deadline);		(* CANCEL *)
					RETURN ok
				END;
				Grow(r.body, r.bodyLen, r.bodyLen + dl);
				S.MOVE(S.ADR(c.rx[k]), S.ADR(r.body[r.bodyLen]), dl); INC(r.bodyLen, dl)
			END
		END;
		IF flags DIV flEnd MOD 2 = 1 THEN st.state := stEnded
		ELSE
			INC(st.recvPend, len);
			IF st.recvPend >= ourWindow DIV 4 THEN c.Window(sid, st.recvPend, deadline); st.recvPend := 0 END
		END;
		RETURN ok
	END OnData;

	PROCEDURE (c: Conn) OnSettings (flags, p0, len: INTEGER; deadline: LONGINT): INTEGER, NEW;
		VAR i, id, v, k: INTEGER; delta: LONGINT; st: Stream;
	BEGIN
		IF flags DIV flAck MOD 2 = 1 THEN RETURN ok END;
		IF len MOD 6 # 0 THEN RETURN errProto END;
		c.gotSettings := TRUE;
		FOR i := 0 TO len DIV 6 - 1 DO
			k := p0 + 6 * i;
			id := (c.rx[k] MOD 256) * 256 + c.rx[k + 1] MOD 256;
			v := (((c.rx[k + 2] MOD 256) * 256 + c.rx[k + 3] MOD 256) * 256 + c.rx[k + 4] MOD 256) * 256 + c.rx[k + 5] MOD 256;
			IF id = 1 THEN
				IF ~(mutNoPeerLimit IN mutations) THEN c.he.SetPeerLimit(v) END		(* SETTINGS_HEADER_TABLE_SIZE сервера: размер таблицы кодировщика (больше 2^31-1 — не больше tableMax) *)
			ELSIF id = 4 THEN
				IF v < 0 THEN RETURN errProto END;
				delta := v - c.peerInit; c.peerInit := v;
				FOR k := 0 TO c.nstreams - 1 DO
					st := c.streams[k];
					st.sendWin := st.sendWin + delta;
					IF st.sendWin > winMax THEN RETURN errProto END
				END
			ELSIF id = 5 THEN
				IF (v < 16384) OR (v > 16777215) THEN RETURN errProto END;
				IF v > 16384 THEN v := 16384 END;
				c.peerMax := v
			ELSIF id = 8 THEN
				IF (v < 0) OR (v > 1) THEN RETURN errProto END;
				c.connectProto := v = 1
			END
		END;
		RETURN c.Send(tSettings, flAck, 0, 0, deadline)
	END OnSettings;

	PROCEDURE (c: Conn) Parse (deadline: LONGINT): INTEGER, NEW;
		(* разобрать все целые кадры в c.rx; ok — без ошибки соединения *)
		VAR len, typ, flags, sid, p0, e, pad, k, res, i, code: INTEGER; st: Stream;
	BEGIN
		WHILE c.rxEnd - c.rxPos >= 9 DO
			len := ((c.rx[c.rxPos] MOD 256) * 256 + c.rx[c.rxPos + 1] MOD 256) * 256 + c.rx[c.rxPos + 2] MOD 256;
			IF len > recvFrame THEN RETURN errProto END;
			IF c.rxEnd - c.rxPos < 9 + len THEN RETURN ok END;
			typ := c.rx[c.rxPos + 3] MOD 256; flags := c.rx[c.rxPos + 4] MOD 256;
			sid := Get32(c.rx^, c.rxPos + 5);
			p0 := c.rxPos + 9; e := p0 + len;
			IF (c.hbStream # 0) & (typ # tCont) THEN RETURN errProto END;
			CASE typ OF
				tData: res := c.OnData(flags, sid, p0, len, deadline)
			| tHeaders:
					IF sid = 0 THEN RETURN errProto END;
					pad := 0; k := p0;
					IF flags DIV flPadded MOD 2 = 1 THEN IF len < 1 THEN RETURN errProto END; pad := c.rx[k] MOD 256; INC(k) END;
					IF flags DIV flPrio MOD 2 = 1 THEN INC(k, 5) END;
					IF k + pad > e THEN RETURN errProto END;
					c.hbStream := sid; c.hbFlags := flags; c.hbLen := 0;
					Grow(c.hb, 0, e - pad - k + 1);
					IF e - pad - k > 0 THEN S.MOVE(S.ADR(c.rx[k]), S.ADR(c.hb[0]), e - pad - k) END;
					c.hbLen := e - pad - k;
					res := ok;
					IF flags DIV flEndHdr MOD 2 = 1 THEN res := c.Block(deadline) END
			| tCont:
					IF (c.hbStream = 0) OR (sid # c.hbStream) THEN RETURN errProto END;
					IF c.hbLen + len > 262144 THEN RETURN errProto END;
					Grow(c.hb, c.hbLen, c.hbLen + len);
					IF len > 0 THEN S.MOVE(S.ADR(c.rx[p0]), S.ADR(c.hb[c.hbLen]), len) END;
					INC(c.hbLen, len);
					res := ok;
					IF flags DIV flEndHdr MOD 2 = 1 THEN res := c.Block(deadline) END
			| tPriority: res := ok
			| tRst:
					IF (sid = 0) OR (len # 4) THEN RETURN errProto END;
					st := c.Find(sid);
					IF st # NIL THEN st.state := stReset; st.resetCode := Get32(c.rx^, p0) END;
					res := ok
			| tSettings:
					IF sid # 0 THEN RETURN errProto END;
					res := c.OnSettings(flags, p0, len, deadline)
			| tPush: RETURN errProto	(* ENABLE_PUSH = 0 *)
			| tPing:
					IF (sid # 0) OR (len # 8) THEN RETURN errProto END;
					res := ok;
					IF flags DIV flAck MOD 2 = 0 THEN
						S.MOVE(S.ADR(c.rx[p0]), S.ADR(c.out[9]), 8);
						res := c.Send(tPing, flAck, 0, 8, deadline)
					END
			| tGoaway:
					IF (sid # 0) OR (len < 8) THEN RETURN errProto END;
					c.goawayLast := Get32(c.rx^, p0); code := Get32(c.rx^, p0 + 4); c.goaway := code;
					FOR i := 0 TO c.nstreams - 1 DO
						st := c.streams[i];
						IF (st.id > c.goawayLast) & (st.state = stOpen) THEN st.state := stReset; st.resetCode := 7 END
					END;
					res := ok
			| tWindow:
					IF len # 4 THEN RETURN errProto END;
					k := Get32(c.rx^, p0);
					res := ok;
					IF k = 0 THEN RETURN errProto END;
					IF sid = 0 THEN
						c.sendWin := c.sendWin + k;
						IF c.sendWin > winMax THEN RETURN errProto END
					ELSE
						st := c.Find(sid);
						IF st # NIL THEN
							st.sendWin := st.sendWin + k;
							IF st.sendWin > winMax THEN RETURN errProto END
						END
					END
			ELSE res := ok
			END;
			IF res # ok THEN RETURN res END;
			c.rxPos := e
		END;
		RETURN ok
	END Parse;

	PROCEDURE (c: Conn) Step (deadline: LONGINT): INTEGER, NEW;
		(* прочитать, что пришло, и разобрать; результат ok, errTimeout, errClosed, errProto *)
		VAR res: INTEGER;
	BEGIN
		res := c.Fill(deadline);
		IF res # ok THEN RETURN res END;
		res := c.Parse(deadline);
		IF res = errProto THEN
			Put32(c.out, 9, 0); Put32(c.out, 13, 1);
			IF c.Send(tGoaway, 0, 0, 8, Kernel.Time() + 200) = ok THEN END;
			c.s.Close; c.closed := TRUE
		END;
		RETURN res
	END Step;

	(* --- запрос ------------------------------------------------------------------------------- *)

	PROCEDURE (c: Conn) NewStream (tunnel: BOOLEAN): Stream, NEW;
		VAR st: Stream;
	BEGIN
		NEW(st); st.conn := c; st.id := c.nextId; INC(c.nextId, 2);
		st.sendWin := c.peerInit; st.tunnel := tunnel;
		NEW(st.r);
		c.streams[c.nstreams] := st; INC(c.nstreams);
		RETURN st
	END NewStream;

	PROCEDURE (c: Conn) SendBlock (sid, hl: INTEGER; endStream: BOOLEAN; deadline: LONGINT): INTEGER, NEW;
		(* блок c.enc[0, hl) кадрами HEADERS и CONTINUATION *)
		VAR pos, n, typ, fl, res: INTEGER;
	BEGIN
		pos := 0; typ := tHeaders;
		REPEAT
			n := hl - pos; IF n > c.peerMax THEN n := c.peerMax END;
			S.MOVE(S.ADR(c.enc[pos]), S.ADR(c.out[9]), n);
			INC(pos, n);
			fl := 0;
			IF pos = hl THEN fl := flEndHdr END;
			IF (typ = tHeaders) & endStream THEN fl := fl + flEnd END;
			res := c.Send(typ, fl, sid, n, deadline);
			IF res # ok THEN RETURN res END;
			typ := tCont
		UNTIL pos >= hl;
		RETURN ok
	END SendBlock;

	PROCEDURE HasField (IN lines, name: ARRAY OF SHORTCHAR): BOOLEAN;
		(* среди строк «Имя: значение» CRLF есть поле name (строчные буквы), регистр не важен *)
		VAR i, j, c: INTEGER;
	BEGIN
		i := 0;
		WHILE lines[i] # 0X DO
			j := 0;
			LOOP
				IF name[j] = 0X THEN IF lines[i + j] = ":" THEN RETURN TRUE END; EXIT END;
				c := ORD(lines[i + j]); IF (c >= 65) & (c <= 90) THEN INC(c, 32) END;
				IF c # ORD(name[j]) THEN EXIT END;
				INC(j)
			END;
			WHILE (lines[i] # 0X) & (lines[i] # 0AX) DO INC(i) END;
			IF lines[i] = 0AX THEN INC(i) END
		END;
		RETURN FALSE
	END HasField;

	PROCEDURE (c: Conn) EncodeHead1 (IN method, path, protocol, extra, cenc: ARRAY OF SHORTCHAR; bodyLen: INTEGER;
			OUT hl: INTEGER): BOOLEAN, NEW;
		(* :method :scheme :path :authority [:protocol], user-agent и строки extra «Имя: значение» CRLF в c.enc *)
		VAR ok1: BOOLEAN; i, ns, ne, vs, ve: INTEGER; nm, vl: ARRAY 256 OF SHORTCHAR; k: INTEGER; num: ARRAY 16 OF SHORTCHAR;
	BEGIN
		hl := 0;
		IF c.enc = NIL THEN NEW(c.enc, 65536) END;
		ok1 := c.he.BeginBlock(c.enc^, hl)
			& c.he.EncodeStr(c.enc^, hl, ":method", method) & c.he.EncodeStr(c.enc^, hl, ":scheme", c.scheme)
			& c.he.EncodeStr(c.enc^, hl, ":path", path) & c.he.EncodeStr(c.enc^, hl, ":authority", c.authority);
		IF protocol # "" THEN ok1 := ok1 & c.he.EncodeStr(c.enc^, hl, ":protocol", protocol) END;
		ok1 := ok1 & c.he.EncodeStr(c.enc^, hl, "user-agent", "abb-h2client");
		IF c.compress & ~HasField(extra, "accept-encoding") THEN
			ok1 := ok1 & c.he.EncodeStr(c.enc^, hl, "accept-encoding", "gzip, deflate, br, zstd")
		END;
		IF cenc # "" THEN ok1 := ok1 & c.he.EncodeStr(c.enc^, hl, "content-encoding", cenc) END;
		IF (bodyLen > 0) OR (method = "POST") OR (method = "PUT") THEN
			k := 0; i := bodyLen;
			REPEAT num[k] := SHORT(CHR(48 + i MOD 10)); i := i DIV 10; INC(k) UNTIL i = 0;
			FOR i := 0 TO k - 1 DO vl[i] := num[k - 1 - i] END;
			vl[k] := 0X;
			ok1 := ok1 & c.he.EncodeStr(c.enc^, hl, "content-length", vl)
		END;
		(* extra *)
		i := 0;
		WHILE ok1 & (extra[i] # 0X) DO
			ns := i;
			WHILE (extra[i] # 0X) & (extra[i] # ":") DO INC(i) END;
			IF extra[i] = 0X THEN RETURN FALSE END;
			ne := i; INC(i);
			WHILE extra[i] = " " DO INC(i) END;
			vs := i;
			WHILE (extra[i] # 0X) & (extra[i] # 0DX) DO INC(i) END;
			ve := i;
			IF (ne - ns >= LEN(nm)) OR (ve - vs >= LEN(vl)) THEN RETURN FALSE END;
			FOR k := 0 TO ne - ns - 1 DO
				nm[k] := extra[ns + k];
				IF (nm[k] >= "A") & (nm[k] <= "Z") THEN nm[k] := SHORT(CHR(ORD(nm[k]) + 32)) END
			END;
			nm[ne - ns] := 0X;
			FOR k := 0 TO ve - vs - 1 DO vl[k] := extra[vs + k] END;
			vl[ve - vs] := 0X;
			IF extra[i] = 0DX THEN INC(i) END;
			IF extra[i] = 0AX THEN INC(i) END;
			ok1 := c.he.EncodeStr(c.enc^, hl, nm, vl)
		END;
		RETURN ok1
	END EncodeHead1;

	PROCEDURE (c: Conn) EncodeHead (IN method, path, protocol, extra, cenc: ARRAY OF SHORTCHAR; bodyLen: INTEGER;
			OUT hl: INTEGER): BOOLEAN, NEW;
		(* Блок оборван посередине (заголовок не поместился), его поля уже могли лечь в таблицу, а до сервера блок не
		   дойдёт: таблицей больше не пользуемся. Блоки уходят по порядку кодирования: запрос после EncodeHead сразу
		   отправляется (SendBlock), соединение — на одну задачу. *)
		VAR ok: BOOLEAN;
	BEGIN
		ok := c.EncodeHead1(method, path, protocol, extra, cenc, bodyLen, hl);
		IF ok THEN c.headBlock := hl ELSE c.he.Poison END;
		RETURN ok
	END EncodeHead;

	PROCEDURE (c: Conn) EncodedFields* (): INTEGER, NEW;
		(** Записей в динамической таблице кодировщика (мера: запросы сжимаются). *)
	BEGIN
		RETURN c.he.Count()
	END EncodedFields;

	PROCEDURE (c: Conn) SendBody (st: Stream; IN body: ARRAY OF BYTE; len: INTEGER; deadline: LONGINT): INTEGER, NEW;
		(* DATA с учётом окон потока и соединения; последний кадр с END_STREAM *)
		VAR sent, k, res: INTEGER; w: LONGINT;
	BEGIN
		sent := 0;
		IF len = 0 THEN RETURN c.Send(tData, flEnd, st.id, 0, deadline) END;
		WHILE sent < len DO
			IF st.state # stOpen THEN RETURN ok END;		(* ответ пришёл раньше конца тела или поток сброшен *)
			w := st.sendWin; IF c.sendWin < w THEN w := c.sendWin END;
			k := len - sent; IF k > c.peerMax THEN k := c.peerMax END;
			IF k > w THEN k := SHORT(w) END;
			IF k > 0 THEN
				S.MOVE(S.ADR(body[sent]), S.ADR(c.out[9]), k);
				IF sent + k = len THEN res := c.Send(tData, flEnd, st.id, k, deadline)
				ELSE res := c.Send(tData, 0, st.id, k, deadline) END;
				IF res # ok THEN RETURN res END;
				DEC(st.sendWin, k); DEC(c.sendWin, k); INC(sent, k)
			ELSE
				res := c.Step(deadline);		(* ждём WINDOW_UPDATE *)
				IF res # ok THEN RETURN res END
			END
		END;
		RETURN ok
	END SendBody;

	PROCEDURE (c: Conn) Fin (st: Stream; res: INTEGER): INTEGER, NEW;
		(* ошибка ответа потока по его состоянию *)
	BEGIN
		IF res # ok THEN RETURN res END;
		IF st.failed # ok THEN RETURN st.failed END;
		IF st.state = stReset THEN RETURN errReset END;
		RETURN ok
	END Fin;

	PROCEDURE (r: Response) Header* (IN name: ARRAY OF SHORTCHAR; OUT beg, len: INTEGER): BOOLEAN, NEW;
		(** Значение поля ответа в r.head[beg, beg+len). *)
		VAR i, e, c: INTEGER;
	BEGIN
		i := 0;
		WHILE i < r.headLen DO
			e := i; WHILE (e < r.headLen) & (r.head[e] # 13) DO INC(e) END;
			c := i; WHILE (c < e) & (r.head[c] # 58) DO INC(c) END;
			IF (c < e) & WebHttp.NameIs(r.head^, i, c - i, name) THEN
				beg := c + 2; len := e - beg;
				RETURN TRUE
			END;
			i := e + 2
		END;
		RETURN FALSE
	END Header;

	PROCEDURE (c: Conn) Decode (r: Response; IN headers: ARRAY OF SHORTCHAR; isHead: BOOLEAN): INTEGER, NEW;
		(* тело по Content-Encoding (gzip, deflate, br, zstd); поля Content-Encoding и Content-Length снимаются *)
		VAR b, n, fmt, res, i, k, e, hl, c1: INTEGER; nb, nh: Bytes;
	BEGIN
		IF ~c.compress OR HasField(headers, "accept-encoding") OR isHead OR (r.bodyLen = 0) THEN RETURN ok END;
		IF ~r.Header("content-encoding", b, n) THEN RETURN ok END;
		fmt := WebEncoding.Parse(r.head^, b, n);
		IF fmt <= 0 THEN RETURN ok END;
		IF c.codec = NIL THEN c.codec := WebEncoding.NewCodec() END;
		res := c.codec.Decode(fmt, r.body^, 0, r.bodyLen, c.maxBody);
		IF res = WebEncoding.errTooBig THEN RETURN errTooBig END;
		IF res # WebEncoding.ok THEN RETURN errEncoding END;
		n := c.codec.outLen;
		NEW(nb, n + 1);
		IF n > 0 THEN FOR i := 0 TO n - 1 DO nb[i] := c.codec.out[c.codec.outBeg + i] END END;
		r.body := nb; r.bodyLen := n; r.decoded := TRUE;
		NEW(nh, r.headLen + 1); hl := 0; i := 0;
		WHILE i < r.headLen DO
			e := i; WHILE (e < r.headLen) & (r.head[e] # 13) DO INC(e) END;
			k := i; WHILE (k < e) & (r.head[k] # 58) DO INC(k) END;
			IF ~((k < e) & (WebHttp.NameIs(r.head^, i, k - i, "content-encoding") OR WebHttp.NameIs(r.head^, i, k - i, "content-length"))) THEN
				FOR c1 := i TO e + 1 DO IF c1 < r.headLen THEN nh[hl] := r.head[c1]; INC(hl) END END
			END;
			i := e + 2
		END;
		r.head := nh; r.headLen := hl;
		RETURN ok
	END Decode;

	PROCEDURE (c: Conn) Zips (IN headers: ARRAY OF SHORTCHAR; bodyLen: INTEGER): BOOLEAN, NEW;
		(* тело запроса сжимается: задано reqEnc, тело не короче reqMin, своего Content-Encoding нет (как WebClient) *)
	BEGIN
		RETURN (c.reqEnc > WebEncoding.none) & (bodyLen > 0) & (bodyLen >= c.reqMin) & ~HasField(headers, "content-encoding")
	END Zips;

	PROCEDURE (c: Conn) Do1 (IN method, path, headers: ARRAY OF SHORTCHAR; IN body: ARRAY OF BYTE;
			bodyLen: INTEGER; zip: BOOLEAN): Response, NEW;
		(* один обмен; zip — тело сжимается reqEnc (буфер кодека, тот же, что распаковывает ответ: тело уходит раньше) *)
		VAR st: Stream; r: Response; hl, res, sendLen: INTEGER; deadline: LONGINT; ename: ARRAY 16 OF SHORTCHAR;
	BEGIN
		NEW(r);
		IF c.closed THEN r.err := errClosed; RETURN r END;
		IF c.goaway >= 0 THEN r.err := errGoaway; RETURN r END;
		deadline := Kernel.Time() + c.totalMs;
		sendLen := bodyLen; ename := "";
		IF zip THEN
			IF c.codec = NIL THEN c.codec := WebEncoding.NewCodec() END;
			c.codec.Encode(c.reqEnc, 6, body, 0, bodyLen);
			sendLen := c.codec.outLen; WebEncoding.Name(c.reqEnc, ename)
		END;
		IF ~c.EncodeHead(method, path, "", headers, ename, sendLen, hl) THEN r.err := errUrl; RETURN r END;
		st := c.NewStream(FALSE);
		INC(c.requests);
		res := c.SendBlock(st.id, hl, sendLen = 0, deadline);
		IF res # ok THEN c.he.Poison END;	(* блок мог уйти не весь: таблица собеседника отстала *)
		IF (res = ok) & (sendLen > 0) THEN
			IF zip THEN res := c.SendBody(st, c.codec.out^, sendLen, deadline)
			ELSE res := c.SendBody(st, body, bodyLen, deadline) END
		END;
		WHILE (res = ok) & (st.state = stOpen) DO res := c.Step(Min(deadline, Kernel.Time() + c.readMs)) END;
		res := c.Fin(st, res);
		c.Unlist(st);
		r := st.r;
		IF (res = errTimeout) OR (res = errReset) THEN
			IF st.state = stOpen THEN c.Rst(st.id, 8, Kernel.Time() + 200) END
		END;
		r.err := res;
		IF (res = ok) & ~st.gotFinal THEN r.err := errProto END;
		IF r.err = ok THEN r.err := c.Decode(r, headers, method$ = "HEAD") END;
		RETURN r
	END Do1;

	PROCEDURE (c: Conn) Do* (IN method, path, headers: ARRAY OF SHORTCHAR; IN body: ARRAY OF BYTE;
			bodyLen: INTEGER): Response, NEW;
		(** Запрос по пути path («/…», с запросом) на этом соединении; headers — строки «Имя: значение» CRLF (можно "").
			Тело сжимается по reqEnc/reqMin (как WebClient); ответ 415 на сжатое тело — один повтор без сжатия (RFC 7694, 3).
			Всегда возвращает ответ; смотреть r.err (ok — ответ получен). *)
		VAR r: Response; zip: BOOLEAN;
	BEGIN
		ASSERT(Tasks.InTask(), 20);
		zip := c.Zips(headers, bodyLen);
		r := c.Do1(method, path, headers, body, bodyLen, zip);
		IF zip & (r.err = ok) & (r.status = 415) THEN r := c.Do1(method, path, headers, body, bodyLen, FALSE) END;
		RETURN r
	END Do;

	PROCEDURE (c: Conn) Get* (IN path: ARRAY OF SHORTCHAR): Response, NEW;
		VAR none: ARRAY 1 OF BYTE;
	BEGIN
		RETURN c.Do("GET", path, "", none, 0)
	END Get;

	PROCEDURE (c: Conn) Post* (IN path, ctype: ARRAY OF SHORTCHAR; IN body: ARRAY OF BYTE; len: INTEGER): Response, NEW;
		VAR h: ARRAY 256 OF SHORTCHAR;
	BEGIN
		h := "Content-Type: "; h := h + ctype; h := h + (0DX + 0AX);
		RETURN c.Do("POST", path, h, body, len)
	END Post;

	(* --- туннель (расширенный CONNECT) --------------------------------------------------------- *)

	PROCEDURE (c: Conn) OpenTunnel* (IN path, protocol, headers: ARRAY OF SHORTCHAR; OUT t: Stream): INTEGER, NEW;
		(** Расширенный CONNECT (RFC 8441): поток с «:protocol» (например, websocket). Сервер должен был объявить поддержку
			(connectProto). Для websocket в заголовки добавляется sec-websocket-version: 13. ok — получен ответ 2xx, байты потока —
			t.Write и t.Read; иначе статус отказа — t.Status. *)
		VAR hl, res: INTEGER; deadline: LONGINT; extra: ARRAY 1200 OF SHORTCHAR; none: ARRAY 1 OF BYTE;
	BEGIN
		ASSERT(Tasks.InTask(), 20);
		t := NIL;
		IF c.closed THEN RETURN errClosed END;
		IF c.goaway >= 0 THEN RETURN errGoaway END;
		IF ~c.connectProto THEN RETURN errUnsupported END;
		deadline := Kernel.Time() + c.totalMs;
		extra := headers$;
		IF protocol = "websocket" THEN extra := extra + ("Sec-WebSocket-Version: 13" + 0DX + 0AX) END;
		IF ~c.EncodeHead("CONNECT", path, protocol, extra, "", 0, hl) THEN RETURN errUrl END;
		t := c.NewStream(TRUE);
		res := c.SendBlock(t.id, hl, FALSE, deadline);
		IF res # ok THEN c.he.Poison END;
		WHILE (res = ok) & ~t.gotFinal & (t.state = stOpen) DO res := c.Step(Min(deadline, Kernel.Time() + c.readMs)) END;
		res := c.Fin(t, res);
		IF res = ok THEN
			IF ~t.gotFinal OR (t.r.status DIV 100 # 2) THEN res := errProto END
		END;
		IF res # ok THEN
			IF t.state = stOpen THEN c.Rst(t.id, 8, Kernel.Time() + 200) END;
			c.Unlist(t)
		END;
		RETURN res
	END OpenTunnel;

	PROCEDURE (t: Stream) Status* (): INTEGER, NEW;
		(** Статус ответа на открытие потока (0 — не пришёл). *)
	BEGIN
		RETURN t.r.status
	END Status;

	PROCEDURE (t: Stream) Write* (IN x: ARRAY OF BYTE; beg, len: INTEGER; ms: LONGINT): INTEGER, NEW;
		(** Байты в туннель с учётом окон. ok / errTimeout / errClosed. *)
		VAR c: Conn; sent, k, res: INTEGER; w: LONGINT; deadline: LONGINT;
	BEGIN
		c := t.conn; sent := 0; deadline := Kernel.Time() + ms;
		WHILE sent < len DO
			IF (t.state # stOpen) OR c.closed THEN RETURN errClosed END;
			w := t.sendWin; IF c.sendWin < w THEN w := c.sendWin END;
			k := len - sent; IF k > c.peerMax THEN k := c.peerMax END;
			IF k > w THEN k := SHORT(w) END;
			IF k > 0 THEN
				S.MOVE(S.ADR(x[beg + sent]), S.ADR(c.out[9]), k);
				res := c.Send(tData, 0, t.id, k, deadline);
				IF res # ok THEN RETURN res END;
				DEC(t.sendWin, k); DEC(c.sendWin, k); INC(sent, k)
			ELSE
				res := c.Step(deadline);
				IF res # ok THEN RETURN res END
			END
		END;
		RETURN ok
	END Write;

	PROCEDURE (t: Stream) Read* (VAR x: ARRAY OF BYTE; beg, max: INTEGER; OUT n: INTEGER; ms: LONGINT): INTEGER, NEW;
		(** Принятые байты туннеля (хотя бы один, ждёт до ms). ok — n > 0; errTimeout — ничего; errClosed — сервер закончил
			поток и непрочитанного нет. Пред: 0 <= beg, 0 <= max <= LEN(x) - beg — 20. *)
		VAR c: Conn; res: INTEGER; deadline: LONGINT;
	BEGIN
		ASSERT((beg >= 0) & (max >= 0) & (max <= LEN(x) - beg), 20);	(* принятое копируется в x S.MOVE без проверки границ *)
		c := t.conn; n := 0; deadline := Kernel.Time() + ms;
		LOOP
			IF t.rxLen > t.rxPos THEN
				n := t.rxLen - t.rxPos; IF n > max THEN n := max END;
				S.MOVE(S.ADR(t.rx[t.rxPos]), S.ADR(x[beg]), n); INC(t.rxPos, n);
				IF t.rxPos = t.rxLen THEN t.rxPos := 0; t.rxLen := 0 END;
				RETURN ok
			END;
			IF (t.state # stOpen) OR c.closed THEN RETURN errClosed END;
			IF Kernel.Time() >= deadline THEN RETURN errTimeout END;
			res := c.Step(deadline);
			IF (res # ok) & (res # errTimeout) THEN RETURN errClosed END;
			IF res = errTimeout THEN RETURN errTimeout END
		END
	END Read;

	PROCEDURE (t: Stream) Close*, NEW;
		(** Закончить свою сторону потока и отпустить его (RST_STREAM(CANCEL), если сервер ещё не закончил). *)
		VAR c: Conn;
	BEGIN
		c := t.conn;
		IF t.state = stOpen THEN c.Rst(t.id, 8, Kernel.Time() + 500); t.state := stReset END;
		c.Unlist(t)
	END Close;

	(* --- соединение ---------------------------------------------------------------------------- *)

	PROCEDURE Starts (IN s, p: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (p[i] # 0X) & (s[i] = p[i]) DO INC(i) END;
		RETURN p[i] = 0X
	END Starts;

	PROCEDURE ParseUrl (IN s: ARRAY OF SHORTCHAR; OUT host: ARRAY OF SHORTCHAR; OUT port: INTEGER;
			OUT path: ARRAY OF SHORTCHAR; OUT tls: BOOLEAN): BOOLEAN;
		(* http://host[:port][/path] или https://… *)
		VAR i, n, p: INTEGER;
	BEGIN
		IF Starts(s, "https://") THEN tls := TRUE; i := 8
		ELSIF Starts(s, "http://") THEN tls := FALSE; i := 7
		ELSE RETURN FALSE END;
		n := 0;
		WHILE (s[i] # 0X) & (s[i] # "/") & (s[i] # ":") & (s[i] # "?") DO
			IF n >= LEN(host) - 1 THEN RETURN FALSE END;
			host[n] := s[i]; INC(n); INC(i)
		END;
		host[n] := 0X;
		IF n = 0 THEN RETURN FALSE END;
		port := 80; IF tls THEN port := 443 END;
		IF s[i] = ":" THEN
			INC(i); p := 0;
			IF (s[i] < "0") OR (s[i] > "9") THEN RETURN FALSE END;
			WHILE (s[i] >= "0") & (s[i] <= "9") & (p < 65536) DO p := p * 10 + ORD(s[i]) - 48; INC(i) END;
			IF (p < 1) OR (p > 65535) THEN RETURN FALSE END;
			port := p
		END;
		n := 0;
		IF s[i] # "/" THEN path[0] := "/"; n := 1 END;
		WHILE (s[i] # 0X) & (s[i] # "#") DO
			IF n >= LEN(path) - 1 THEN RETURN FALSE END;
			path[n] := s[i]; INC(n); INC(i)
		END;
		path[n] := 0X;
		RETURN TRUE
	END ParseUrl;

	PROCEDURE NewConn (s: CommStreams.Stream; IN host: ARRAY OF SHORTCHAR; port: INTEGER; tls: BOOLEAN): Conn;
		VAR c: Conn; t: ARRAY 8 OF SHORTCHAR; defPort: INTEGER;
	BEGIN
		NEW(c); c.s := s;
		c.authority := host$;
		defPort := 80; IF tls THEN defPort := 443 END;
		IF port # defPort THEN
			t[0] := SHORT(CHR(48 + port DIV 10000 MOD 10)); t[1] := SHORT(CHR(48 + port DIV 1000 MOD 10));
			t[2] := SHORT(CHR(48 + port DIV 100 MOD 10)); t[3] := SHORT(CHR(48 + port DIV 10 MOD 10));
			t[4] := SHORT(CHR(48 + port MOD 10)); t[5] := 0X;
			c.authority := c.authority + ":" + t
		END;
		IF tls THEN c.scheme := "https" ELSE c.scheme := "http" END;
		c.readMs := 15000; c.totalMs := 60000; c.maxBody := defBody; c.compress := TRUE;
		c.goaway := -1; c.goawayLast := -1;
		NEW(c.rx, 32768);
		NEW(c.hb, 4096);
		c.dec.Init(WebHpack.tableMax); c.he.Init; c.fields.Init(262144);
		c.sendWin := 65535; c.peerInit := 65535; c.peerMax := 16384;
		c.nextId := 1;
		RETURN c
	END NewConn;

	PROCEDURE (c: Conn) Preface (deadline: LONGINT): INTEGER, NEW;
		(* приглашение клиента, наши SETTINGS (push выключен, окно потока ourWindow) и приращение окна соединения *)
		VAR pre: ARRAY 24 OF BYTE; t: ARRAY 25 OF SHORTCHAR; i, res: INTEGER;
	BEGIN
		t := "PRI * HTTP/2.0" + 0DX + 0AX + 0DX + 0AX + "SM" + 0DX + 0AX + 0DX + 0AX;
		FOR i := 0 TO 23 DO pre[i] := B(ORD(t[i])) END;
		res := c.WriteAll(pre, 24, deadline);
		IF res # ok THEN RETURN res END;
		c.out[9] := 0; c.out[10] := 2; Put32(c.out, 11, 0);
		c.out[15] := 0; c.out[16] := 4; Put32(c.out, 17, ourWindow);
		res := c.Send(tSettings, 0, 0, 12, deadline);
		IF res # ok THEN RETURN res END;
		Put32(c.out, 9, ourWindow - 65535);
		RETURN c.Send(tWindow, 0, 0, 4, deadline)
	END Preface;

	PROCEDURE (c: Conn) Settle (deadline: LONGINT): INTEGER, NEW;
		(* дождаться SETTINGS сервера: connectProto и окна известны до первого запроса *)
		VAR res: INTEGER;
	BEGIN
		res := ok;
		WHILE (res = ok) & ~c.gotSettings DO res := c.Step(deadline) END;
		RETURN res
	END Settle;

	PROCEDURE Connect (IN host: ARRAY OF SHORTCHAR; port: INTEGER; tls: BOOLEAN; timeoutMs: LONGINT; ctx: CryptoTLS.Context;
			OUT s: CommStreams.Stream; OUT h2: BOOLEAN): INTEGER;
		VAR raw, s2: CommStreams.Stream; res, fd: INTEGER; adr: ARRAY 160 OF CHAR; t: ARRAY 8 OF CHAR; l: LONGINT;
			proto: ARRAY 16 OF SHORTCHAR;
	BEGIN
		s := NIL; h2 := FALSE;
		adr := host$ + ":";
		t[0] := CHR(48 + port DIV 10000 MOD 10); t[1] := CHR(48 + port DIV 1000 MOD 10); t[2] := CHR(48 + port DIV 100 MOD 10);
		t[3] := CHR(48 + port DIV 10 MOD 10); t[4] := CHR(48 + port MOD 10); t[5] := 0X;
		adr := adr + t;
		CommTCP.NewStream("", adr, raw, res);
		IF (res # CommStreams.done) OR (raw = NIL) THEN RETURN errConnect END;
		fd := raw.Handle();
		l := timeoutMs;
		IF fd >= 0 THEN AsyncIO.WaitFdFor(fd, Poller.Out, l) END;
		IF ~raw.IsConnected() THEN raw.Close; RETURN errConnect END;
		IF tls THEN
			IF ctx = NIL THEN ctx := CryptoTLS.SystemContext() END;
			ctx.SetAlpn("h2");
			IF ~WebTls.NewClient(raw, ctx, host, timeoutMs, s2) THEN raw.Close; RETURN errConnect END;
			proto := "";
			WITH s2: WebTls.Stream DO s2.Alpn(proto) END;
			IF proto # "h2" THEN s2.Close; RETURN errNotH2 END;
			s := s2
		ELSE
			s := raw
		END;
		h2 := TRUE;
		RETURN ok
	END Connect;

	PROCEDURE Open* (IN url: ARRAY OF SHORTCHAR; timeoutMs: LONGINT; ctx: CryptoTLS.Context; OUT c: Conn): INTEGER;
		(** Соединение HTTP/2: https:// — TLS с ALPN h2 (ctx — корни и политика, NIL — корни системы; ctx получает
			SetAlpn("h2")), http:// — h2c по приглашению клиента (сервер должен принимать его: WebH2.EnableH2c). Путь в url не
			используется. *)
		VAR host, path: ARRAY 256 OF SHORTCHAR; port, res: INTEGER; tls, h2: BOOLEAN; s: CommStreams.Stream; deadline: LONGINT;
	BEGIN
		ASSERT(Tasks.InTask(), 20);
		c := NIL;
		IF ~ParseUrl(url, host, port, path, tls) THEN RETURN errUrl END;
		deadline := Kernel.Time() + timeoutMs;
		res := Connect(host, port, tls, timeoutMs, ctx, s, h2);
		IF res # ok THEN RETURN res END;
		c := NewConn(s, host, port, tls);
		res := c.Preface(deadline);
		IF res = ok THEN res := c.Settle(deadline) END;
		IF res # ok THEN s.Close; c := NIL; RETURN res END;
		RETURN ok
	END Open;

	PROCEDURE OpenUpgrade* (IN url: ARRAY OF SHORTCHAR; timeoutMs: LONGINT; OUT c: Conn; OUT first: Response): INTEGER;
		(** h2c по Upgrade (RFC 7540, 3.2): запрос GET по пути url идёт как HTTP/1.1 с «Upgrade: h2c»; ответ на него — first
			(поток 1). Сервер, не принявший Upgrade (ответил как на обычный запрос), — errUnsupported. Только http://. *)
		VAR host, path: ARRAY 256 OF SHORTCHAR; port, res, pos, i, hend, st: INTEGER; tls, h2, ok1: BOOLEAN;
			s: CommStreams.Stream; deadline: LONGINT; req: ARRAY 1024 OF BYTE; sx: Stream;
	BEGIN
		ASSERT(Tasks.InTask(), 20);
		c := NIL; first := NIL;
		IF ~ParseUrl(url, host, port, path, tls) OR tls THEN RETURN errUrl END;
		deadline := Kernel.Time() + timeoutMs;
		res := Connect(host, port, FALSE, timeoutMs, NIL, s, h2);
		IF res # ok THEN RETURN res END;
		c := NewConn(s, host, port, FALSE);
		pos := 0;
		ok1 := WebHttp.Put(req, pos, "GET ") & WebHttp.Put(req, pos, path) & WebHttp.Put(req, pos, " HTTP/1.1" + 0DX + 0AX + "Host: ")
			& WebHttp.Put(req, pos, c.authority) & WebHttp.Put(req, pos, 0DX + 0AX + "Connection: Upgrade, HTTP2-Settings" + 0DX + 0AX
			+ "Upgrade: h2c" + 0DX + 0AX + "HTTP2-Settings: " + upgradeSettings + 0DX + 0AX + 0DX + 0AX);
		IF ~ok1 THEN s.Close; c := NIL; RETURN errUrl END;
		res := c.WriteAll(req, pos, deadline);
		(* ответ HTTP/1.1 до CRLFCRLF *)
		hend := -1;
		WHILE (res = ok) & (hend < 0) DO
			i := c.rxPos;
			WHILE (hend < 0) & (i + 3 < c.rxEnd) DO
				IF (c.rx[i] = 13) & (c.rx[i + 1] = 10) & (c.rx[i + 2] = 13) & (c.rx[i + 3] = 10) THEN hend := i + 4 END;
				INC(i)
			END;
			IF hend < 0 THEN
				IF c.rxEnd - c.rxPos > 16384 THEN res := errProto ELSE res := c.Fill(deadline) END
			END
		END;
		IF res # ok THEN s.Close; c := NIL; RETURN res END;
		st := 0;
		IF (hend - c.rxPos >= 12) & WebHttp.NameIs(c.rx^, c.rxPos, 5, "HTTP/") THEN
			st := (c.rx[c.rxPos + 9] MOD 256 - 48) * 100 + (c.rx[c.rxPos + 10] MOD 256 - 48) * 10 + c.rx[c.rxPos + 11] MOD 256 - 48
		END;
		IF st # 101 THEN s.Close; c := NIL; RETURN errUnsupported END;
		c.rxPos := hend;
		(* поток 1 — наш запрос, закрытый с нашей стороны *)
		sx := c.NewStream(FALSE);
		res := c.Preface(deadline);
		WHILE (res = ok) & (sx.state = stOpen) DO res := c.Step(Min(deadline, Kernel.Time() + c.readMs)) END;
		res := c.Fin(sx, res);
		c.Unlist(sx);
		IF (res = ok) & ~sx.gotFinal THEN res := errProto END;
		IF res # ok THEN s.Close; c := NIL; RETURN res END;
		first := sx.r; first.err := ok;
		RETURN ok
	END OpenUpgrade;

	PROCEDURE (c: Conn) Close*, NEW;
		(** GOAWAY(NO_ERROR) и закрытие сокета. *)
		VAR res: INTEGER;
	BEGIN
		IF c.closed THEN RETURN END;
		Put32(c.out, 9, 0); Put32(c.out, 13, 0);
		res := c.Send(tGoaway, 0, 0, 8, Kernel.Time() + 200);
		c.s.Close; c.closed := TRUE
	END Close;

END WebH2Client.

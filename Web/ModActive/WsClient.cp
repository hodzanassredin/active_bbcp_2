MODULE WebWsClient;
(** WebSocket-клиент для задач (RFC 6455): блокирует задачу, а не главный цикл.
	Схемы ws:// и wss:// (TLS — WebTls: автомат поверх сокета, сертификат сервера проверяется).
	Кадры клиента маскируются; ping отвечается сам; сообщение из фрагментов собирается;
	текст проверяется как UTF-8. permessage-deflate (RFC 7692) — OpenOpt с Options.deflate: предложение в запросе,
	разбор ответа (WebWsDeflate.ParseResponse; неверный ответ — errHandshake), сообщения не короче minLen уходят
	сжатыми, принятые с RSV1 распаковываются. Вызывать только из задачи. *)

	IMPORT S := SYSTEM, Kernel, Tasks, Poller, AsyncIO, CommStreams, CommTCP, CryptoTLS, WebHttp, WebWs, WebTls, WebDeflate, WebWsDeflate;

	CONST
		ok* = 0; errUrl* = 1; errConnect* = 2; errTimeout* = 3; errProto* = 4; errClosed* = 5; errTooBig* = 6;
		errHandshake* = 7;

	TYPE
		Bytes* = POINTER TO ARRAY OF BYTE;

		Options* = RECORD
			deflate*: BOOLEAN;				(** предложить permessage-deflate *)
			level*, minLen*: INTEGER;		(** уровень 1..9; сообщения короче minLen не сжимаются *)
			serverNoCtx*, clientNoCtx*: BOOLEAN;	(** просить server_/client_no_context_takeover *)
			serverBits*, clientBits*: INTEGER		(** server_/client_max_window_bits (8..15); 0 — не задавать *)
		END;

		Conn* = POINTER TO RECORD
			s: CommStreams.Stream;
			buf: Bytes; pos, end: INTEGER;
			msg-: Bytes; msgLen-: INTEGER; binary-: BOOLEAN;	(* последнее принятое сообщение *)
			maxMsg*: INTEGER;
			closeCode-: INTEGER;	(* код Close от сервера; 1006 — оборвалось *)
			closed-: BOOLEAN;
			codec: WebWsDeflate.Codec;		(* NIL — сжатие не согласовано *)
			minLen: INTEGER;
			seed: INTEGER
		END;

	PROCEDURE B (x: INTEGER): BYTE;
	BEGIN RETURN S.VAL(BYTE, x)
	END B;

	PROCEDURE Left (deadline: LONGINT): LONGINT;
		VAR l: LONGINT;
	BEGIN
		l := deadline - Kernel.Time();
		IF l < 0 THEN l := 0 END;
		RETURN l
	END Left;

	PROCEDURE (c: Conn) Fill (deadline: LONGINT): INTEGER, NEW;
		VAR n, fd, i: INTEGER; nb: Bytes; left: LONGINT;
	BEGIN
		IF c.pos > 0 THEN
			FOR i := c.pos TO c.end - 1 DO c.buf[i - c.pos] := c.buf[i] END;
			DEC(c.end, c.pos); c.pos := 0
		END;
		IF c.end = LEN(c.buf^) THEN
			NEW(nb, 2 * LEN(c.buf^));
			FOR i := 0 TO c.end - 1 DO nb[i] := c.buf[i] END;
			c.buf := nb
		END;
		LOOP
			c.s.ReadBytes(c.buf^, c.end, LEN(c.buf^) - c.end, n);
			IF n > 0 THEN INC(c.end, n); RETURN ok END;
			IF ~c.s.IsConnected() THEN c.closed := TRUE; RETURN errClosed END;
			left := Left(deadline);
			IF left = 0 THEN RETURN errTimeout END;
			fd := c.s.Handle();
			IF fd < 0 THEN Tasks.Sleep(1) ELSE AsyncIO.WaitFdFor(fd, Poller.In, left) END
		END
	END Fill;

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
				IF fd < 0 THEN Tasks.Sleep(1) ELSE AsyncIO.WaitFdFor(fd, Poller.Out, l) END
			END
		END;
		RETURN ok
	END WriteAll;

	PROCEDURE ParseUrl (IN s: ARRAY OF SHORTCHAR; OUT host: ARRAY OF SHORTCHAR; OUT port: INTEGER;
			OUT path: ARRAY OF SHORTCHAR; OUT tls: BOOLEAN): BOOLEAN;
		VAR i, n, p: INTEGER;
	BEGIN
		IF (s[0] # "w") OR (s[1] # "s") THEN RETURN FALSE END;
		tls := s[2] = "s"; i := 2; IF tls THEN INC(i) END;
		IF (s[i] # ":") OR (s[i + 1] # "/") OR (s[i + 2] # "/") THEN RETURN FALSE END;
		INC(i, 3); n := 0;
		WHILE (s[i] # 0X) & (s[i] # "/") & (s[i] # ":") DO
			IF n >= LEN(host) - 1 THEN RETURN FALSE END;
			host[n] := s[i]; INC(n); INC(i)
		END;
		host[n] := 0X;
		IF n = 0 THEN RETURN FALSE END;
		port := 80; IF tls THEN port := 443 END;
		IF s[i] = ":" THEN
			INC(i); p := 0;
			WHILE (s[i] >= "0") & (s[i] <= "9") & (p < 65536) DO p := p * 10 + ORD(s[i]) - 48; INC(i) END;
			IF (p < 1) OR (p > 65535) THEN RETURN FALSE END;
			port := p
		END;
		n := 0;
		IF s[i] # "/" THEN path[0] := "/"; n := 1 END;
		WHILE s[i] # 0X DO
			IF n >= LEN(path) - 1 THEN RETURN FALSE END;
			path[n] := s[i]; INC(n); INC(i)
		END;
		path[n] := 0X;
		RETURN TRUE
	END ParseUrl;

	PROCEDURE FindHeader (IN b: ARRAY OF BYTE; beg, end: INTEGER; IN name: ARRAY OF SHORTCHAR;
			OUT v: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i, e, c, ve, n: INTEGER;
	BEGIN
		i := beg;
		WHILE i < end DO
			e := i; WHILE (e < end) & (b[e] # 13) DO INC(e) END;
			c := i; WHILE (c < e) & (b[c] # 58) DO INC(c) END;
			IF (c < e) & WebHttp.NameIs(b, i, c - i, name) THEN
				INC(c); WHILE (c < e) & (b[c] = 32) DO INC(c) END;
				ve := e; WHILE (ve > c) & (b[ve - 1] = 32) DO DEC(ve) END;
				n := 0;
				WHILE (c < ve) & (n < LEN(v) - 1) DO v[n] := SHORT(CHR(b[c] MOD 256)); INC(n); INC(c) END;
				v[n] := 0X;
				RETURN TRUE
			END;
			i := e + 2
		END;
		RETURN FALSE
	END FindHeader;

	PROCEDURE InitOptions* (VAR o: Options);
		(** Без сжатия; со сжатием — уровень 6, от 64 байт, контекст помнится, окно 15. *)
	BEGIN
		o.deflate := FALSE; o.level := WebWsDeflate.defLevel; o.minLen := 64;
		o.serverNoCtx := FALSE; o.clientNoCtx := FALSE; o.serverBits := 0; o.clientBits := 0
	END InitOptions;

	PROCEDURE (c: Conn) Compressed* (): BOOLEAN, NEW;
		(** Сжатие permessage-deflate согласовано. *)
	BEGIN
		RETURN c.codec # NIL
	END Compressed;

	PROCEDURE OpenOpt* (IN url: ARRAY OF SHORTCHAR; timeoutMs: LONGINT; ctx: CryptoTLS.Context; IN opt: Options;
			OUT c: Conn): INTEGER;
		(** Соединиться и пройти рукопожатие. wss:// — по TLS; ctx — корни и политика клиента, NIL — корни системы. *)
		VAR tls: BOOLEAN; offer, respExt: ARRAY 192 OF SHORTCHAR; po, pr: WebWsDeflate.Params; s2: CommStreams.Stream; host, path: ARRAY 256 OF SHORTCHAR; port, res, pos, i, hend: INTEGER; adr: ARRAY 300 OF CHAR;
			t: ARRAY 8 OF CHAR; s: CommStreams.Stream; req: ARRAY 1024 OF BYTE; key, acc: ARRAY 40 OF SHORTCHAR;
			deadline: LONGINT; ok1: BOOLEAN; got: ARRAY 40 OF SHORTCHAR;
	BEGIN
		ASSERT(Tasks.InTask(), 20);
		c := NIL;
		IF ~ParseUrl(url, host, port, path, tls) THEN RETURN errUrl END;
		deadline := Kernel.Time() + timeoutMs;
		adr := host$ + ":";
		t[0] := CHR(48 + port DIV 10000 MOD 10); t[1] := CHR(48 + port DIV 1000 MOD 10); t[2] := CHR(48 + port DIV 100 MOD 10);
		t[3] := CHR(48 + port DIV 10 MOD 10); t[4] := CHR(48 + port MOD 10); t[5] := 0X;
		adr := adr + t;
		CommTCP.NewStream("", adr, s, res);
		IF (res # CommStreams.done) OR (s = NIL) THEN RETURN errConnect END;
		IF tls THEN
			IF ~WebTls.NewClient(s, ctx, host, timeoutMs, s2) THEN s.Close; RETURN errConnect END;
			s := s2
		END;
		NEW(c); c.s := s; NEW(c.buf, 4096); c.maxMsg := 1048576;
		c.seed := SHORT(Kernel.Time()) * 2654435 + 12345;
		WebWs.NewKey(c.seed, key);
		pos := 0;
		ok1 := WebHttp.Put(req, pos, "GET ") & WebHttp.Put(req, pos, path) & WebHttp.Put(req, pos, " HTTP/1.1" + 0DX + 0AX + "Host: ")
			& WebHttp.Put(req, pos, host) & WebHttp.Put(req, pos, 0DX + 0AX + "Upgrade: websocket" + 0DX + 0AX
			+ "Connection: Upgrade" + 0DX + 0AX + "Sec-WebSocket-Version: 13" + 0DX + 0AX + "Sec-WebSocket-Key: ")
			& WebHttp.Put(req, pos, key) & WebHttp.Put(req, pos, 0DX + 0AX);
		IF opt.deflate THEN
			po.on := TRUE; po.sNoCtx := opt.serverNoCtx; po.cNoCtx := opt.clientNoCtx;
			po.sBits := opt.serverBits; po.cBits := opt.clientBits;
			WebWsDeflate.MakeOffer(po, offer);
			ok1 := ok1 & WebHttp.Put(req, pos, "Sec-WebSocket-Extensions: ") & WebHttp.Put(req, pos, offer)
				& WebHttp.PutCrlf(req, pos)
		END;
		ok1 := ok1 & WebHttp.PutCrlf(req, pos);
		IF ~ok1 THEN s.Close; RETURN errUrl END;
		res := c.WriteAll(req, pos, deadline);
		IF res # ok THEN s.Close; RETURN res END;
		(* ответ до CRLFCRLF *)
		LOOP
			hend := -1; i := c.pos;
			WHILE (hend < 0) & (i + 3 < c.end) DO
				IF (c.buf[i] = 13) & (c.buf[i + 1] = 10) & (c.buf[i + 2] = 13) & (c.buf[i + 3] = 10) THEN hend := i + 4 END;
				INC(i)
			END;
			IF hend >= 0 THEN EXIT END;
			IF c.end - c.pos > 16384 THEN s.Close; RETURN errHandshake END;
			res := c.Fill(deadline);
			IF res # ok THEN s.Close; RETURN res END
		END;
		IF (hend - c.pos < 12) OR (c.buf[c.pos + 9] # 49) OR (c.buf[c.pos + 10] # 48) OR (c.buf[c.pos + 11] # 49) THEN
			s.Close; RETURN errHandshake
		END;
		WebWs.AcceptKey(key, acc);
		IF ~FindHeader(c.buf^, c.pos, hend, "sec-websocket-accept", got) OR (got # acc) THEN s.Close; RETURN errHandshake END;
		respExt := "";
		IF FindHeader(c.buf^, c.pos, hend, "sec-websocket-extensions", respExt) THEN
			(* расширение, которого не предлагали, или неверные параметры — ошибка (RFC 6455, 4.1) *)
			IF ~opt.deflate OR ~WebWsDeflate.ParseResponse(respExt, po, pr) THEN s.Close; RETURN errHandshake END;
			IF pr.on THEN
				c.codec := WebWsDeflate.NewCodec(pr, FALSE, opt.level, NIL); c.minLen := opt.minLen
			END
		END;
		c.pos := hend;
		RETURN ok
	END OpenOpt;

	PROCEDURE OpenTls* (IN url: ARRAY OF SHORTCHAR; timeoutMs: LONGINT; ctx: CryptoTLS.Context; OUT c: Conn): INTEGER;
		(** Соединиться и пройти рукопожатие без расширений. wss:// — по TLS; ctx — корни и политика клиента, NIL — корни системы. *)
		VAR opt: Options;
	BEGIN
		InitOptions(opt);
		RETURN OpenOpt(url, timeoutMs, ctx, opt, c)
	END OpenTls;

	PROCEDURE Open* (IN url: ARRAY OF SHORTCHAR; timeoutMs: LONGINT; OUT c: Conn): INTEGER;
		(** Соединиться и пройти рукопожатие (wss — с корнями системы). *)
	BEGIN
		RETURN OpenTls(url, timeoutMs, NIL, c)
	END Open;

	(* --- отправка ----------------------------------------------------------------------------- *)

	PROCEDURE (c: Conn) Send (op: INTEGER; IN x: ARRAY OF BYTE; beg, len: INTEGER; timeoutMs: LONGINT): INTEGER, NEW;
		VAR f: Bytes; pos, i, h, key: INTEGER;
	BEGIN
		IF c.closed THEN RETURN errClosed END;
		IF (c.codec # NIL) & (op <= WebWs.opBin) & (op # WebWs.opCont) & (len >= c.minLen) THEN
			c.codec.Pack(x, beg, len);
			NEW(f, c.codec.outLen + 14);
			pos := 0; c.seed := c.seed * 1103515245 + 12345; key := c.seed;
			h := WebWs.PutHeader(f^, pos, TRUE, op + WebWs.rsv1, c.codec.outLen, TRUE, key);
			FOR i := 0 TO c.codec.outLen - 1 DO f[pos + i] := c.codec.enc.out[i] END;
			WebWs.Unmask(f^, pos - 4, pos, c.codec.outLen);
			RETURN c.WriteAll(f^, pos + c.codec.outLen, Kernel.Time() + timeoutMs)
		END;
		NEW(f, len + 14);
		pos := 0; c.seed := c.seed * 1103515245 + 12345; key := c.seed;
		h := WebWs.PutHeader(f^, pos, TRUE, op, len, TRUE, key);
		FOR i := 0 TO len - 1 DO f[pos + i] := x[beg + i] END;
		WebWs.Unmask(f^, pos - 4, pos, len);
		RETURN c.WriteAll(f^, pos + len, Kernel.Time() + timeoutMs)
	END Send;

	PROCEDURE (c: Conn) SendBytes* (IN x: ARRAY OF BYTE; beg, len: INTEGER; binary: BOOLEAN): INTEGER, NEW;
	BEGIN
		IF binary THEN RETURN c.Send(WebWs.opBin, x, beg, len, 10000) ELSE RETURN c.Send(WebWs.opText, x, beg, len, 10000) END
	END SendBytes;

	PROCEDURE (c: Conn) SendText* (IN s: ARRAY OF SHORTCHAR): INTEGER, NEW;
		VAR b: Bytes; n, i: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO INC(n) END;
		NEW(b, n + 1);
		FOR i := 0 TO n - 1 DO b[i] := B(ORD(s[i])) END;
		RETURN c.Send(WebWs.opText, b^, 0, n, 10000)
	END SendText;

	PROCEDURE (c: Conn) Ping* (): INTEGER, NEW;
		VAR none: ARRAY 1 OF BYTE;
	BEGIN
		RETURN c.Send(WebWs.opPing, none, 0, 0, 10000)
	END Ping;

	PROCEDURE (c: Conn) Close* (code: INTEGER), NEW;
		(** Послать Close и закрыть сокет (не дожидаясь ответного Close). *)
		VAR p: ARRAY 2 OF BYTE; res: INTEGER;
	BEGIN
		IF ~c.closed THEN
			p[0] := B(code DIV 256); p[1] := B(code MOD 256);
			res := c.Send(WebWs.opClose, p, 0, 2, 1000)
		END;
		c.closed := TRUE; c.s.Close
	END Close;

	(* --- приём -------------------------------------------------------------------------------- *)

	PROCEDURE (c: Conn) Recv* (timeoutMs: LONGINT): INTEGER, NEW;
		(** Принять сообщение в c.msg[0, c.msgLen), c.binary. ok / errTimeout / errClosed (c.closeCode) /
			errProto / errTooBig. Ping отвечается сам. *)
		VAR deadline: LONGINT; r, op, hl, maskAt, total, i, pl, mop: INTEGER; fin: BOOLEAN; plen: LONGINT; res: INTEGER;
			none: ARRAY 1 OF BYTE; nb: Bytes; comp, mcomp: BOOLEAN; d: WebDeflate.Inflater;
	BEGIN
		deadline := Kernel.Time() + timeoutMs; c.msgLen := 0; mop := -1; mcomp := FALSE;
		LOOP
			IF c.closed THEN RETURN errClosed END;
			r := WebWs.ParseHeaderX(c.buf^, c.pos, c.end, c.maxMsg, FALSE, c.codec # NIL, fin, op, hl, plen, maskAt, comp);
			IF r = WebWs.bad THEN c.Close(WebWs.cProtocol); RETURN errProto END;
			IF r = WebWs.tooBig THEN c.Close(WebWs.cTooBig); RETURN errTooBig END;
			IF r = WebWs.need THEN
				res := c.Fill(deadline); IF res # ok THEN IF res = errClosed THEN c.closeCode := 1006 END; RETURN res END
			ELSE
				pl := SHORT(plen); total := hl + pl;
				WHILE c.end - c.pos < total DO
					IF c.pos + total > LEN(c.buf^) THEN
						(* Fill сдвигает буфер к началу и растит при нехватке *)
					END;
					res := c.Fill(deadline); IF res # ok THEN IF res = errClosed THEN c.closeCode := 1006 END; RETURN res END
				END;
				(* после Fill pos мог сместиться: заголовок тот же, считаем от pos *)
				IF op >= 8 THEN
					IF op = WebWs.opPing THEN
						r := c.Send(WebWs.opPong, c.buf^, c.pos + hl, pl, 10000)
					ELSIF op = WebWs.opClose THEN
						IF pl >= 2 THEN c.closeCode := (c.buf[c.pos + hl] MOD 256) * 256 + c.buf[c.pos + hl + 1] MOD 256
						ELSE c.closeCode := WebWs.cNoStatus END;
						IF WebWs.ValidCloseCode(c.closeCode) THEN c.Close(c.closeCode) ELSE c.Close(WebWs.cNormal) END;
						RETURN errClosed
					END
				ELSE
					IF (op = WebWs.opCont) = (mop < 0) THEN c.Close(WebWs.cProtocol); RETURN errProto END;
					IF op # WebWs.opCont THEN mop := op; mcomp := comp END;
					IF c.msgLen + pl > c.maxMsg THEN c.Close(WebWs.cTooBig); RETURN errTooBig END;
					IF (c.msg = NIL) OR (LEN(c.msg^) < c.msgLen + pl) THEN
						NEW(nb, 2 * (c.msgLen + pl) + 16);
						FOR i := 0 TO c.msgLen - 1 DO nb[i] := c.msg[i] END;
						c.msg := nb
					END;
					FOR i := 0 TO pl - 1 DO c.msg[c.msgLen + i] := c.buf[c.pos + hl + i] END;
					INC(c.msgLen, pl);
					IF fin THEN
						c.binary := mop = WebWs.opBin;
						INC(c.pos, total);
						IF mcomp THEN
							r := c.codec.Unpack(c.msg^, 0, c.msgLen, c.maxMsg);
							IF r = WebDeflate.errTooBig THEN c.Close(WebWs.cTooBig); RETURN errTooBig END;
							IF r # WebDeflate.ok THEN c.Close(WebWs.cBadData); RETURN errProto END;
							d := c.codec.dec; pl := d.outEnd - d.outBeg;
							IF LEN(c.msg^) < pl THEN NEW(nb, pl + 16); c.msg := nb END;
							FOR i := 0 TO pl - 1 DO c.msg[i] := d.out[d.outBeg + i] END;
							c.msgLen := pl
						END;
						IF ~c.binary & ~WebWs.ValidUtf8(c.msg^, 0, c.msgLen) THEN c.Close(WebWs.cBadData); RETURN errProto END;
						RETURN ok
					END
				END;
				INC(c.pos, total)
			END
		END
	END Recv;

END WebWsClient.

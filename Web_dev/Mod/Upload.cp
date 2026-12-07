MODULE Web_devUpload;
(** WebUpload (ADR 0126): загрузка файлов потоком по HTTP/1.1 на localhost. Тело в 3 МиБ при пределе тела сервера в 1 МиБ
	доходит до получателя целиком и верно, не копясь в буфере соединения; chunked с границей, разрезанной между
	кусками; пределы (сразу по Content-Length, по ходу chunked, по файлу) — 413 и закрытие; не multipart — 415;
	оборванное тело — 400; отказ получателя — 422; keep-alive после загрузки; сервер, читающий сокет малыми кусками (предел
	чтений за один подход, ADR 0135), не оставляет прочитанный хвост неразобранным. Порча WebUpload.mutNoStream (тело копится
	целиком) краснит сценарий большой загрузки. Клиент — «сырые» неблокирующие потоки, как у Web_devServer. *)

	IMPORT S := SYSTEM, Kernel, Console, Strings, CommStreams, CommTCP, Poller, WebHttp, WebMultipart, WebServer, WebUpload,
		UnitAssert;

	CONST
		rxCap = 65536;
		crlf = 0DX + 0AX;
		mb = 1048576;
		pre = "--XyZ" + crlf + 'Content-Disposition: form-data; name="note"' + crlf + crlf + "hi" + crlf
			+ "--XyZ" + crlf + 'Content-Disposition: form-data; name="f"; filename="big.bin"' + crlf
			+ "Content-Type: application/octet-stream" + crlf + crlf;
		post = crlf + "--XyZ--" + crlf;
		ctype = "Content-Type: multipart/form-data; boundary=XyZ" + crlf;

	TYPE
		Hello = POINTER TO RECORD (WebServer.Handler) END;

		Dribble = POINTER TO RECORD (CommStreams.Stream)		(* принятый сокет, отдающий не больше lim байт за чтение *)
			in: CommStreams.Stream
		END;

		DribbleWrap = POINTER TO RECORD (WebServer.StreamWrap) END;

		Count = POINTER TO RECORD (WebUpload.Receiver)
			parts, ends, dones: INTEGER;
			fileBytes, fieldBytes: LONGINT;
			bad: INTEGER;				(* байт файла, не совпавших с образцом *)
			fname: ARRAY 64 OF SHORTCHAR;
			cur: BOOLEAN; pos: INTEGER;
			inLen: INTEGER;				(* размер входного буфера соединения при Done *)
			streamed: BOOLEAN;
			refuse: ARRAY 16 OF SHORTCHAR;
			started: BOOLEAN; a0, a1: LONGINT;	(* выделений кучи на первом и последнем куске файла *)
			sum: ARRAY 16 OF SHORTCHAR		(* заключительное поле X-Sum запроса, пришедшее после потокового тела *)
		END;

	VAR
		srv: WebServer.Server;
		cli: ARRAY 4 OF CommStreams.Stream;
		rx: ARRAY rxCap OF BYTE;
		rxLen: INTEGER;
		rcv: Count;
		big, small: WebUpload.Handler;
		buf: ARRAY 16384 OF BYTE;
		preLen, postLen: INTEGER;
		noName, tmp: ARRAY 400 OF SHORTCHAR;
		lim: INTEGER;	(* сколько байт за чтение отдаёт Dribble *)

	PROCEDURE (s: Dribble) RemoteAdr (): CommStreams.Adr;
	BEGIN RETURN s.in.RemoteAdr()
	END RemoteAdr;

	PROCEDURE (s: Dribble) IsConnected (): BOOLEAN;
	BEGIN RETURN s.in.IsConnected()
	END IsConnected;

	PROCEDURE (s: Dribble) WriteBytes (IN x: ARRAY OF BYTE; beg, len: INTEGER; OUT written: INTEGER);
	BEGIN s.in.WriteBytes(x, beg, len, written)
	END WriteBytes;

	PROCEDURE (s: Dribble) ReadBytes (VAR x: ARRAY OF BYTE; beg, len: INTEGER; OUT read: INTEGER);
	BEGIN
		IF len > lim THEN len := lim END;
		s.in.ReadBytes(x, beg, len, read)
	END ReadBytes;

	PROCEDURE (s: Dribble) Close;
	BEGIN s.in.Close
	END Close;

	PROCEDURE (s: Dribble) Handle (): INTEGER;
	BEGIN RETURN s.in.Handle()
	END Handle;

	PROCEDURE (w: DribbleWrap) Wrap (s: CommStreams.Stream): CommStreams.Stream;
		VAR d: Dribble;
	BEGIN
		NEW(d); d.in := s;
		RETURN d
	END Wrap;

	PROCEDURE (h: Hello) Serve (c: WebServer.Conn);
	BEGIN c.ReplyStr(200, "text/plain", "Hello, World!")
	END Serve;

	PROCEDURE (r: Count) Begin (IN p: WebMultipart.Parser): BOOLEAN;
	BEGIN
		IF r.refuse = p.name THEN RETURN FALSE END;
		INC(r.parts); r.cur := p.isFile; r.pos := 0;
		IF p.isFile THEN r.fname := p.file$ END;
		RETURN TRUE
	END Begin;

	PROCEDURE (r: Count) Data (IN x: ARRAY OF BYTE; beg, end: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF r.cur THEN
			IF ~r.started THEN r.started := TRUE; r.a0 := Kernel.AllocCount() END;
			FOR i := beg TO end - 1 DO
				IF x[i] MOD 256 # r.pos MOD 251 THEN INC(r.bad) END;
				INC(r.pos)
			END;
			INC(r.fileBytes, end - beg);
			r.a1 := Kernel.AllocCount()
		ELSE INC(r.fieldBytes, end - beg) END;
		RETURN TRUE
	END Data;

	PROCEDURE (r: Count) End (): BOOLEAN;
	BEGIN
		INC(r.ends);
		RETURN TRUE
	END End;

	PROCEDURE (r: Count) Done (c: WebServer.Conn);
	BEGIN
		INC(r.dones); r.inLen := LEN(c.w.in^); r.streamed := c.Streamed();
		IF ~c.RequestTrailer("x-sum", r.sum) THEN r.sum := "" END;
		c.ReplyStr(200, "text/plain", "stored")
	END Done;

	PROCEDURE Pump (ms: INTEGER);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT
			IF Poller.Wait(1) THEN END;
			srv.Expire
		UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE Setup*;
		VAR h: Hello;
	BEGIN
		srv := WebServer.NewServer();
		NEW(h); NEW(rcv); rcv.fname := ""; rcv.refuse := "";
		big := WebUpload.NewHandler(rcv, 8 * mb, 6 * mb, 4096, 8);
		small := WebUpload.NewHandler(rcv, 10000, 1000, 100, 4);
		srv.Handle("/hello", WebServer.allMethods, TRUE, h);
		srv.Handle("/up", {WebHttp.mPost}, TRUE, big);
		srv.Handle("/small", {WebHttp.mPost}, TRUE, small);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		rxLen := 0; WebUpload.mutations := {}
	END Setup;

	PROCEDURE Teardown*;
		VAR i: INTEGER;
	BEGIN
		WebUpload.mutations := {};
		FOR i := 0 TO LEN(cli) - 1 DO IF cli[i] # NIL THEN cli[i].Close; cli[i] := NIL END END;
		srv.CloseAll; Pump(20); srv := NIL
	END Teardown;

	PROCEDURE Connect (i: INTEGER): BOOLEAN;
		VAR res, p: INTEGER; adr: ARRAY 32 OF CHAR; t: ARRAY 12 OF CHAR;
	BEGIN
		p := srv.Port();
		adr := "127.0.0.1:";
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := adr + t;
		CommTCP.NewStream("", adr, cli[i], res);
		Pump(5);
		RETURN (res = CommStreams.done) & (cli[i] # NIL)
	END Connect;

	PROCEDURE Recv (i: INTEGER);
		VAR n: INTEGER;
	BEGIN
		IF cli[i] = NIL THEN RETURN END;
		cli[i].ReadBytes(rx, rxLen, rxCap - rxLen, n);
		IF n > 0 THEN INC(rxLen, n) END
	END Recv;

	PROCEDURE SendB (i: INTEGER; IN b: ARRAY OF BYTE; n: INTEGER): BOOLEAN;
		(* b[0, n) в сокет; FALSE — сервер закрыл соединение (отказ до конца тела) *)
		VAR k, w: INTEGER;
	BEGIN
		k := 0;
		WHILE k < n DO
			cli[i].WriteBytes(b, k, n - k, w); INC(k, w);
			IF w = 0 THEN
				IF ~cli[i].IsConnected() THEN RETURN FALSE END;
				Pump(1); Recv(i)
			END
		END;
		RETURN TRUE
	END SendB;

	PROCEDURE SendS (i: INTEGER; IN s: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO buf[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		RETURN SendB(i, buf, n)
	END SendS;

	PROCEDURE SendPattern (i, n: INTEGER; VAR pos: INTEGER): BOOLEAN;
		(* n байт образца (pos MOD 251, pos растёт); FALSE — сервер закрыл соединение *)
		VAR k, m, left: INTEGER;
	BEGIN
		left := n;
		WHILE left > 0 DO
			m := LEN(buf); IF m > left THEN m := left END;
			FOR k := 0 TO m - 1 DO buf[k] := S.VAL(BYTE, (pos + k) MOD 251) END;
			IF ~SendB(i, buf, m) THEN RETURN FALSE END;
			INC(pos, m); DEC(left, m)
		END;
		RETURN TRUE
	END SendPattern;

	PROCEDURE Occurs (IN pat: ARRAY OF SHORTCHAR): INTEGER;
		(* сколько раз pat встречается в принятом *)
		VAR i, j, m, c: INTEGER;
	BEGIN
		m := 0; WHILE pat[m] # 0X DO INC(m) END;
		c := 0;
		FOR i := 0 TO rxLen - m DO
			j := 0;
			WHILE (j < m) & (rx[i + j] MOD 256 = ORD(pat[j])) DO INC(j) END;
			IF j = m THEN INC(c) END
		END;
		RETURN c
	END Occurs;

	PROCEDURE WaitFor (i: INTEGER; IN pat: ARRAY OF SHORTCHAR; times, ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		WHILE (Occurs(pat) < times) & (Kernel.Time() - t0 < ms) DO Pump(2); Recv(i) END;
		RETURN Occurs(pat) >= times
	END WaitFor;

	PROCEDURE Closed (i, ms: INTEGER): BOOLEAN;
		(* сервер закрыл соединение *)
		VAR t0: LONGINT; n: INTEGER; b: ARRAY 64 OF BYTE;
	BEGIN
		t0 := Kernel.Time();
		WHILE Kernel.Time() - t0 < ms DO
			Pump(2);
			cli[i].ReadBytes(b, 0, 64, n);
			IF n > 0 THEN
				WHILE (n > 0) & (rxLen < rxCap) DO DEC(n); rx[rxLen] := b[n]; INC(rxLen) END
			ELSIF ~cli[i].IsConnected() THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Closed;

	PROCEDURE Num (n: INTEGER; OUT s: ARRAY OF SHORTCHAR);
		VAR d: ARRAY 16 OF CHAR; i: INTEGER;
	BEGIN
		Strings.IntToString(n, d);
		i := 0; WHILE d[i] # 0X DO s[i] := SHORT(d[i]); INC(i) END; s[i] := 0X
	END Num;

	PROCEDURE Hex (n: INTEGER; OUT s: ARRAY OF SHORTCHAR);
		VAR k, m, d: INTEGER;
	BEGIN
		k := 0; m := 1;
		WHILE (n DIV m >= 16) & (m < 100000000) DO m := m * 16 END;
		WHILE m > 0 DO
			d := n DIV m MOD 16;
			IF d < 10 THEN s[k] := SHORT(CHR(48 + d)) ELSE s[k] := SHORT(CHR(87 + d)) END;
			INC(k); m := m DIV 16
		END;
		s[k] := 0X
	END Hex;

	PROCEDURE ResetRcv;
	BEGIN
		rcv.parts := 0; rcv.ends := 0; rcv.dones := 0; rcv.fileBytes := 0; rcv.fieldBytes := 0; rcv.bad := 0;
		rcv.cur := FALSE; rcv.pos := 0; rcv.inLen := 0; rcv.started := FALSE; rcv.a0 := 0; rcv.a1 := 0; rcv.refuse := ""; rcv.sum := "";
		rxLen := 0
	END ResetRcv;

	PROCEDURE Upload (i: INTEGER; IN path: ARRAY OF SHORTCHAR; n: INTEGER): BOOLEAN;
		(* запрос с Content-Length: note + файл в n байт; FALSE — сервер оборвал отправку *)
		VAR t: ARRAY 16 OF SHORTCHAR; pos: INTEGER;
	BEGIN
		Num(preLen + n + postLen, t);
		IF ~SendS(i, "POST " + path + " HTTP/1.1" + crlf + "Host: t" + crlf + ctype + "Content-Length: " + t + crlf + crlf) THEN
			RETURN FALSE END;
		pos := 0;
		RETURN SendS(i, pre) & SendPattern(i, n, pos) & SendS(i, post)
	END Upload;

	PROCEDURE Chunk (i: INTEGER; IN s: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR h: ARRAY 12 OF SHORTCHAR;
	BEGIN
		Hex(LEN(s$), h);
		RETURN SendS(i, h + crlf + s + crlf)
	END Chunk;

	PROCEDURE ChunkPattern (i, n: INTEGER; VAR pos: INTEGER): BOOLEAN;
		VAR h: ARRAY 12 OF SHORTCHAR;
	BEGIN
		Hex(n, h);
		RETURN SendS(i, h + crlf) & SendPattern(i, n, pos) & SendS(i, crlf)
	END ChunkPattern;

	(* --- сценарии --------------------------------------------------------------------------------------- *)

	PROCEDURE LargeScenario;
		(* 3 МиБ при maxBody 1 МиБ: целы, буфер соединения не растёт с телом, keep-alive после загрузки *)
		VAR ok: BOOLEAN;
	BEGIN
		ResetRcv;
		UnitAssert.True(Connect(0), "клиент");
		ok := Upload(0, "/up", 3 * mb);
		UnitAssert.True(ok & WaitFor(0, "HTTP/1.1 200 OK", 1, 5000), "ответ 200");
		UnitAssert.True(Occurs("stored") = 1, "ответ получателя");
		UnitAssert.EqualInt(1, rcv.dones, "Done один раз");
		UnitAssert.EqualInt(2, rcv.parts, "две части");
		UnitAssert.EqualInt(2, rcv.ends, "два конца частей");
		UnitAssert.True(rcv.fileBytes = 3 * mb, "файл целиком");
		UnitAssert.EqualInt(2, SHORT(rcv.fieldBytes), "поле note");
		UnitAssert.EqualInt(0, rcv.bad, "байты файла верны");
		UnitAssert.True(rcv.fname = "big.bin", "имя файла");
		UnitAssert.True(rcv.streamed, "тело пришло потоком");
		UnitAssert.True(rcv.inLen <= 131072, "буфер соединения не вырос вслед за телом");
		(* тот же сокет: обычный запрос *)
		rxLen := 0;
		IF SendS(0, "GET /hello HTTP/1.1" + crlf + "Host: t" + crlf + crlf) THEN END;
		UnitAssert.True(WaitFor(0, "Hello, World!", 1, 2000), "keep-alive: следующий запрос на том же соединении")
	END LargeScenario;

	PROCEDURE ChunkedScenario;
		(* chunked: граница «CR LF -- XyZ --» разрезана между кусками *)
		VAR pos: INTEGER; ok: BOOLEAN;
	BEGIN
		ResetRcv;
		UnitAssert.True(Connect(0), "клиент");
		ok := SendS(0, "POST /up HTTP/1.1" + crlf + "Host: t" + crlf + ctype + "Transfer-Encoding: chunked" + crlf + crlf);
		pos := 0;
		ok := ok & Chunk(0, pre) & ChunkPattern(0, 1000, pos) & ChunkPattern(0, 5000, pos)
			& Chunk(0, crlf + "--X") & Chunk(0, "yZ--") & Chunk(0, crlf) & SendS(0, "0" + crlf + crlf);
		UnitAssert.True(ok & WaitFor(0, "HTTP/1.1 200 OK", 1, 3000), "ответ 200");
		UnitAssert.EqualInt(1, rcv.dones, "Done");
		UnitAssert.True(rcv.fileBytes = 6000, "файл целиком");
		UnitAssert.EqualInt(0, rcv.bad, "байты верны");
		UnitAssert.True(rcv.streamed, "потоком")
	END ChunkedScenario;

	PROCEDURE TrailerScenario;
		(* потоковый chunked-приём: заключительные поля после нулевого куска видны получателю в Done (ADR 0133) *)
		VAR pos: INTEGER; ok: BOOLEAN;
	BEGIN
		ResetRcv;
		UnitAssert.True(Connect(0), "клиент");
		ok := SendS(0, "POST /up HTTP/1.1" + crlf + "Host: t" + crlf + ctype + "Transfer-Encoding: chunked" + crlf + crlf);
		pos := 0;
		ok := ok & Chunk(0, pre) & ChunkPattern(0, 3000, pos) & Chunk(0, post)
			& SendS(0, "0" + crlf + "X-Sum: 3000" + crlf + "Host: x" + crlf + crlf);
		UnitAssert.True(ok & WaitFor(0, "HTTP/1.1 200 OK", 1, 3000), "ответ 200");
		UnitAssert.True(rcv.streamed, "потоком");
		UnitAssert.True(rcv.sum = "3000", "заключительное поле дошло до Serve")
	END TrailerScenario;

	PROCEDURE LimitsScenario;
		VAR ok: BOOLEAN; pos: INTEGER; i: INTEGER;
	BEGIN
		(* по Content-Length больше maxTotal — сразу 413, тело не читается *)
		ResetRcv;
		UnitAssert.True(Connect(0), "клиент");
		(* только заголовки: отказ до тела; хвост в пути сервер сбросил бы RST вместе с ответом (под wine так и бывает) *)
		ok := SendS(0, "POST /small HTTP/1.1" + crlf + "Host: t" + crlf + ctype + "Content-Length: 100100" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 413", 1, 3000), "413 по Content-Length");
		UnitAssert.True(Closed(0, 2000), "соединение закрыто");
		UnitAssert.EqualInt(0, rcv.dones, "получатель не звался");
		(* файл больше maxFile при теле в пределе: 413 по ходу *)
		ResetRcv; cli[0].Close; cli[0] := NIL;
		UnitAssert.True(Connect(0), "клиент 2");
		ok := Upload(0, "/small", 3000);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 413", 1, 3000), "413: файл больше предела");
		UnitAssert.True(rcv.fileBytes <= 1000, "получатель увидел не больше предела файла");
		UnitAssert.EqualInt(0, rcv.dones, "Done не звался");
		(* chunked без длины: предел тела настигает по ходу *)
		ResetRcv; cli[0].Close; cli[0] := NIL;
		UnitAssert.True(Connect(0), "клиент 3");
		ok := SendS(0, "POST /small HTTP/1.1" + crlf + "Host: t" + crlf + ctype + "Transfer-Encoding: chunked" + crlf + crlf)
			& Chunk(0, pre);
		pos := 0; i := 0;
		(* по куску и с паузой на ответ: сервер, закрывший соединение с недочитанным хвостом, может сбросить его (RST) вместе с ответом — под wine так и бывает, если хвост уже в пути *)
		WHILE ok & (i < 20) & (Occurs("HTTP/1.1 413") = 0) DO ok := ChunkPattern(0, 900, pos); INC(i); Pump(3); Recv(0) END;
		UnitAssert.True(WaitFor(0, "HTTP/1.1 413", 1, 3000), "413 по ходу chunked");
		UnitAssert.EqualInt(0, rcv.dones, "Done не звался (chunked)")
	END LimitsScenario;

	PROCEDURE ErrorsScenario;
		VAR ok: BOOLEAN; pos: INTEGER; t: ARRAY 16 OF SHORTCHAR;
	BEGIN
		(* не multipart *)
		ResetRcv;
		UnitAssert.True(Connect(0), "клиент");
		ok := SendS(0, "POST /up HTTP/1.1" + crlf + "Host: t" + crlf + "Content-Type: text/plain" + crlf + "Content-Length: 3" + crlf + crlf + "abc");
		UnitAssert.True(WaitFor(0, "HTTP/1.1 415", 1, 3000), "415: не multipart");
		(* оборванное тело: последней границы нет *)
		ResetRcv;
		Num(preLen + 10, t); pos := 0;
		ok := SendS(0, "POST /up HTTP/1.1" + crlf + "Host: t" + crlf + ctype + "Content-Length: " + t + crlf + crlf + pre)
			& SendPattern(0, 10, pos);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 400", 1, 3000), "400: тело без последней границы");
		UnitAssert.EqualInt(0, rcv.dones, "Done не звался");
		(* неверная часть: без name *)
		ResetRcv; cli[0].Close; cli[0] := NIL;
		UnitAssert.True(Connect(0), "клиент 2");
		noName := "--XyZ" + crlf + 'Content-Disposition: form-data; filename="a"' + crlf + crlf + "v" + crlf + "--XyZ--" + crlf;
		Num(LEN(noName$), t);
		ok := SendS(0, "POST /up HTTP/1.1" + crlf + "Host: t" + crlf + ctype + "Content-Length: " + t + crlf + crlf + noName);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 400", 1, 3000), "400: часть без name");
		(* отказ получателя *)
		ResetRcv; cli[0].Close; cli[0] := NIL;
		rcv.refuse := "note";
		UnitAssert.True(Connect(0), "клиент 3");
		ok := Upload(0, "/up", 100);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 422", 1, 3000), "422: получатель отверг часть");
		UnitAssert.EqualInt(0, rcv.dones, "Done не звался (отказ)");
		(* метод — только POST (маршрут) *)
		ResetRcv; cli[0].Close; cli[0] := NIL;
		UnitAssert.True(Connect(0), "клиент 4");
		ok := SendS(0, "GET /up HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		UnitAssert.True(WaitFor(0, "HTTP/1.1 405", 1, 3000), "405 на GET")
	END ErrorsScenario;

	PROCEDURE DripScenario;
		(* заголовок и начало тела по байту: разбор не зависит от разреза и в потоковом режиме *)
		VAR i, n: INTEGER; t: ARRAY 16 OF SHORTCHAR; head: ARRAY 300 OF SHORTCHAR; one: ARRAY 2 OF SHORTCHAR; pos: INTEGER;
			ok: BOOLEAN;
	BEGIN
		ResetRcv;
		UnitAssert.True(Connect(0), "клиент");
		Num(preLen + 2000 + postLen, t);
		head := "POST /up HTTP/1.1" + crlf + "Host: t" + crlf + ctype + "Content-Length: " + t + crlf + crlf + pre;
		n := LEN(head$); one[1] := 0X; ok := TRUE;
		FOR i := 0 TO n - 1 DO one[0] := head[i]; ok := ok & SendS(0, one); Pump(0) END;
		pos := 0;
		ok := ok & SendPattern(0, 2000, pos) & SendS(0, post);
		UnitAssert.True(ok & WaitFor(0, "HTTP/1.1 200 OK", 1, 5000), "ответ 200");
		UnitAssert.True(rcv.fileBytes = 2000, "файл целиком");
		UnitAssert.EqualInt(0, rcv.bad, "байты верны")
	END DripScenario;

	PROCEDURE WholeBodyScenario;
		(* тело целиком в буфере (как при HTTP/2): тот же результат, тело не потоковое *)
		VAR ok: BOOLEAN;
	BEGIN
		ResetRcv;
		UnitAssert.True(Connect(0), "клиент");
		ok := Upload(0, "/up", 100000);
		UnitAssert.True(ok & WaitFor(0, "HTTP/1.1 200 OK", 1, 3000), "ответ 200");
		UnitAssert.EqualInt(1, rcv.dones, "Done");
		UnitAssert.True(rcv.fileBytes = 100000, "файл целиком");
		UnitAssert.EqualInt(0, rcv.bad, "байты верны");
		UnitAssert.True(~rcv.streamed, "тело не потоковое")
	END WholeBodyScenario;

	PROCEDURE Red (m: INTEGER; sc: PROCEDURE): BOOLEAN;
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		WebUpload.mutations := {m};
		sc;
		WebUpload.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END Red;

	(* --- тесты ---------------------------------------------------------------------------------------- *)

	PROCEDURE TestLargeStreamed*;
	BEGIN LargeScenario
	END TestLargeStreamed;

	PROCEDURE TestChunkedSplitBoundary*;
	BEGIN ChunkedScenario
	END TestChunkedSplitBoundary;

	PROCEDURE TestChunkedTrailer*;
	BEGIN TrailerScenario
	END TestChunkedTrailer;

	PROCEDURE TestLimits*;
	BEGIN LimitsScenario
	END TestLimits;

	PROCEDURE TestErrors*;
	BEGIN ErrorsScenario
	END TestErrors;

	PROCEDURE TestByteByByteHead*;
	BEGIN DripScenario
	END TestByteByByteHead;

	PROCEDURE TestWholeBody*;
		(* порча mutNoStream как режим: тело копится, Serve разбирает его целиком *)
	BEGIN
		WebUpload.mutations := {WebUpload.mutNoStream};
		WholeBodyScenario;
		WebUpload.mutations := {}
	END TestWholeBody;

	PROCEDURE TestSmallReads*;
		(* сокет отдаётся по 1000 байт за чтение, весь запрос уже в сокете: девятое чтение за подход исчерпывает предел чтений
		   (ADR 0135); прочитанный хвост разбирается, ответ приходит, а не ждёт байтов, которых больше не будет *)
		VAR ok: BOOLEAN; w: DribbleWrap;
	BEGIN
		ResetRcv;
		lim := 1000;
		NEW(w); srv.SetWrap(w);
		UnitAssert.True(Connect(0), "клиент");
		ok := Upload(0, "/up", 8000);
		UnitAssert.True(ok & WaitFor(0, "HTTP/1.1 200 OK", 1, 3000), "ответ 200");
		UnitAssert.True(rcv.fileBytes = 8000, "файл целиком");
		UnitAssert.EqualInt(0, rcv.bad, "байты верны")
	END TestSmallReads;

	PROCEDURE TestNoAllocationsPerChunk*;
		(* между первым и последним куском файла сервер и разбор ничего не выделяют *)
		VAR ok: BOOLEAN; num: ARRAY 16 OF CHAR;
	BEGIN
		ResetRcv;
		UnitAssert.True(Connect(0), "клиент");
		ok := Upload(0, "/up", 3 * mb);
		UnitAssert.True(ok & WaitFor(0, "HTTP/1.1 200 OK", 1, 5000), "ответ 200");
		Strings.IntToString(SHORT(rcv.a1 - rcv.a0), num);
		Console.WriteStr("Upload allocs (3 МиБ)=" + num); Console.WriteLn;
		UnitAssert.True(rcv.a1 - rcv.a0 <= 2, "выделений на куски файла нет")
	END TestNoAllocationsPerChunk;

	PROCEDURE TestMutNoStream*;
	BEGIN UnitAssert.True(Red(WebUpload.mutNoStream, LargeScenario), "тело, копящееся целиком, ловится")
	END TestMutNoStream;

BEGIN
	tmp := pre; preLen := LEN(tmp$);
	tmp := post; postLen := LEN(tmp$)
END Web_devUpload.

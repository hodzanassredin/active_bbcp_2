MODULE Obx_devWebMulti;
(** Тест примера ObxWebMulti (ADR 0126): две формы на одной странице WebElm по WebSocket — профиль из записи (Meta) и
	обращение с файлом; файл приходит отдельным запросом multipart на /multi/up потоком, сессия узнаёт о нём письмом и
	ставит имя и размер. Каждое ожидание — по признаку, которого нет в прежнем кадре (кадры идут вслед за событиями). *)

	IMPORT S := SYSTEM, Kernel, CommStreams, CommTCP, Poller, ActorV, WebServer, WebWs, WebElm, ObxWebMulti, UnitAssert;

	CONST
		rxCap = 262144;
		upLen = 5000;
		crlf = 0DX + 0AX;

	VAR
		srv: WebServer.Server;
		cli: CommStreams.Stream;
		rx, last: ARRAY rxCap OF BYTE;
		rxLen, lastLen: INTEGER;

	PROCEDURE Pump (ms: INTEGER);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT
			IF ActorV.Drain() >= 0 THEN END;
			IF Poller.Wait(1) THEN END;
			srv.Expire
		UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE Setup*;
		VAR a: WebElm.App;
	BEGIN
		srv := WebServer.NewServer();
		a := ObxWebMulti.Build(srv);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		rxLen := 0; lastLen := 0
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF cli # NIL THEN cli.Close; cli := NIL END;
		srv.CloseAll; Pump(20); srv := NIL
	END Teardown;

	PROCEDURE Send (IN x: ARRAY OF BYTE; n: INTEGER);
		VAR w, k: INTEGER;
	BEGIN
		k := 0;
		WHILE k < n DO cli.WriteBytes(x, k, n - k, w); INC(k, w); IF w = 0 THEN Pump(1) END END
	END Send;

	PROCEDURE SendS (IN s: ARRAY OF SHORTCHAR);
		VAR x: ARRAY 1024 OF BYTE; n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO x[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		Send(x, n)
	END SendS;

	PROCEDURE Ev (IN s: ARRAY OF SHORTCHAR);
		(* событие кадром текста с маской *)
		VAR f: ARRAY 256 OF BYTE; pos, i, n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO INC(n) END;
		pos := 0; i := WebWs.PutHeader(f, pos, TRUE, WebWs.opText, n, TRUE, 05060708H);
		FOR i := 0 TO n - 1 DO f[pos + i] := S.VAL(BYTE, ORD(s[i])) END;
		WebWs.Unmask(f, pos - 4, pos, n);
		Send(f, pos + n)
	END Ev;

	PROCEDURE Frames;
		(* целые кадры сервера; последний вид (без первой буквы) — в last *)
		VAR p, hl, len, i: INTEGER;
	BEGIN
		p := 0;
		LOOP
			IF rxLen - p < 2 THEN EXIT END;
			len := rx[p + 1] MOD 128; hl := 2;
			IF len = 126 THEN
				IF rxLen - p < 4 THEN EXIT END;
				len := (rx[p + 2] MOD 256) * 256 + rx[p + 3] MOD 256; hl := 4
			END;
			IF rxLen - p < hl + len THEN EXIT END;
			IF rx[p] MOD 16 = WebWs.opText THEN
				FOR i := 1 TO len - 1 DO last[i - 1] := rx[p + hl + i] END; lastLen := len - 1
			END;
			INC(p, hl + len)
		END;
		FOR i := p TO rxLen - 1 DO rx[i - p] := rx[i] END; DEC(rxLen, p)
	END Frames;

	PROCEDURE Has (IN pat: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i, j, m: INTEGER;
	BEGIN
		m := 0; WHILE pat[m] # 0X DO INC(m) END;
		FOR i := 0 TO lastLen - m DO
			j := 0; WHILE (j < m) & (last[i + j] MOD 256 = ORD(pat[j])) DO INC(j) END;
			IF j = m THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Has;

	PROCEDURE Wait (IN pat: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR t0: LONGINT; k: INTEGER;
	BEGIN
		t0 := Kernel.Time();
		LOOP
			Pump(1); cli.ReadBytes(rx, rxLen, rxCap - rxLen, k); IF k > 0 THEN INC(rxLen, k) END;
			Frames;
			IF Has(pat) THEN RETURN TRUE END;
			IF Kernel.Time() - t0 > 3000 THEN RETURN FALSE END
		END
	END Wait;

	PROCEDURE WaitGone (IN pat: ARRAY OF SHORTCHAR): BOOLEAN;
		(* Ждёт кадра, в котором pat уже нет: Wait по образцу, который есть и в прежнем виде, возвращается на прежнем кадре
			(гонка под wine: ответ на событие не успевает за первым опросом) *)
		VAR t0: LONGINT; k: INTEGER;
	BEGIN
		t0 := Kernel.Time();
		LOOP
			Pump(1); cli.ReadBytes(rx, rxLen, rxCap - rxLen, k); IF k > 0 THEN INC(rxLen, k) END;
			Frames;
			IF ~Has(pat) THEN RETURN TRUE END;
			IF Kernel.Time() - t0 > 3000 THEN RETURN FALSE END
		END
	END WaitGone;

	PROCEDURE Open;
		VAR res, p, k: INTEGER; adr: ARRAY 32 OF CHAR; t: ARRAY 12 OF CHAR;
	BEGIN
		p := srv.Port();
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := "127.0.0.1:"; adr := adr + t;
		CommTCP.NewStream("", adr, cli, res);
		UnitAssert.True((res = CommStreams.done) & (cli # NIL), "клиент");
		SendS("GET /multi/ws HTTP/1.1" + crlf + "Host: t" + crlf + "Upgrade: websocket" + crlf + "Connection: Upgrade" + crlf
			+ "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==" + crlf + "Sec-WebSocket-Version: 13" + crlf + crlf);
		k := 0;
		WHILE (k < 300) & (rxLen < 129) DO Pump(1); cli.ReadBytes(rx, rxLen, rxCap - rxLen, p); IF p > 0 THEN INC(rxLen, p) END; INC(k) END;
		UnitAssert.True(rxLen >= 129, "101");
		FOR k := 129 TO rxLen - 1 DO rx[k - 129] := rx[k] END; DEC(rxLen, 129)
	END Open;

	PROCEDURE Upload (name: INTEGER);
		(* файл r.bin в upLen байт отдельным соединением; ответ 200 *)
		VAR up: CommStreams.Stream; res, p, k, w, n: INTEGER; adr: ARRAY 32 OF CHAR; t: ARRAY 12 OF CHAR;
			b: ARRAY 8192 OF BYTE; s: ARRAY 1024 OF SHORTCHAR; resp: ARRAY 512 OF BYTE; rl: INTEGER; t0: LONGINT;
			pre, post: ARRAY 256 OF SHORTCHAR; len: ARRAY 12 OF SHORTCHAR;

		PROCEDURE Out (IN x: ARRAY OF SHORTCHAR);
			VAR i, m, w: INTEGER;
		BEGIN
			m := 0; WHILE x[m] # 0X DO b[m] := S.VAL(BYTE, ORD(x[m])); INC(m) END;
			i := 0;
			WHILE i < m DO up.WriteBytes(b, i, m - i, w); INC(i, w); IF w = 0 THEN Pump(1) END END
		END Out;

	BEGIN
		p := srv.Port();
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := "127.0.0.1:"; adr := adr + t;
		CommTCP.NewStream("", adr, up, res);
		UnitAssert.True((res = CommStreams.done) & (up # NIL), "клиент загрузки");
		pre := "--B1" + crlf + 'Content-Disposition: form-data; name="doc"; filename="r.bin"' + crlf + "Content-Type: application/octet-stream" + crlf + crlf;
		post := crlf + "--B1--" + crlf;
		n := LEN(pre$) + upLen + LEN(post$);
		len[0] := SHORT(CHR(48 + n DIV 1000 MOD 10)); len[1] := SHORT(CHR(48 + n DIV 100 MOD 10));
		len[2] := SHORT(CHR(48 + n DIV 10 MOD 10)); len[3] := SHORT(CHR(48 + n MOD 10)); len[4] := 0X;
		s := "POST /multi/up HTTP/1.1" + crlf + "Host: t" + crlf + "Content-Type: multipart/form-data; boundary=B1" + crlf
			+ "Content-Length: " + len + crlf + crlf;
		Out(s); Out(pre);
		k := 0;
		WHILE k < upLen DO
			w := upLen - k; IF w > LEN(b) THEN w := LEN(b) END;
			FOR p := 0 TO w - 1 DO b[p] := S.VAL(BYTE, (k + p) MOD 251) END;
			p := 0; res := 0;
			WHILE p < w DO up.WriteBytes(b, p, w - p, res); INC(p, res); IF res = 0 THEN Pump(1) END END;
			INC(k, w)
		END;
		Out(post);
		rl := 0; t0 := Kernel.Time();
		WHILE (rl < 12) & (Kernel.Time() - t0 < 3000) DO
			Pump(2); up.ReadBytes(resp, rl, LEN(resp) - rl, w); IF w > 0 THEN INC(rl, w) END
		END;
		UnitAssert.True((rl >= 12) & (resp[9] = 50) & (resp[10] = 48) & (resp[11] = 48), "загрузка принята: HTTP/1.1 200");
		up.Close
	END Upload;

	PROCEDURE TestTwoForms*;
		(* коды: профиль 100 + поле (имя 0, возраст 1, подписка 2), отправка 228; обращение 300 + поле (тема 0, файл 1), отправка 428 *)
	BEGIN
		Open;
		UnitAssert.True(Wait("<h2>Profile</h2>") & Has("<h2>Request</h2>"), "первый вид: обе формы");
		UnitAssert.True(Has('id="p-f-name"') & Has('id="p-f-age"') & Has('id="f-f-subject"') & Has('id="f-f-doc" type="file"'), "поля с приставками форм");
		UnitAssert.True(~Has('id="f-name"') & ~Has('id="f-subject"'), "общих id нет");
		(* профиль: пусто — отказ, затем верно и принято; поля записи сохранены Store *)
		Ev("e228 ");
		UnitAssert.True(Wait('id="p-form-bad"'), "пустой профиль отвергнут");
		UnitAssert.True(Has('id="p-e-name">required') & Has('id="p-e-age">required') & ~Has('id="f-e-subject"'), "ошибки только первой формы");
		Ev("e100 Anna"); Ev("e101 17");
		UnitAssert.True(Wait('id="p-e-age">not in range'), "возраст вне 18..120");
		Ev("e101 33"); Ev("e102 1"); Ev("e228 ");
		UnitAssert.True(Wait('id="saved">saved=1 age=33 news'), "профиль принят и записан в запись");
		(* обращение: тема и файл *)
		Ev("e428 ");
		UnitAssert.True(Wait('id="f-e-doc">required'), "обращение без файла отвергнуто");
		UnitAssert.True(Has('id="saved">saved=1'), "профиль в той же странице цел");
		Ev("e300 Hello");
		UnitAssert.True(WaitGone('id="f-e-subject">required') , "тема исправлена");
		Upload(0);
		UnitAssert.True(Wait('id="docsize">doc=5000') & Has('id="f-n-doc">r.bin') & ~Has('id="f-e-doc"'), "файл получен: имя и размер из загрузки, ошибка снята");
		Ev("e428 ");
		UnitAssert.True(Wait('id="sent">sent=1'), "обращение принято");
		UnitAssert.True(Has('id="saved">saved=1'), "обе формы приняты независимо")
	END TestTwoForms;

END Obx_devWebMulti.

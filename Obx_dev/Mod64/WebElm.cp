MODULE Obx_devWebElm;
(** Тест примера ObxWebElm: счётчик и список задач по WebSocket ведут себя так, как описано в странице примера. *)

	IMPORT S := SYSTEM, Kernel, CommStreams, CommTCP, Poller, ActorV, WebServer, WebWs, WebElm, ObxWebElm, UnitAssert;

	CONST
		rxCap = 262144;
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
		a := ObxWebElm.Build(srv);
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

	PROCEDURE Open;
		VAR res, p, k: INTEGER; adr: ARRAY 32 OF CHAR; t: ARRAY 12 OF CHAR;
	BEGIN
		p := srv.Port();
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := "127.0.0.1:"; adr := adr + t;
		CommTCP.NewStream("", adr, cli, res);
		UnitAssert.True((res = CommStreams.done) & (cli # NIL), "клиент");
		SendS("GET /elm/ws HTTP/1.1" + crlf + "Host: t" + crlf + "Upgrade: websocket" + crlf + "Connection: Upgrade" + crlf
			+ "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==" + crlf + "Sec-WebSocket-Version: 13" + crlf + crlf);
		k := 0;
		WHILE (k < 300) & (rxLen < 129) DO Pump(1); cli.ReadBytes(rx, rxLen, rxCap - rxLen, p); IF p > 0 THEN INC(rxLen, p) END; INC(k) END;
		UnitAssert.True(rxLen >= 129, "101");
		FOR k := 129 TO rxLen - 1 DO rx[k - 129] := rx[k] END; DEC(rxLen, 129)
	END Open;

	PROCEDURE TestApp*;
	BEGIN
		Open;
		UnitAssert.True(Wait('<b id="count">0</b>'), "первый вид: счётчик 0");
		Ev("e1"); Ev("e1"); Ev("e2"); Ev("e1");
		UnitAssert.True(Wait('<b id="count">2</b>'), "+ + - +");
		Ev("e3 milk"); Ev("e3 bread"); Ev("e3 <tea>");
		UnitAssert.True(Wait("&lt;tea&gt;"), "три задачи, текст экранирован");
		UnitAssert.True(Has('<p id="left">3 left'), "три активные");
		Ev("e4 1");
		UnitAssert.True(Wait("<s>bread</s>"), "сделано — зачёркнуто");
		UnitAssert.True(Has('<p id="left">2 left'), "две активные");
		Ev("e7 2");
		UnitAssert.True(Wait('<ul><li><input type="checkbox" data-change="4" data-arg="1"'), "фильтр «сделанные»");
		UnitAssert.True(~Has("milk") & Has("bread"), "видна только сделанная");
		Ev("e7 0"); Ev("e8 mil");
		UnitAssert.True(Wait('value="mil"'), "поиск применён по сроку Debounce");
		UnitAssert.True(Has("milk") & ~Has("bread"), "найдена одна");
		Ev("e8 "); Ev("e6");
		UnitAssert.True(Wait('<p id="left">2 left'), "сделанные убраны");
		UnitAssert.True(~Has("bread") & Has("milk"), "bread убрана");
		Ev("e5 0");
		UnitAssert.True(Wait('<p id="left">1 left'), "удалена первая");
		UnitAssert.True(~Has("milk"), "milk удалена");
		UnitAssert.True(Has('data-click="6"'), "кнопка с кодом события")
	END TestApp;

END Obx_devWebElm.

MODULE Obx_devWebApp;
(** Тест примера ObxWebApp: приложение на WebChain/WebReply отвечает по сокету так, как описано в странице примера. *)

	IMPORT S := SYSTEM, Kernel, CommStreams, CommTCP, Poller, WebServer, WebChain, ObxWebApp, UnitAssert;

	CONST
		rxCap = 65536;
		crlf = 0DX + 0AX;

	VAR
		srv: WebServer.Server;
		cli: CommStreams.Stream;
		rx: ARRAY rxCap OF BYTE;
		rxLen: INTEGER;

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
		VAR t: WebChain.Table;
	BEGIN
		srv := WebServer.NewServer();
		t := ObxWebApp.Build(srv);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		rxLen := 0
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		IF cli # NIL THEN cli.Close; cli := NIL END;
		srv.CloseAll; Pump(20); srv := NIL
	END Teardown;

	PROCEDURE Connect (): BOOLEAN;
		VAR res, p: INTEGER; adr: ARRAY 32 OF CHAR; t: ARRAY 12 OF CHAR;
	BEGIN
		p := srv.Port();
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := "127.0.0.1:"; adr := adr + t;
		CommTCP.NewStream("", adr, cli, res);
		Pump(5);
		RETURN (res = CommStreams.done) & (cli # NIL)
	END Connect;

	PROCEDURE Send (IN s: ARRAY OF SHORTCHAR);
		VAR b: ARRAY 1024 OF BYTE; n, w, k: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO b[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		k := 0;
		WHILE k < n DO
			cli.WriteBytes(b, k, n - k, w); INC(k, w);
			IF w = 0 THEN Pump(1) END
		END
	END Send;

	PROCEDURE Count (IN pat: ARRAY OF SHORTCHAR): INTEGER;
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
	END Count;

	PROCEDURE Get (IN path, hdr: ARRAY OF SHORTCHAR; bodyLen: INTEGER): BOOLEAN;
		VAR t0: LONGINT; n, k: INTEGER;
	BEGIN
		rxLen := 0;
		Send("GET " + path + " HTTP/1.1" + crlf + "Host: t" + crlf + hdr + crlf);
		t0 := Kernel.Time();
		LOOP
			Pump(1);
			cli.ReadBytes(rx, rxLen, rxCap - rxLen, n);
			IF n > 0 THEN INC(rxLen, n) END;
			k := 0;
			WHILE (k < rxLen - 3) & ~((rx[k] = 13) & (rx[k + 1] = 10) & (rx[k + 2] = 13) & (rx[k + 3] = 10)) DO INC(k) END;
			IF (k < rxLen - 3) & (rxLen - (k + 4) >= bodyLen) THEN RETURN TRUE END;
			IF Kernel.Time() - t0 > 3000 THEN RETURN FALSE END
		END
	END Get;

	PROCEDURE TestApp*;
		CONST tok = "X-Token: secret" + crlf;
	BEGIN
		UnitAssert.True(Connect(), "клиент");
		UnitAssert.True(Get("/json", "", 27), "/json");
		UnitAssert.EqualInt(1, Count('{"message":"Hello, World!"}'), "JSON");
		UnitAssert.True(Get("/go/5", "", 0), "/go/5");
		UnitAssert.EqualInt(1, Count("HTTP/1.1 302"), "302");
		UnitAssert.EqualInt(1, Count("Location: /api/users/5"), "редирект по обратной печати");
		UnitAssert.True(Get("/api/users/5", "", 12), "без токена");
		UnitAssert.EqualInt(1, Count("HTTP/1.1 401"), "401 без заголовка");
		UnitAssert.True(Get("/api/users/5", tok, 22), "с токеном");
		UnitAssert.EqualInt(1, Count('{"id":5,"name":"user"}'), "пользователь");
		UnitAssert.True(Get("/api/greet/%3Cb%3E", tok, 20), "greet");
		UnitAssert.EqualInt(1, Count("<h1>Hello, &lt;b&gt;</h1>"), "имя экранировано");
		UnitAssert.True(Get("/", "", 100), "/");
		UnitAssert.EqualInt(1, Count('href="/api/users/7"'), "ссылка напечатана по маршруту");
		UnitAssert.EqualInt(1, Count('href="/api/greet/Ann%20%26%20Bob"'), "строка закодирована");
		UnitAssert.True(Get("/api/log", tok, 20), "журнал");
		UnitAssert.EqualInt(1, Count("GET /api/users/5 401"), "в журнале отказ");
		UnitAssert.EqualInt(1, Count("GET /api/users/5 200"), "в журнале успех")
	END TestApp;

END Obx_devWebApp.

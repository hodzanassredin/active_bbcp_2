MODULE Crypto_devTlsMem;
(** Память простаивающего TLS-соединения сервера (CryptoTLSPush): N сессий рукопожатием в памяти, затем
	Kernel.Used после сборки мусора, байт на сессию. Сертификат и ключ — TLS_CERT и TLS_KEY (пути), N — TLS_N.
	Команда Run (ядро active). *)

	IMPORT S := SYSTEM, Kernel, Console, Strings, Libc := LinLibc, CryptoTLS, CryptoTLSPush;

	TYPE Sessions = POINTER TO ARRAY OF CryptoTLSPush.Session;

	VAR sctx, cctx: CryptoTLS.Context; srvs, clis: Sessions; n: INTEGER; base: LONGINT;

	PROCEDURE Env (IN n: ARRAY OF SHORTCHAR; OUT v: ARRAY OF CHAR);
		VAR nm: ARRAY 32 OF SHORTCHAR; e: Libc.PtrSTR; i: INTEGER;
	BEGIN
		nm := n$; v[0] := 0X;
		e := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(nm)));
		IF e # NIL THEN i := 0; WHILE (i < LEN(v) - 1) & (e[i] # 0X) DO v[i] := e[i]; INC(i) END; v[i] := 0X END
	END Env;

	PROCEDURE Pump (a, b: CryptoTLSPush.Session): BOOLEAN;
		(* вывод a — ввод b; TRUE, если что-то перетекло *)
		VAR buf: ARRAY 4096 OF BYTE; n: INTEGER; moved: BOOLEAN;
	BEGIN
		moved := FALSE;
		LOOP
			a.Output(buf, 0, LEN(buf), n);
			IF n <= 0 THEN EXIT END;
			a.Consumed(n); b.Feed(buf, 0, n); b.Step; moved := TRUE
		END;
		RETURN moved
	END Pump;

	PROCEDURE Done (IN what: ARRAY OF CHAR);
		VAR st: ARRAY 24 OF CHAR;
	BEGIN
		IF what = "setup" THEN base := Kernel.Used() END;
		Strings.IntToString(SHORT((Kernel.Used() - base) DIV n), st);
		Console.WriteStr("куча на сессию, байт: "); Console.WriteStr(st); Console.WriteLn;
		Console.WriteStr("OK "); Console.WriteStr(what); Console.WriteLn
	END Done;

	PROCEDURE Setup*;
		VAR cert, key, ns, pq: ARRAY 256 OF CHAR; ok: BOOLEAN; res: INTEGER;
	BEGIN
		Env("TLS_CERT", cert); Env("TLS_KEY", key); Env("TLS_N", ns); Env("TLS_PQ", pq);
		Strings.StringToInt(ns, n, res); IF (res # 0) OR (n < 1) THEN n := 200 END;
		sctx := CryptoTLS.NewContext();
		ok := sctx.LoadCertificateFile(cert);
		IF ~sctx.LoadPrivateKeyFile(key) THEN ok := sctx.LoadEcPrivateKeyFile(key) END;
		cctx := CryptoTLS.NewContext();
		ok := cctx.AddTrustedFile(cert);
		IF pq = "0" THEN sctx.SetPqHybrid(FALSE); cctx.SetPqHybrid(FALSE) END;	(* TLS_PQ=0 — без гибрида X25519MLKEM768 *)
		NEW(srvs, n); NEW(clis, n);
		Kernel.Collect; Kernel.Collect; Kernel.Collect;
		Done("setup")
	END Setup;

	PROCEDURE Servers*;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO srvs[i] := CryptoTLSPush.NewServer(sctx) END;
		Kernel.Collect; Kernel.Collect; Kernel.Collect; Done("servers")
	END Servers;

	PROCEDURE Clients*;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO clis[i] := CryptoTLSPush.NewClient(cctx, "localhost") END;
		Kernel.Collect; Kernel.Collect; Kernel.Collect; Done("clients")
	END Clients;

	PROCEDURE Handshakes*;
		VAR i, k: INTEGER; ok: BOOLEAN; t0: LONGINT; st: ARRAY 24 OF CHAR;
	BEGIN
		t0 := Kernel.Time();
		FOR i := 0 TO n - 1 DO
			k := 0;
			WHILE ~(srvs[i].Established() & clis[i].Established() & (srvs[i].Pending() = 0) & (clis[i].Pending() = 0)) & (k < 50) DO
				ok := Pump(clis[i], srvs[i]); ok := Pump(srvs[i], clis[i]); INC(k)
			END
		END;
		t0 := Kernel.Time() - t0;
		Strings.IntToString(SHORT(t0 * 1000 DIV n), st); Console.WriteStr("мкс на рукопожатие (клиент и сервер): "); Console.WriteStr(st); Console.WriteLn;
		Kernel.Collect; Kernel.Collect; Kernel.Collect; Done("handshakes")
	END Handshakes;

	PROCEDURE HandshakesDrop*;
		VAR i, k: INTEGER; ok: BOOLEAN; c: CryptoTLSPush.Session;
	BEGIN
		FOR i := 0 TO n - 1 DO
			c := CryptoTLSPush.NewClient(cctx, "localhost");
			k := 0;
			WHILE ~(srvs[i].Established() & c.Established() & (srvs[i].Pending() = 0) & (c.Pending() = 0)) & (k < 50) DO
				ok := Pump(c, srvs[i]); ok := Pump(srvs[i], c); INC(k)
			END
		END;
		c := NIL;
		Kernel.Collect; Kernel.Collect; Kernel.Collect; Done("handshakesdrop")
	END HandshakesDrop;

	PROCEDURE WriteNum (IN what: ARRAY OF CHAR; x: LONGINT);
		VAR st: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, st); Console.WriteStr(what); Console.WriteStr(st); Console.WriteLn
	END WriteNum;

	PROCEDURE Allocs*;
		(** Выделений на пару «сервер + клиент» от создания до конца рукопожатия (Kernel.AllocCount), среднее по n парам. *)
		VAR i, k: INTEGER; ok: BOOLEAN; a0: LONGINT; s, c: CryptoTLSPush.Session;
	BEGIN
		a0 := Kernel.AllocCount();
		FOR i := 0 TO n - 1 DO
			s := CryptoTLSPush.NewServer(sctx); c := CryptoTLSPush.NewClient(cctx, "localhost");
			k := 0;
			WHILE ~(s.Established() & c.Established() & (s.Pending() = 0) & (c.Pending() = 0)) & (k < 50) DO
				ok := Pump(c, s); ok := Pump(s, c); INC(k)
			END
		END;
		WriteNum("выделений на пару соединений: ", (Kernel.AllocCount() - a0) DIV n);
		Console.WriteStr("OK allocs"); Console.WriteLn
	END Allocs;

	PROCEDURE Bulk*;
		(** 100 МБ от клиента к серверу в памяти записями по 16 КиБ (после Keep — без выделений): МБ/с и выделения
			на этапе данных. Число мегабайт — TLS_MB (по умолчанию 100). *)
		VAR s, c: CryptoTLSPush.Session; buf, dst: POINTER TO ARRAY OF BYTE; ob: ARRAY 4096 OF BYTE;
			i, k, m, got, total, chunk, mb, res: INTEGER; ok: BOOLEAN; t0, a0: LONGINT; ms: ARRAY 24 OF CHAR;
	BEGIN
		Env("TLS_MB", ms); Strings.StringToInt(ms, mb, res); IF (res # 0) OR (mb < 1) THEN mb := 100 END;
		s := CryptoTLSPush.NewServer(sctx); c := CryptoTLSPush.NewClient(cctx, "localhost");
		k := 0;
		WHILE ~(s.Established() & c.Established() & (s.Pending() = 0) & (c.Pending() = 0)) & (k < 50) DO
			ok := Pump(c, s); ok := Pump(s, c); INC(k)
		END;
		s.Keep; c.Keep;
		chunk := 16384; NEW(buf, chunk); NEW(dst, chunk);
		FOR i := 0 TO chunk - 1 DO buf[i] := SHORT(SHORT(i MOD 100)) END;
		total := mb * 1024 * 1024 DIV chunk;
		(* прогрев: очереди сессий доходят до рабочего размера *)
		FOR i := 0 TO 3 DO
			ok := c.Write(buf, 0, chunk); ok := Pump(c, s); s.Step;
			REPEAT s.ReadPlain(dst, 0, chunk, got) UNTIL got = 0
		END;
		a0 := Kernel.AllocCount(); t0 := Kernel.Time();
		FOR i := 1 TO total DO
			ok := c.Write(buf, 0, chunk);
			LOOP
				c.Output(ob, 0, LEN(ob), m);
				IF m <= 0 THEN EXIT END;
				c.Consumed(m); s.Feed(ob, 0, m)
			END;
			s.Step;
			REPEAT s.ReadPlain(dst, 0, chunk, got) UNTIL got = 0
		END;
		t0 := Kernel.Time() - t0; IF t0 = 0 THEN t0 := 1 END;
		WriteNum("мс: ", t0);
		WriteNum("МБ/с: ", LONG(total) * chunk * 1000 DIV t0 DIV (1024 * 1024));
		WriteNum("выделений на этапе данных: ", Kernel.AllocCount() - a0);
		Console.WriteStr("OK bulk"); Console.WriteLn
	END Bulk;

	PROCEDURE DropClients*;
	BEGIN
		clis := NIL; Kernel.Collect; Kernel.Collect; Kernel.Collect; Done("dropped")
	END DropClients;
END Crypto_devTlsMem.

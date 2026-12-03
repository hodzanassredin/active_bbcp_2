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

	PROCEDURE DropClients*;
	BEGIN
		clis := NIL; Kernel.Collect; Kernel.Collect; Kernel.Collect; Done("dropped")
	END DropClients;
END Crypto_devTlsMem.

MODULE Web_devWtServe;
(** Сервер WebTransport по HTTP/3 для внешних клиентов (aioquic: tools/wt-check.py; tools/test-web-wt.sh): UDP-порт WEB_PORT
	(по умолчанию 18444). Путь /wt/echo: сессия принимается, сервер сразу открывает односторонний поток с текстом и двусторонний
	поток с текстом; двусторонний поток клиента — эхо; односторонний поток клиента — эхо в новом односторонним потоке сервера;
	датаграммы — эхо; путь /wt/reset: сервер открывает двусторонний поток, пишет 2000 байт и сразу сбрасывает его с кодом 7
	(RESET_STREAM_AT с надёжным заголовком: клиент узнаёт сессию потока и сброс); другой путь — отказ. Сертификат и ключ тестовые (localhost). Linux и Windows. *)

	IMPORT S := SYSTEM, WebServer, Os, QS := WebQuicServer, CryptoTLS, T := WebTransport, X := WebH3Transport, Console;

	CONST
		slots = 8; cap = 70000;

	TYPE
		L = POINTER TO RECORD (T.Listener) END;
		Slot = RECORD
			st, out: T.Stream;
			buf: POINTER TO ARRAY OF BYTE;
			n, w: INTEGER;
			fin, finQ, used: BOOLEAN
		END;

	VAR
		srv: WebServer.Server;
		qs: QS.Server;
		cert, key: ARRAY 2048 OF SHORTCHAR;
		sl: ARRAY slots OF Slot;

	PROCEDURE Add (VAR d: ARRAY OF SHORTCHAR; IN line: ARRAY OF SHORTCHAR);
		VAR n, i: INTEGER;
	BEGIN
		n := 0; WHILE d[n] # 0X DO INC(n) END;
		i := 0; WHILE line[i] # 0X DO d[n + i] := line[i]; INC(i) END;
		d[n + i] := 0AX; d[n + i + 1] := 0X
	END Add;


	PROCEDURE Pems;
	BEGIN
		cert[0] := 0X; key[0] := 0X;
		Add(cert, "-----BEGIN CERTIFICATE-----");
		Add(cert, "MIIBlDCCATugAwIBAgIUT6WGCV1t/NfvmcnMP+mnIe8bNBwwCgYIKoZIzj0EAwIw");
		Add(cert, "FDESMBAGA1UEAwwJbG9jYWxob3N0MCAXDTI2MTIwMzAwMjU0N1oYDzIxMjYxMTA5");
		Add(cert, "MDAyNTQ3WjAUMRIwEAYDVQQDDAlsb2NhbGhvc3QwWTATBgcqhkjOPQIBBggqhkjO");
		Add(cert, "PQMBBwNCAATFUGflYSUek2R3aKM7lmkqQqsJhXh+9zjK+Ox5X0Xp1cPQ9UVexyT0");
		Add(cert, "2YNNtuJK0MSzqTJFKkgB1iHN0Q0mC78Xo2kwZzAdBgNVHQ4EFgQUMApNgJdfhhER");
		Add(cert, "H7Hgb0arGhqaJuQwHwYDVR0jBBgwFoAUMApNgJdfhhERH7Hgb0arGhqaJuQwDwYD");
		Add(cert, "VR0TAQH/BAUwAwEB/zAUBgNVHREEDTALgglsb2NhbGhvc3QwCgYIKoZIzj0EAwID");
		Add(cert, "RwAwRAIgKqwVG2XW7l7xU8mK1m7HkrrfmUcpxysmUysfqOO/pW0CIAPa+MwGYm4f");
		Add(cert, "K/tai9+UIqSJ4Ejx/g3adRTUNqwnK45N");
		Add(cert, "-----END CERTIFICATE-----");
		Add(key, "-----BEGIN PRIVATE KEY-----");
		Add(key, "MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQg+Lntls2sQ973CvS1");
		Add(key, "i0lkX8btLG8KTA6HpK5wS/X7GoqhRANCAATFUGflYSUek2R3aKM7lmkqQqsJhXh+");
		Add(key, "9zjK+Ox5X0Xp1cPQ9UVexyT02YNNtuJK0MSzqTJFKkgB1iHN0Q0mC78X");
		Add(key, "-----END PRIVATE KEY-----");
	END Pems;


	PROCEDURE Text (st: T.Stream; IN s: ARRAY OF SHORTCHAR; fin: BOOLEAN);
		VAR b: ARRAY 64 OF BYTE; n, k: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO b[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		k := st.Write(b, 0, n, fin)
	END Text;

	PROCEDURE (l: L) Accept (s: T.Session): BOOLEAN;
	BEGIN
		RETURN (s.path = "/wt/echo") OR (s.path = "/wt/reset")
	END Accept;

	PROCEDURE (l: L) Open (s: T.Session);
		VAR st: T.Stream; b: ARRAY 2000 OF BYTE; k: INTEGER;
	BEGIN
		IF s.path = "/wt/reset" THEN
			st := s.OpenStream(TRUE);
			IF st # NIL THEN
				FOR k := 0 TO LEN(b) - 1 DO b[k] := 120 END;
				k := st.Write(b, 0, LEN(b), FALSE); st.Reset(7)
			END;
			RETURN
		END;
		st := s.OpenStream(FALSE);
		IF st # NIL THEN Text(st, "hello from server (uni)", TRUE) END;
		st := s.OpenStream(TRUE);
		IF st # NIL THEN Text(st, "hello from server (bidi)", FALSE) END
	END Open;

	PROCEDURE Flush (VAR x: Slot);
		VAR k: INTEGER;
	BEGIN
		IF (x.out = NIL) OR x.finQ THEN RETURN END;
		k := x.out.Write(x.buf^, x.w, x.n - x.w, x.fin);
		IF k > 0 THEN INC(x.w, k) END;
		IF x.fin & (x.w = x.n) & (k >= 0) THEN x.finQ := TRUE END
	END Flush;

	PROCEDURE Find (st: T.Stream): INTEGER;
		VAR i: INTEGER;
	BEGIN
		IF st.user > 0 THEN RETURN st.user - 1 END;
		FOR i := 0 TO slots - 1 DO
			IF ~sl[i].used THEN
				sl[i].used := TRUE; sl[i].st := st; sl[i].out := NIL; sl[i].n := 0; sl[i].w := 0; sl[i].fin := FALSE; sl[i].finQ := FALSE;
				IF sl[i].buf = NIL THEN NEW(sl[i].buf, cap) END;
				st.user := i + 1; RETURN i
			END
		END;
		RETURN -1
	END Find;

	PROCEDURE (l: L) Incoming (s: T.Session; st: T.Stream);
		VAR i: INTEGER;
	BEGIN
		i := Find(st);
		IF i < 0 THEN st.StopSending(1) ELSIF st.bidi THEN sl[i].out := st ELSE sl[i].out := s.OpenStream(FALSE) END
	END Incoming;

	PROCEDURE (l: L) Readable (s: T.Session; st: T.Stream);
		VAR i, n: INTEGER; fin: BOOLEAN;
	BEGIN
		IF st.user <= 0 THEN RETURN END;
		i := st.user - 1;
		REPEAT
			st.Read(sl[i].buf^, sl[i].n, cap - sl[i].n, n, fin); INC(sl[i].n, n);
			IF fin THEN sl[i].fin := TRUE END
		UNTIL n = 0;
		Flush(sl[i])
	END Readable;

	PROCEDURE (l: L) Writable (s: T.Session; st: T.Stream);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO slots - 1 DO IF sl[i].used & (sl[i].out = st) THEN Flush(sl[i]) END END
	END Writable;

	PROCEDURE (l: L) Datagram (s: T.Session; IN b: ARRAY OF BYTE; beg, len: INTEGER);
		VAR ok: BOOLEAN;
	BEGIN
		ok := s.SendDatagram(b, beg, len)
	END Datagram;

	PROCEDURE (l: L) Closed (s: T.Session);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO slots - 1 DO sl[i].used := FALSE; sl[i].st := NIL; sl[i].out := NIL END;
		Console.WriteStr("Web_devWtServe: session closed code "); Console.WriteChar(CHR(48 + s.closeCode MOD 10)); Console.WriteLn
	END Closed;

	PROCEDURE Port (): INTEGER;
		VAR v: LONGINT;
	BEGIN
		v := Os.hook.EnvInt("WEB_PORT");
		IF (v <= 0) OR (v > 65535) THEN v := 18444 END;
		RETURN SHORT(v)
	END Port;

	PROCEDURE Serve*;
		(** Сервер на 127.0.0.1:WEB_PORT. *)
		VAR ctx: CryptoTLS.Context; ok: BOOLEAN; port: INTEGER; ep: T.Endpoint; lst: L; i: INTEGER;
	BEGIN
		Pems;
		FOR i := 0 TO slots - 1 DO sl[i].used := FALSE END;
		ctx := CryptoTLS.NewContext();
		ok := ctx.LoadCertificatePem(cert);
		IF ~ctx.LoadPrivateKeyPem(key) THEN ok := ctx.LoadEcPrivateKeyPem(key) END;
		ctx.SetAlpn("h3");
		srv := WebServer.NewServer();
		srv.SetLimits(1000, 8192, 16384, 1048576);
		NEW(lst); ep := T.NewEndpoint(lst); ep.maxPerConn := 4;
		port := Port();
		IF QS.StartExt(srv, ctx, QS.Ip(127, 0, 0, 1), port, 1200, X.NewExt(ep), qs) THEN
			Console.WriteStr("Web_devWtServe: ready"); Console.WriteLn
		ELSE
			Console.WriteStr("Web_devWtServe: нет сокета"); Console.WriteLn
		END
	END Serve;

	PROCEDURE Stop*;
	BEGIN
		IF qs # NIL THEN qs.Stop; qs := NIL END
	END Stop;

END Web_devWtServe.

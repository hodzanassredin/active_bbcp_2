MODULE Web_devBench;
(** Сервер для сравнения по методике TechEmpower: /plaintext и /json.
	Порт — WEB_PORT (по умолчанию 18080). Запуск: tools/web-bench/techempower.sh. *)

	IMPORT S := SYSTEM, WebServer, WebTls, CryptoTLS, JsonWrite, Libc := LinLibc, Console, Strings;

	TYPE
		Bytes = POINTER TO ARRAY OF BYTE;
		Plain = POINTER TO RECORD (WebServer.Handler) END;
		Json = POINTER TO RECORD (WebServer.Handler) END;

	VAR
		plain, json: ARRAY 64 OF BYTE;
		plainLen, jsonLen: INTEGER;
		srv: WebServer.Server;
		jw: JsonWrite.Writer;	(* один писатель на процесс: обработчики идут на одной нити *)
		message: ARRAY 32 OF SHORTCHAR;

	PROCEDURE Fill (IN s: ARRAY OF SHORTCHAR; VAR b: ARRAY OF BYTE; OUT n: INTEGER);
	BEGIN
		n := 0;
		WHILE s[n] # 0X DO b[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END
	END Fill;

	PROCEDURE (h: Plain) Serve (c: WebServer.Conn);
	BEGIN
		c.Reply(200, "text/plain", plain, plainLen)
	END Serve;

	PROCEDURE (h: Json) Serve (c: WebServer.Conn);
		(* TechEmpower: объект {"message":"Hello, World!"} сериализуется на каждый запрос *)
		VAR b: POINTER TO ARRAY OF SHORTCHAR; bb: Bytes; n: INTEGER;
	BEGIN
		JsonWrite.Reset(jw);
		jw.BeginObj; jw.KeyS("message"); jw.StringS(message); jw.EndObj;
		jw.GetData(b, n); bb := S.VAL(Bytes, b);
		c.Reply(200, "application/json", bb^, n)
	END Serve;

	PROCEDURE Env (IN n: ARRAY OF SHORTCHAR; OUT v: ARRAY OF CHAR);
		VAR nm: ARRAY 32 OF SHORTCHAR; e: Libc.PtrSTR; i: INTEGER;
	BEGIN
		nm := n$; v[0] := 0X;
		e := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(nm)));
		IF e # NIL THEN
			i := 0; WHILE (i < LEN(v) - 1) & (e[i] # 0X) DO v[i] := e[i]; INC(i) END; v[i] := 0X
		END
	END Env;

	PROCEDURE Serve*;
		VAR p: Plain; cert, key: ARRAY 256 OF CHAR; ctx: CryptoTLS.Context; ok: BOOLEAN; j: Json; port: Libc.PtrSTR; addr: ARRAY 32 OF CHAR; i, n: INTEGER; name: ARRAY 16 OF SHORTCHAR; early: ARRAY 16 OF CHAR;
	BEGIN
		Fill("Hello, World!", plain, plainLen);
		message := "Hello, World!";
		JsonWrite.New(jw); jw.compact := TRUE;
		srv := WebServer.NewServer();
		NEW(p); NEW(j);
		srv.Handle("/plaintext", WebServer.allMethods, TRUE, p);
		srv.Handle("/json", WebServer.allMethods, TRUE, j);
		srv.SetLimits(100000, 8192, 16384, 1048576);
		Env("WEB_TLS_CERT", cert); Env("WEB_TLS_KEY", key);
		IF cert[0] # 0X THEN	(* HTTPS: тот же набор путей поверх TLS *)
			ctx := CryptoTLS.NewContext();
			ok := ctx.LoadCertificateFile(cert);
			IF ~ctx.LoadPrivateKeyFile(key) THEN ok := ctx.LoadEcPrivateKeyFile(key) END;
			Env("WEB_TLS_TICKETS", early);	(* тикеты возобновления TLS 1.3; WEB_TLS_EARLY=N — ещё и ранние данные до N байт *)
			ctx.SetTickets(early[0] # 0X);
			Env("WEB_TLS_EARLY", early);
			n := 0; i := 0; WHILE (early[i] >= "0") & (early[i] <= "9") DO n := n * 10 + ORD(early[i]) - ORD("0"); INC(i) END;
			ctx.SetEarlyData(n);
			srv.SetWrap(WebTls.NewWrapper(ctx))
		END;
		name := "WEB_PORT";
		port := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(name)));
		addr := "18080";
		IF port # NIL THEN
			i := 0;
			WHILE (i < LEN(addr) - 1) & (port[i] # 0X) DO addr[i] := port[i]; INC(i) END;
			addr[i] := 0X
		END;
		IF srv.Listen(addr) THEN Console.WriteStr("Web_devBench: ready"); Console.WriteLn
		ELSE Console.WriteStr("Web_devBench: нет listener"); Console.WriteLn END
	END Serve;

END Web_devBench.

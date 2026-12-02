MODULE Web_devBench;
(** Сервер для сравнения по методике TechEmpower: /plaintext и /json.
	Порт — WEB_PORT (по умолчанию 18080). Запуск: tools/web-bench/techempower.sh. *)

	IMPORT S := SYSTEM, WebServer, JsonWrite, Libc := LinLibc, Console, Strings;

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

	PROCEDURE Serve*;
		VAR p: Plain; j: Json; port: Libc.PtrSTR; addr: ARRAY 32 OF CHAR; i: INTEGER; name: ARRAY 16 OF SHORTCHAR;
	BEGIN
		Fill("Hello, World!", plain, plainLen);
		message := "Hello, World!";
		JsonWrite.New(jw); jw.compact := TRUE;
		srv := WebServer.NewServer();
		NEW(p); NEW(j);
		srv.Handle("/plaintext", WebServer.allMethods, TRUE, p);
		srv.Handle("/json", WebServer.allMethods, TRUE, j);
		srv.SetLimits(100000, 8192, 16384, 1048576);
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

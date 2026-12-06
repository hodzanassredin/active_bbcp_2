MODULE Web_devH2Serve;
(** Сервер HTTPS с HTTP/2 для curl: порт WEB_PORT (по умолчанию 18443); tools/test-web-h2.sh. Только Linux. *)

	IMPORT S := SYSTEM, WebServer, Web_devH2Tls, Libc := LinLibc, Console;

	VAR srv: WebServer.Server;

	PROCEDURE Start (plain: BOOLEAN);
		VAR name: ARRAY 16 OF SHORTCHAR; p: Libc.PtrSTR; addr: ARRAY 32 OF CHAR; i: INTEGER;
	BEGIN
		IF plain THEN srv := Web_devH2Tls.NewPlain() ELSE srv := Web_devH2Tls.NewServer() END;
		name := "WEB_PORT";
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(name)));
		addr := "18443";
		IF p # NIL THEN
			i := 0; WHILE (i < LEN(addr) - 1) & (p[i] # 0X) DO addr[i] := p[i]; INC(i) END; addr[i] := 0X
		END;
		IF srv.Listen(addr) THEN Console.WriteStr("Web_devH2Serve: ready"); Console.WriteLn
		ELSE Console.WriteStr("Web_devH2Serve: нет listener"); Console.WriteLn END
	END Start;

	PROCEDURE Serve*;
	BEGIN
		Start(FALSE)
	END Serve;

	PROCEDURE ServeClear*;
		(** Сервер h2c без TLS (WEB_PORT). *)
	BEGIN
		Start(TRUE)
	END ServeClear;

END Web_devH2Serve.

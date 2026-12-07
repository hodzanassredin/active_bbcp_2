MODULE Web_devWsDeflateCli;
(** Клиент WebWsClient со сжатием permessage-deflate против внешнего эхо-сервера (python websockets): WS_URL (ws://...).
	Сообщения разной длины и вида, текст и двоичные; печатает «PASS …» / «FAIL …». Параметры согласования — переменные
	WS_NOCTX=1 (client_/server_no_context_takeover), WS_BITS=9..15 (client_/server_max_window_bits).
	Запуск: tools/test-web-ws-deflate.sh. *)

	IMPORT S := SYSTEM, Kernel, Services, Tasks, Poller, WebWsClient, Libc := LinLibc, Console, Strings;

	CONST sizeN = 14;

	VAR
		done: BOOLEAN;
		fails: INTEGER;
		url: ARRAY 128 OF SHORTCHAR;
		noctx: BOOLEAN; bits: INTEGER;
		buf: POINTER TO ARRAY OF BYTE;

	TYPE Job = POINTER TO RECORD (Tasks.Task) END;

	PROCEDURE EnvInt (IN name: ARRAY OF SHORTCHAR): INTEGER;
		VAR p: Libc.PtrSTR; n: ARRAY 16 OF SHORTCHAR; i, v: INTEGER;
	BEGIN
		n := name$;
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(n)));
		IF p = NIL THEN RETURN 0 END;
		v := 0; i := 0;
		WHILE (p[i] >= "0") & (p[i] <= "9") DO v := v * 10 + ORD(p[i]) - 48; INC(i) END;
		RETURN v
	END EnvInt;

	PROCEDURE Check (name: ARRAY OF CHAR; ok: BOOLEAN);
	BEGIN
		IF ok THEN Console.WriteStr("PASS ") ELSE Console.WriteStr("FAIL "); INC(fails) END;
		Console.WriteStr(name); Console.WriteLn
	END Check;

	PROCEDURE Size (i: INTEGER): INTEGER;
	BEGIN
		CASE i OF
		| 0: RETURN 0 | 1: RETURN 1 | 2: RETURN 63 | 3: RETURN 64 | 4: RETURN 125 | 5: RETURN 126 | 6: RETURN 1000
		| 7: RETURN 4096 | 8: RETURN 65535 | 9: RETURN 65536 | 10: RETURN 70000 | 11: RETURN 300000 | 12: RETURN 1000000
		ELSE RETURN 150000 END
	END Size;

	PROCEDURE (t: Job) Run;
		VAR c: WebWsClient.Conn; o: WebWsClient.Options; i, j, n, r: INTEGER; bad: BOOLEAN; seed: LONGINT;
	BEGIN
		WebWsClient.InitOptions(o);
		o.deflate := TRUE; o.minLen := 32;
		IF noctx THEN o.clientNoCtx := TRUE; o.serverNoCtx := TRUE END;
		IF bits # 0 THEN o.clientBits := bits; o.serverBits := bits END;
		r := WebWsClient.OpenOpt(url, 5000, NIL, o, c);
		Check("рукопожатие", r = WebWsClient.ok);
		IF r = WebWsClient.ok THEN
			Check("расширение согласовано", c.Compressed());
			c.maxMsg := 8000000;
			NEW(buf, 1000001);
			seed := 12345; bad := FALSE;
			FOR i := 0 TO sizeN - 1 DO
				n := Size(i);
				FOR j := 0 TO n - 1 DO
					IF i = 13 THEN seed := (seed * 1103515245 + 12345) MOD 2147483648; buf[j] := S.VAL(BYTE, seed DIV 65536 MOD 256)
					ELSIF i MOD 2 = 0 THEN buf[j] := S.VAL(BYTE, 97 + (j * j DIV 5) MOD 11)
					ELSE buf[j] := S.VAL(BYTE, 97 + (j DIV 3 + i) MOD 17) END
				END;
				r := c.SendBytes(buf^, 0, n, i MOD 3 # 0);
				IF r = WebWsClient.ok THEN r := c.Recv(20000) END;
				IF (r # WebWsClient.ok) OR (c.msgLen # n) THEN bad := TRUE
				ELSE FOR j := 0 TO n - 1 DO IF c.msg[j] # buf[j] THEN bad := TRUE END END END
			END;
			Check("эхо сообщений от 0 до 1 МБ совпало", ~bad);
			c.Close(1000)
		END;
		done := TRUE
	END Run;

	PROCEDURE Run*;
		VAR j: Job; p: Libc.PtrSTR; n: ARRAY 8 OF SHORTCHAR; i: INTEGER; t0: LONGINT;
	BEGIN
		n := "WS_URL";
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(n)));
		i := 0; WHILE (p # NIL) & (p[i] # 0X) & (i < LEN(url) - 1) DO url[i] := p[i]; INC(i) END; url[i] := 0X;
		noctx := EnvInt("WS_NOCTX") = 1; bits := EnvInt("WS_BITS");
		NEW(j); done := FALSE; fails := 0; Tasks.Start(j);
		t0 := Kernel.Time();
		WHILE ~done & (Kernel.Time() - t0 < 120000) DO Services.actionHook.Step; IF Poller.Wait(1) THEN END END;
		Check("завершён", done);
		IF fails = 0 THEN Console.WriteStr("tests: failed 0") ELSE Console.WriteStr("tests: failed") END;
		Console.WriteLn
	END Run;

END Web_devWsDeflateCli.

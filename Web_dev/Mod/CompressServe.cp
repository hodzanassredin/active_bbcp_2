MODULE Web_devCompressServe;
(** Внешняя проверка сжатия (ADR 0128) для tools/test-web-compress.sh. Serve — сервер HTTP/1.1 и h2c на порту WEB_PORT со
	сжатием ответов (/text 60 КБ разметки, /json, /small, /bin, /rand); Fetch — клиент WebClient и WebH2Client: берёт
	адрес из FETCH_URL (http://хост:порт/путь), печатает «len=… crc=…» тела после распаковки (CRC-32 сверяется с python).
	Таблица HPACK (ADR 0179, tools/test-web-hpack.sh): WEB_HTAB — SETTINGS_HEADER_TABLE_SIZE сервера; FetchH2N — FETCH_N одинаковых
	запросов одним соединением WebH2Client, печать «h2n ok=… bytes=…» (сумма блоков заголовков); FETCH_MUT=1 — порча
	WebH2Client.mutNoPeerLimit. Только Linux. *)

	IMPORT S := SYSTEM, Strings, Kernel, Services, Tasks, Poller, Os, WebServer, WebH2, WebDeflate, WebClient, WebH2Client, Libc := LinLibc,
		Console;

	CONST textN = 60000;

	TYPE
		H = POINTER TO RECORD (WebServer.Handler) END;
		Job = POINTER TO RECORD (Tasks.Task) h2: BOOLEAN; n: INTEGER END;

	VAR
		srv: WebServer.Server;
		text, rnd: POINTER TO ARRAY OF BYTE;
		files: ARRAY 8 OF POINTER TO ARRAY OF BYTE; flen: ARRAY 8 OF INTEGER;
		seed: LONGINT;
		done: BOOLEAN;

	PROCEDURE Rnd (): INTEGER;
	BEGIN
		seed := (seed * 1103515245 + 12345) MOD 2147483648;
		RETURN SHORT(seed DIV 256)
	END Rnd;

	PROCEDURE Env (IN name: ARRAY OF SHORTCHAR; VAR s: ARRAY OF CHAR);
		VAR p: Libc.PtrSTR; i: INTEGER;
	BEGIN
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(name)));
		s[0] := 0X;
		IF p # NIL THEN i := 0; WHILE (i < LEN(s) - 1) & (p[i] # 0X) DO s[i] := p[i]; INC(i) END; s[i] := 0X END
	END Env;

	PROCEDURE (h: H) Serve (c: WebServer.Conn);
	BEGIN
		IF c.PathIs("/text") THEN c.ReplyAt(200, "text/html; charset=utf-8", text^, 0, textN)
		ELSIF c.PathIs("/json") THEN c.ReplyAt(200, "application/json", text^, 0, 8000)
		ELSIF c.PathIs("/small") THEN c.ReplyStr(200, "text/plain", "tiny")
		ELSIF c.PathIs("/bin") THEN c.ReplyAt(200, "application/octet-stream", text^, 0, textN)
		ELSIF c.PathIs("/rand") THEN c.ReplyAt(200, "text/plain", rnd^, 0, 20000)
		ELSIF (c.w.req.uriLen = 3) & c.PathIs("/f0") THEN c.ReplyAt(200, "text/plain", files[0]^, 0, flen[0])
		ELSIF (c.w.req.uriLen = 3) & c.PathIs("/f1") THEN c.ReplyAt(200, "text/plain", files[1]^, 0, flen[1])
		ELSIF (c.w.req.uriLen = 3) & c.PathIs("/f2") THEN c.ReplyAt(200, "text/plain", files[2]^, 0, flen[2])
		ELSIF (c.w.req.uriLen = 3) & c.PathIs("/f3") THEN c.ReplyAt(200, "text/plain", files[3]^, 0, flen[3])
		ELSE c.ReplyStr(404, "text/plain", "none") END
	END Serve;

	PROCEDURE LoadFiles;
		(* PACK_FILES: пути через «:» (до четырёх) — отдаются как /f0../f3 для сравнения размера с gzip *)
		VAR list: ARRAY 1024 OF CHAR; p: ARRAY 300 OF SHORTCHAR; i, k, n, fd, got: INTEGER; buf: POINTER TO ARRAY OF BYTE;
	BEGIN
		Env("PACK_FILES", list);
		i := 0; k := 0;
		WHILE (list[i] # 0X) & (k < 4) DO
			n := 0;
			WHILE (list[i] # 0X) & (list[i] # ":") DO p[n] := SHORT(list[i]); INC(n); INC(i) END;
			p[n] := 0X; IF list[i] = ":" THEN INC(i) END;
			fd := Os.hook.Open(p);
			IF fd >= 0 THEN
				NEW(buf, 4 * 1024 * 1024); n := 0;
				REPEAT got := Os.hook.Read(fd, S.ADR(buf[n]), LEN(buf^) - n); IF got > 0 THEN INC(n, got) END UNTIL got <= 0;
				Os.hook.FClose(fd);
				files[k] := buf; flen[k] := n
			ELSE NEW(files[k], 1); flen[k] := 0 END;
			INC(k)
		END;
		WHILE k < 4 DO NEW(files[k], 1); flen[k] := 0; INC(k) END
	END LoadFiles;

	PROCEDURE Fill;
		VAR i, w, j: INTEGER; words: ARRAY 8 OF ARRAY 40 OF CHAR;
	BEGIN
		NEW(text, textN + 10); NEW(rnd, 20000);
		words[0] := '<li class="item">alpha</li> '; words[1] := "<p>beta gamma</p> "; words[2] := "delta epsilon ";
		words[3] := "<td>cell 17</td> "; words[4] := "zeta, eta; theta. "; words[5] := '{"id": 17, "name": "x"}, ';
		words[6] := "iota kappa lambda "; words[7] := "<div>mu nu xi</div> ";
		seed := 11; i := 0;
		WHILE i < textN DO
			w := Rnd() MOD 8; j := 0;
			WHILE (words[w][j] # 0X) & (i < textN) DO text[i] := S.VAL(BYTE, ORD(words[w][j])); INC(i); INC(j) END
		END;
		FOR i := 0 TO 19999 DO rnd[i] := S.VAL(BYTE, Rnd()) END
	END Fill;

	PROCEDURE Serve*;
		VAR h: H; addr: ARRAY 32 OF CHAR; n, res: INTEGER;
	BEGIN
		Fill; LoadFiles;
		srv := WebServer.NewServer(); NEW(h);
		srv.Handle("/", WebServer.allMethods, FALSE, h);
		srv.SetCompression(256, 6);
		WebH2.Install(srv);
		WebH2.EnableH2c(srv, TRUE, TRUE);
		Env("WEB_HTAB", addr); IF addr # "" THEN Strings.StringToInt(addr, n, res); WebH2.SetHeaderTable(n) END;
		Env("WEB_PORT", addr); IF addr = "" THEN addr := "18080" END;
		IF srv.Listen(addr) THEN Console.WriteStr("Web_devCompressServe: ready"); Console.WriteLn
		ELSE Console.WriteStr("Web_devCompressServe: нет listener"); Console.WriteLn END
	END Serve;

	PROCEDURE Int (x: INTEGER);
		VAR t: ARRAY 16 OF CHAR;
	BEGIN
		Strings.IntToString(x, t); Console.WriteStr(t)
	END Int;

	PROCEDURE Report (IN what: ARRAY OF CHAR; err, status, n: INTEGER; decoded: BOOLEAN; IN b: ARRAY OF BYTE);
		VAR crc: INTEGER;
	BEGIN
		crc := WebDeflate.Crc32(0, b, 0, n);
		Console.WriteStr(what); Console.WriteStr(" err="); Int(err); Console.WriteStr(" status="); Int(status);
		Console.WriteStr(" len="); Int(n); Console.WriteStr(" crc="); Int(crc);
		IF decoded THEN Console.WriteStr(" decoded=1") ELSE Console.WriteStr(" decoded=0") END;
		Console.WriteLn
	END Report;

	PROCEDURE (t: Job) Run;
		VAR url: ARRAY 256 OF CHAR; u: ARRAY 256 OF SHORTCHAR; cl: WebClient.Client; r: WebClient.Response;
			c: WebH2Client.Conn; r2: WebH2Client.Response; e, i, k: INTEGER; path: ARRAY 128 OF SHORTCHAR; none: ARRAY 1 OF BYTE;
			base: ARRAY 128 OF SHORTCHAR; sum: INTEGER;
	BEGIN
		Env("FETCH_URL", url); u := SHORT(url$);
		IF ~t.h2 THEN
			cl := WebClient.New();
			r := cl.Get(u);
			Report("h1", r.err, r.status, r.bodyLen, r.decoded, r.body^)
		ELSE
			(* http://host:port/path -> база и путь *)
			i := 7; WHILE (u[i] # 0X) & (u[i] # "/") DO INC(i) END;
			FOR k := 0 TO i - 1 DO base[k] := u[k] END; base[i] := 0X;
			k := 0; WHILE u[i + k] # 0X DO path[k] := u[i + k]; INC(k) END; path[k] := 0X;
			e := WebH2Client.Open(base, 3000, NIL, c);
			IF e # WebH2Client.ok THEN Console.WriteStr("h2 open err="); Int(e); Console.WriteLn
			ELSIF t.n > 0 THEN
				k := 0; sum := 0; e := 0;
				FOR i := 1 TO t.n DO
					r2 := c.Do("GET", path, "", none, 0);
					IF (r2.err = WebH2Client.ok) & (r2.status = 200) THEN INC(k); INC(sum, c.headBlock) ELSIF e = 0 THEN e := r2.err END
				END;
				Console.WriteStr("h2n ok="); Int(k); Console.WriteStr(" bytes="); Int(sum); Console.WriteStr(" err="); Int(e);
				Console.WriteStr(" table="); Int(c.EncodedFields()); Console.WriteLn;
				c.Close
			ELSE
				r2 := c.Do("GET", path, "", none, 0);
				Report("h2", r2.err, r2.status, r2.bodyLen, r2.decoded, r2.body^)
			END
		END;
		done := TRUE
	END Run;

	PROCEDURE Pump (ms: LONGINT);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT Services.actionHook.Step; IF Poller.Wait(1) THEN END UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE Run (h2: BOOLEAN; n: INTEGER);
		VAR j: Job; t0: LONGINT;
	BEGIN
		NEW(j); j.h2 := h2; j.n := n; done := FALSE; Tasks.Start(j);
		t0 := Kernel.Time();
		WHILE ~done & (Kernel.Time() - t0 < 10000) DO Pump(2) END;
		IF ~done THEN Console.WriteStr("timeout"); Console.WriteLn END
	END Run;

	PROCEDURE Fetch*;
		(** WebClient (HTTP/1.1). *)
	BEGIN Run(FALSE, 0)
	END Fetch;

	PROCEDURE FetchH2*;
		(** WebH2Client (h2c по приглашению). *)
	BEGIN Run(TRUE, 0)
	END FetchH2;

	PROCEDURE FetchH2N*;
		(** WebH2Client: FETCH_N (по умолчанию 100) одинаковых запросов FETCH_URL одним соединением; FETCH_MUT=1 — порча. *)
		VAR s: ARRAY 16 OF CHAR; n, res: INTEGER;
	BEGIN
		Env("FETCH_N", s); n := 100; IF s # "" THEN Strings.StringToInt(s, n, res) END;
		Env("FETCH_MUT", s); IF s = "1" THEN WebH2Client.mutations := {WebH2Client.mutNoPeerLimit} END;
		Run(TRUE, n)
	END FetchH2N;

END Web_devCompressServe.

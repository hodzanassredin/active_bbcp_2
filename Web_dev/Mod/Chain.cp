MODULE Web_devChain;
(** Тесты WebChain: таблица маршрутов, параметры, группы и их цепочки, skip в пределах группы, развилка,
	обратная печать, 404/405/HEAD, выделения. Порчи WebChain.mutations проверяются здесь же: сценарий при
	порче обязан стать красным (Red). Клиент — сырой поток, ведомый тем же главным циклом, что и сервер. *)

	IMPORT S := SYSTEM, Kernel, Console, Strings, CommStreams, CommTCP, Poller, WebHttp, WebServer, WebReply, WebChain,
		UnitAssert;

	CONST
		rxCap = 65536;
		crlf = 0DX + 0AX;
		get = {WebHttp.mGet}; post = {WebHttp.mPost};

	TYPE
		Say = POINTER TO RECORD (WebChain.Step) status: INTEGER; s: ARRAY 40 OF SHORTCHAR END;
		UserH = POINTER TO RECORD (WebChain.Step) END;
		NameH = POINTER TO RECORD (WebChain.Step) END;
		FileH = POINTER TO RECORD (WebChain.Step) END;
		GoH = POINTER TO RECORD (WebChain.Step) END;
		Mark = POINTER TO RECORD (WebChain.Step) c: SHORTCHAR END;
		Odd = POINTER TO RECORD (WebChain.Step) END;		(* skip, если первый параметр нечётный *)
		Trace = POINTER TO RECORD (WebChain.Step) END;
		Fast = POINTER TO RECORD (WebChain.Cond) END;
		Missing = POINTER TO RECORD (WebChain.Step) END;

	VAR
		srv: WebServer.Server;
		tab: WebChain.Table;
		cli: ARRAY 2 OF CommStreams.Stream;
		rx: ARRAY rxCap OF BYTE;
		rxLen: INTEGER;
		trace: ARRAY 64 OF SHORTCHAR;
		tn: INTEGER;
		rUser, rFile, rGo: INTEGER;

	PROCEDURE Log (IN s: ARRAY OF SHORTCHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (s[i] # 0X) & (tn < LEN(trace) - 1) DO trace[tn] := s[i]; INC(tn); INC(i) END;
		trace[tn] := 0X
	END Log;

	(* --- звенья ------------------------------------------------------------------------------------- *)

	PROCEDURE (s: Say) Run* (VAR c: WebChain.Ctx): INTEGER;
	BEGIN
		c.rep.Text(s.status, s.s); RETURN WebChain.done
	END Run;

	PROCEDURE (s: UserH) Run* (VAR c: WebChain.Ctx): INTEGER;
		VAR j: WebReply.Json; v: LONGINT;
	BEGIN
		IF ~c.Int(0, v) THEN c.rep.Text(500, "bad int"); RETURN WebChain.done END;
		c.rep.StartJson(200, j);
		j.BeginObj; j.Key("id"); j.Int(v); j.EndObj;
		RETURN WebChain.done
	END Run;

	PROCEDURE (s: NameH) Run* (VAR c: WebChain.Ctx): INTEGER;
		VAR h: WebReply.Html;
	BEGIN
		c.rep.StartHtml(200, h);
		h.Open("b"); h.TextBytes(c.conn.w.in^, c.par.beg[0], c.par.len[0]); h.Close;
		RETURN WebChain.done
	END Run;

	PROCEDURE (s: FileH) Run* (VAR c: WebChain.Ctx): INTEGER;
		VAR a: ARRAY 64 OF SHORTCHAR; v: LONGINT; ok: BOOLEAN;
	BEGIN
		ok := c.Str(0, a); ok := c.Int(1, v);
		c.rep.Text(200, a);
		c.rep.body.PutByte(ORD("|")); c.rep.body.PutInt(v);
		RETURN WebChain.done
	END Run;

	PROCEDURE (s: GoH) Run* (VAR c: WebChain.Ctx): INTEGER;
		VAR a: WebChain.Args; v: LONGINT; url: ARRAY 64 OF SHORTCHAR; res: INTEGER; ok: BOOLEAN;
	BEGIN
		ok := c.Int(0, v);
		a.Reset; a.Int(v);
		c.Print(rUser, a, url, res);
		c.rep.Redirect(302, url);
		RETURN WebChain.done
	END Run;

	PROCEDURE (s: Mark) Run* (VAR c: WebChain.Ctx): INTEGER;
		VAR t: ARRAY 3 OF SHORTCHAR;
	BEGIN
		t[0] := s.c; t[1] := ">"; t[2] := 0X; Log(t); RETURN WebChain.next
	END Run;

	PROCEDURE (s: Mark) After* (VAR c: WebChain.Ctx);
		VAR t: ARRAY 3 OF SHORTCHAR;
	BEGIN
		t[0] := "<"; t[1] := s.c; t[2] := 0X; Log(t)
	END After;

	PROCEDURE (s: Odd) Run* (VAR c: WebChain.Ctx): INTEGER;
		VAR v: LONGINT;
	BEGIN
		IF c.Int(0, v) & ODD(v) THEN RETURN WebChain.skip END;
		RETURN WebChain.next
	END Run;

	PROCEDURE (s: Trace) Run* (VAR c: WebChain.Ctx): INTEGER;
	BEGIN
		Log("h"); c.rep.Text(200, "traced"); RETURN WebChain.done
	END Run;

	PROCEDURE (k: Fast) Test* (IN c: WebChain.Ctx): BOOLEAN;
	BEGIN RETURN c.HeaderIs("X-Mode", "fast")
	END Test;

	PROCEDURE (s: Missing) Run* (VAR c: WebChain.Ctx): INTEGER;
	BEGIN
		c.rep.Text(404, "custom missing"); RETURN WebChain.done
	END Run;

	PROCEDURE NewSay (status: INTEGER; IN s: ARRAY OF SHORTCHAR): Say;
		VAR k: Say;
	BEGIN
		NEW(k); k.status := status; k.s := s$;
		RETURN k
	END NewSay;

	PROCEDURE NewName (): NameH;
		VAR k: NameH;
	BEGIN NEW(k); RETURN k
	END NewName;

	PROCEDURE NewFile (): FileH;
		VAR k: FileH;
	BEGIN NEW(k); RETURN k
	END NewFile;

	PROCEDURE NewGo (): GoH;
		VAR k: GoH;
	BEGIN NEW(k); RETURN k
	END NewGo;

	PROCEDURE NewTrace (): Trace;
		VAR k: Trace;
	BEGIN NEW(k); RETURN k
	END NewTrace;

	PROCEDURE NewOdd (): Odd;
		VAR k: Odd;
	BEGIN NEW(k); RETURN k
	END NewOdd;

	PROCEDURE NewMark (c: SHORTCHAR): Mark;
		VAR k: Mark;
	BEGIN
		NEW(k); k.c := c;
		RETURN k
	END NewMark;

	(* --- таблица ------------------------------------------------------------------------------------- *)

	PROCEDURE Ck (res: INTEGER; IN what: ARRAY OF CHAR);
	BEGIN UnitAssert.EqualInt(WebChain.ok, res, what)
	END Ck;

	PROCEDURE Build;
		VAR none, p1, p2, yes, no: WebChain.Chain; g, r, res: INTEGER; u: UserH; fa: Fast;
			br: WebChain.Step;
	BEGIN
		tab := WebChain.NewTable();
		none.Init;
		tab.Add(WebChain.root, get, "/", "home", none, NewSay(200, "home"), r, res); Ck(res, "/");
		NEW(u);
		tab.Add(WebChain.root, get, "/users/{id:i}", "user", none, u, rUser, res); Ck(res, "user");
		tab.Add(WebChain.root, get, "/users/me", "", none, NewSay(200, "me"), r, res); Ck(res, "me");
		tab.Add(WebChain.root, get, "/users/{name}", "uname", none, NewName(), r, res);
		tab.Add(WebChain.root, post, "/users/{id:i}", "", none, NewSay(201, "posted"), r, res); Ck(res, "post");
		tab.Add(WebChain.root, get, "/files/{a}/{b:i}", "file", none, NewFile(), rFile, res); Ck(res, "file");
		tab.Add(WebChain.root, get, "/go/{id:i}", "go", none, NewGo(), rGo, res); Ck(res, "go");
		(* группа с общей цепочкой *)
		p1.Init; p1.Add(NewMark("g"), res); Ck(res, "mark g");
		tab.Group("/api", p1, g, res); Ck(res, "group api");
		p2.Init; p2.Add(NewMark("r"), res);
		tab.Add(g, get, "/x", "", p2, NewTrace(), r, res); Ck(res, "/api/x");
		tab.Add(g, get, "/y", "", none, NewSay(200, "y"), r, res); Ck(res, "/api/y");
		(* skip в группе *)
		p1.Init; p2.Init; p2.Add(NewOdd(), res);
		tab.Group("/s1", p1, g, res); Ck(res, "group s1");
		tab.Add(g, get, "/a/{id:i}", "", p2, NewSay(200, "A"), r, res); Ck(res, "s1 A");
		tab.Add(g, get, "/a/{s}", "", none, NewSay(200, "B"), r, res); Ck(res, "s1 B");
		tab.Group("/s2", p1, g, res); Ck(res, "group s2");
		tab.Add(g, get, "/a/{id:i}", "", p2, NewSay(200, "A2"), r, res); Ck(res, "s2 A");
		tab.Add(WebChain.root, get, "/s2/a/{s}", "", none, NewSay(200, "C"), r, res); Ck(res, "s2 C в корне");
		(* развилка *)
		NEW(fa); yes.Init; yes.Add(NewSay(200, "fast"), res); no.Init; no.Add(NewSay(200, "slow"), res);
		br := WebChain.NewBranch(fa, yes, no);
		tab.Add(WebChain.root, get, "/br", "", none, br, r, res); Ck(res, "/br");
		WebChain.Mount(srv, "/", tab)
	END Build;

	(* --- клиент --------------------------------------------------------------------------------------- *)

	PROCEDURE Pump (ms: INTEGER);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT
			IF Poller.Wait(1) THEN END;
			srv.Expire
		UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE Start;
		(* сервер и таблица заново (таблица строится при текущих порчах) *)
	BEGIN
		srv := WebServer.NewServer();
		Build;
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		rxLen := 0; tn := 0; trace[0] := 0X
	END Start;

	PROCEDURE Stop;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO LEN(cli) - 1 DO IF cli[i] # NIL THEN cli[i].Close; cli[i] := NIL END END;
		IF srv # NIL THEN srv.CloseAll; Pump(20); srv := NIL END;
		tab := NIL
	END Stop;

	PROCEDURE Setup*;
	BEGIN
		WebChain.mutations := {}; Start
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		WebChain.mutations := {}; Stop
	END Teardown;

	PROCEDURE Connect (i: INTEGER): BOOLEAN;
		VAR res, p: INTEGER; adr: ARRAY 32 OF CHAR; t: ARRAY 12 OF CHAR;
	BEGIN
		p := srv.Port();
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := "127.0.0.1:"; adr := adr + t;
		CommTCP.NewStream("", adr, cli[i], res);
		Pump(5);
		RETURN (res = CommStreams.done) & (cli[i] # NIL)
	END Connect;

	PROCEDURE Send (i: INTEGER; IN s: ARRAY OF SHORTCHAR);
		VAR b: ARRAY 1024 OF BYTE; n, w, k: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO b[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		k := 0;
		WHILE k < n DO
			cli[i].WriteBytes(b, k, n - k, w); INC(k, w);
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

	PROCEDURE Do (IN method, path, hdr: ARRAY OF SHORTCHAR; bodyLen: INTEGER): BOOLEAN;
		(* запрос; ждём заголовок и bodyLen байт тела (у HEAD — 0) *)
		VAR t0: LONGINT; n, k: INTEGER;
	BEGIN
		rxLen := 0;
		Send(0, method + " " + path + " HTTP/1.1" + crlf + "Host: t" + crlf + hdr + crlf);
		t0 := Kernel.Time();
		LOOP
			Pump(1);
			cli[0].ReadBytes(rx, rxLen, rxCap - rxLen, n);
			IF n > 0 THEN INC(rxLen, n) END;
			k := 0;
			WHILE (k < rxLen - 3) & ~((rx[k] = 13) & (rx[k + 1] = 10) & (rx[k + 2] = 13) & (rx[k + 3] = 10)) DO INC(k) END;
			IF (k < rxLen - 3) & (rxLen - (k + 4) >= bodyLen) THEN RETURN TRUE END;
			IF Kernel.Time() - t0 > 3000 THEN RETURN FALSE END
		END
	END Do;

	PROCEDURE Get (IN path: ARRAY OF SHORTCHAR; bodyLen: INTEGER): BOOLEAN;
	BEGIN RETURN Do("GET", path, "", bodyLen)
	END Get;

	PROCEDURE Status (n: INTEGER): BOOLEAN;
		VAR s: ARRAY 24 OF SHORTCHAR;
	BEGIN
		s := "HTTP/1.1 000";
		s[9] := SHORT(CHR(48 + n DIV 100)); s[10] := SHORT(CHR(48 + n DIV 10 MOD 10)); s[11] := SHORT(CHR(48 + n MOD 10));
		RETURN Count(s) = 1
	END Status;

	PROCEDURE Connected (): BOOLEAN;
	BEGIN
		IF cli[0] = NIL THEN RETURN Connect(0) END;
		RETURN TRUE
	END Connected;

	(* --- сценарии (их же гоняют порчи) ---------------------------------------------------------- *)

	PROCEDURE RoutesScenario;
	BEGIN
		UnitAssert.True(Connected(), "клиент");
		UnitAssert.True(Get("/", 4), "/"); UnitAssert.True(Status(200) & (Count("home") = 1), "корень");
		UnitAssert.True(Get("/users/42", 9), "/users/42");
		UnitAssert.EqualInt(1, Count('{"id":42}'), "параметр-целое");
		UnitAssert.EqualInt(1, Count("Content-Type: application/json"), "тип");
		UnitAssert.True(Get("/users/me", 2), "/users/me"); UnitAssert.EqualInt(1, Count(crlf + crlf + "me"), "литерал раньше параметра");
		UnitAssert.True(Get("/users/bob", 10), "/users/bob");
		UnitAssert.EqualInt(1, Count("<b>bob</b>"), "строковый параметр после целого");
		UnitAssert.True(Get("/users/-7", 9), "/users/-7"); UnitAssert.EqualInt(1, Count('{"id":-7}'), "отрицательное");
		UnitAssert.True(Get("/users/4x", 9), "/users/4x");
		UnitAssert.EqualInt(1, Count("<b>4x</b>"), "не цифры — не целое, но строка")
	END RoutesScenario;

	PROCEDURE LiteralScenario;
	BEGIN
		UnitAssert.True(Connected(), "клиент");
		UnitAssert.True(Get("/usersX/1", 9), "/usersX/1");
		UnitAssert.True(Status(404), "литерал целиком, не по префиксу");
		UnitAssert.True(Get("/api/xyz", 9), "/api/xyz");
		UnitAssert.True(Status(404), "/api/x не берёт /api/xyz")
	END LiteralScenario;

	PROCEDURE MethodScenario;
	BEGIN
		UnitAssert.True(Connected(), "клиент");
		UnitAssert.True(Do("POST", "/users/5", "Content-Length: 0" + crlf, 6), "POST");
		UnitAssert.True(Status(201) & (Count("posted") = 1), "POST — свой маршрут");
		UnitAssert.True(Do("DELETE", "/users/5", "", 18), "DELETE");
		UnitAssert.True(Status(405), "путь есть, метода нет — 405");
		UnitAssert.EqualInt(1, Count("Allow: "), "Allow");
		UnitAssert.True(Do("POST", "/", "Content-Length: 0" + crlf, 18), "POST /");
		UnitAssert.True(Status(405), "POST / — 405")
	END MethodScenario;

	PROCEDURE HeadScenario;
	BEGIN
		UnitAssert.True(Connected(), "клиент");
		UnitAssert.True(Do("HEAD", "/users/9", "", 0), "HEAD");
		UnitAssert.True(Status(200), "HEAD идёт в GET");
		UnitAssert.EqualInt(0, Count('{"id"'), "тела нет")
	END HeadScenario;

	PROCEDURE GroupScenario;
	BEGIN
		UnitAssert.True(Connected(), "клиент");
		tn := 0; trace[0] := 0X;
		UnitAssert.True(Get("/api/x", 6), "/api/x");
		UnitAssert.True(Status(200) & (Count("traced") = 1), "маршрут группы");
		UnitAssert.True(trace = "g>r>h<r<g", "порядок: группа, маршрут, обработчик; After обратно");
		tn := 0; trace[0] := 0X;
		UnitAssert.True(Get("/api/y", 1), "/api/y");
		UnitAssert.True(trace = "g><g", "звено группы у каждого маршрута группы")
	END GroupScenario;

	PROCEDURE SkipScenario;
	BEGIN
		UnitAssert.True(Connected(), "клиент");
		UnitAssert.True(Get("/s1/a/2", 1), "/s1/a/2"); UnitAssert.EqualInt(1, Count(crlf + crlf + "A"), "чётное: первый маршрут");
		UnitAssert.True(Get("/s1/a/3", 1), "/s1/a/3");
		UnitAssert.True(Status(200) & (Count(crlf + crlf + "B") = 1), "нечётное: skip — следующий маршрут группы");
		UnitAssert.True(Get("/s2/a/3", 9), "/s2/a/3");
		UnitAssert.True(Status(404), "skip не уходит в другую группу")
	END SkipScenario;

	PROCEDURE BranchScenario;
	BEGIN
		UnitAssert.True(Connected(), "клиент");
		UnitAssert.True(Do("GET", "/br", "X-Mode: fast" + crlf, 4), "fast");
		UnitAssert.EqualInt(1, Count(crlf + crlf + "fast"), "yes-цепочка");
		UnitAssert.True(Do("GET", "/br", "", 4), "slow");
		UnitAssert.EqualInt(1, Count(crlf + crlf + "slow"), "no-цепочка")
	END BranchScenario;

	PROCEDURE PrintScenario;
		VAR a: WebChain.Args; url: ARRAY 128 OF SHORTCHAR; res: INTEGER; raw, ex: ARRAY 32 OF SHORTCHAR;
	BEGIN
		UnitAssert.True(Connected(), "клиент");
		raw := "x y/"; raw[4] := SHORT(CHR(195)); raw[5] := SHORT(CHR(169)); raw[6] := 0X;
		ex := raw + "|7";
		a.Reset; a.Int(42);
		tab.Print(rUser, a, url, res); Ck(res, "print user");
		UnitAssert.True(url = "/users/42", "печать: /users/42");
		a.Reset; a.Str(raw); a.Int(7);
		tab.Print(rFile, a, url, res); Ck(res, "print file");
		UnitAssert.True(url = "/files/x%20y%2F%C3%A9/7", "строка кодируется %XX");
		(* обратно: тот, кого напечатали, разбирается в те же параметры *)
		UnitAssert.True(Get(url, 8), "запрос по напечатанному");
		UnitAssert.EqualInt(1, Count(ex), "круг: параметры те же")
	END PrintScenario;

	PROCEDURE RedirScenario;
	BEGIN
		UnitAssert.True(Connected(), "клиент");
		UnitAssert.True(Get("/go/17", 0), "/go/17");
		UnitAssert.True(Status(302), "302");
		UnitAssert.EqualInt(1, Count("Location: /users/17"), "редирект по обратной печати")
	END RedirScenario;

	PROCEDURE Red (m: INTEGER; sc: PROCEDURE): BOOLEAN;
		(* сценарий при порче m обязан дать провал; сам провал не засчитывается *)
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		Stop; WebChain.mutations := {m}; Start;
		sc;
		WebChain.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END Red;

	(* --- тесты ------------------------------------------------------------------------------------- *)

	PROCEDURE TestRoutes*;
	BEGIN RoutesScenario
	END TestRoutes;

	PROCEDURE TestLiteralExact*;
	BEGIN LiteralScenario
	END TestLiteralExact;

	PROCEDURE TestMethods*;
	BEGIN MethodScenario
	END TestMethods;

	PROCEDURE TestHead*;
	BEGIN HeadScenario
	END TestHead;

	PROCEDURE TestGroupPipeline*;
	BEGIN GroupScenario
	END TestGroupPipeline;

	PROCEDURE TestSkipInGroup*;
	BEGIN SkipScenario
	END TestSkipInGroup;

	PROCEDURE TestBranch*;
	BEGIN BranchScenario
	END TestBranch;

	PROCEDURE TestPrintAndParse*;
	BEGIN PrintScenario
	END TestPrintAndParse;

	PROCEDURE TestRedirectByPrint*;
	BEGIN RedirScenario
	END TestRedirectByPrint;

	PROCEDURE TestNotFound*;
		VAR m: Missing;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		UnitAssert.True(Get("/nothing", 9), "/nothing"); UnitAssert.True(Status(404), "404");
		UnitAssert.True(Get("/users/", 9), "/users/"); UnitAssert.True(Status(404), "пустой сегмент");
		UnitAssert.True(Get("/users/5/", 9), "/users/5/"); UnitAssert.True(Status(404), "лишний слэш");
		UnitAssert.True(Get("/users//5", 9), "/users//5"); UnitAssert.True(Status(404), "двойной слэш");
		NEW(m); tab.SetNotFound(m);
		UnitAssert.True(Get("/nothing", 14), "своя страница");
		UnitAssert.EqualInt(1, Count("custom missing"), "звено notFound");
		UnitAssert.EqualInt(5, tab.missed, "счётчик промахов")
	END TestNotFound;

	PROCEDURE TestQueryIgnoredInPath*;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		UnitAssert.True(Get("/users/5?x=1&y=2", 8), "запрос с query");
		UnitAssert.EqualInt(1, Count('{"id":5}'), "query не входит в путь")
	END TestQueryIgnoredInPath;

	PROCEDURE TestBuildErrors*;
		VAR t: WebChain.Table; none: WebChain.Chain; r, res, g, i: INTEGER; s: Say;
	BEGIN
		t := WebChain.NewTable(); none.Init; s := NewSay(200, "x");
		t.Add(WebChain.root, get, "users", "", none, s, r, res); UnitAssert.EqualInt(WebChain.badPattern, res, "без /");
		t.Add(WebChain.root, get, "/a//b", "", none, s, r, res); UnitAssert.EqualInt(WebChain.badPattern, res, "//");
		t.Add(WebChain.root, get, "/a/", "", none, s, r, res); UnitAssert.EqualInt(WebChain.badPattern, res, "хвостовой /");
		t.Add(WebChain.root, get, "/{}", "", none, s, r, res); UnitAssert.EqualInt(WebChain.badPattern, res, "пустое имя");
		t.Add(WebChain.root, get, "/{x:z}", "", none, s, r, res); UnitAssert.EqualInt(WebChain.badPattern, res, "неизвестный тип");
		t.Add(WebChain.root, get, "/a{x}", "", none, s, r, res); UnitAssert.EqualInt(WebChain.badPattern, res, "скобка внутри сегмента");
		t.Add(WebChain.root, get, "/a", "", none, NIL, r, res); UnitAssert.EqualInt(WebChain.badArg, res, "без обработчика");
		t.Add(WebChain.root, {}, "/a", "", none, s, r, res); UnitAssert.EqualInt(WebChain.badArg, res, "без методов");
		t.Add(5, get, "/a", "", none, s, r, res); UnitAssert.EqualInt(WebChain.badGroup, res, "нет группы");
		t.Add(WebChain.root, get, "/a/{x}", "n1", none, s, r, res); Ck(res, "первый");
		t.Add(WebChain.root, get, "/a/{y}", "", none, s, r, res); UnitAssert.EqualInt(WebChain.duplicate, res, "тот же путь и метод");
		t.Add(WebChain.root, get + post, "/a/{x}", "", none, s, r, res); UnitAssert.EqualInt(WebChain.duplicate, res, "пересечение методов");
		t.Add(WebChain.root, post, "/a/{x}", "", none, s, r, res); Ck(res, "другой метод");
		t.Add(WebChain.root, get, "/p/{a}/{b}/{c}/{d}/{e}/{f}/{g}/{h}/{i}", "", none, s, r, res);
		UnitAssert.EqualInt(WebChain.tooMany, res, "больше maxParams");
		UnitAssert.EqualInt(0, t.Find("n1"), "Find"); UnitAssert.EqualInt(-1, t.Find("nope"), "Find нет");
		t.Group("api", none, g, res); UnitAssert.EqualInt(WebChain.badGroup, res, "префикс без /");
		t.Group("/api/", none, g, res); UnitAssert.EqualInt(WebChain.badGroup, res, "префикс с хвостовым /");
		FOR i := 1 TO WebChain.maxGroups - 1 DO t.Group("/g", none, g, res); Ck(res, "группа") END;
		t.Group("/g", none, g, res); UnitAssert.EqualInt(WebChain.tooMany, res, "групп больше maxGroups");
	END TestBuildErrors;

	PROCEDURE TestPrintErrors*;
		VAR a: WebChain.Args; url: ARRAY 8 OF SHORTCHAR; big: ARRAY 64 OF SHORTCHAR; res: INTEGER;
	BEGIN
		a.Reset; a.Str("x");
		tab.Print(rUser, a, url, res); UnitAssert.EqualInt(WebChain.badArg, res, "вид аргумента не тот");
		a.Reset;
		tab.Print(rUser, a, url, res); UnitAssert.EqualInt(WebChain.badArg, res, "аргументов меньше");
		a.Reset; a.Int(1);
		tab.Print(99, a, url, res); UnitAssert.EqualInt(WebChain.noRoute, res, "нет маршрута");
		a.Reset; a.Int(123456789012);
		tab.Print(rUser, a, url, res); UnitAssert.EqualInt(WebChain.badArg, res, "не поместилось в url");
		UnitAssert.True(url = "", "url пуст при отказе");
		a.Reset; a.Int(-5);
		tab.Print(rUser, a, big, res); Ck(res, "отрицательное"); UnitAssert.True(big = "/users/-5", "печать -5")
	END TestPrintErrors;

	PROCEDURE Line (IN key: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Console.WriteStr(key); Console.WriteStr(s)
	END Line;

	PROCEDURE TestProcNoAllocationsInSteadyState*;
		(* после прогрева маршрутизированный запрос не выделяет объектов кучи (клиент и сервер в одном процессе) *)
		VAR i: INTEGER; a0, a1: LONGINT;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		FOR i := 1 TO 30 DO
			UnitAssert.True(Get("/users/42", 9), "прогрев json"); UnitAssert.True(Get("/users/bob", 10), "прогрев html");
			UnitAssert.True(Get("/api/x", 6), "прогрев группа"); UnitAssert.True(Get("/s1/a/3", 1), "прогрев skip");
			UnitAssert.True(Get("/go/5", 0), "прогрев редирект"); UnitAssert.True(Get("/nothing", 9), "прогрев 404")
		END;
		a0 := Kernel.AllocCount();
		FOR i := 1 TO 300 DO
			UnitAssert.True(Get("/users/42", 9), "json"); UnitAssert.True(Get("/users/bob", 10), "html");
			UnitAssert.True(Get("/api/x", 6), "группа"); UnitAssert.True(Get("/s1/a/3", 1), "skip");
			UnitAssert.True(Get("/go/5", 0), "редирект"); UnitAssert.True(Get("/nothing", 9), "404")
		END;
		a1 := Kernel.AllocCount();
		Line("Chain allocs (1800 запросов)=", a1 - a0); Console.WriteLn;
		UnitAssert.EqualInt(0, a1 - a0, "ноль выделений на запрос")
	END TestProcNoAllocationsInSteadyState;

	(* --- порчи ---------------------------------------------------------------------------------------- *)

	PROCEDURE TestMutSkipAnyGroup*;
	BEGIN UnitAssert.True(Red(WebChain.mutSkipAnyGroup, SkipScenario), "skip вне группы ловится")
	END TestMutSkipAnyGroup;

	PROCEDURE TestMutIntLoose*;
	BEGIN UnitAssert.True(Red(WebChain.mutIntLoose, RoutesScenario), "{x:i} без проверки цифр ловится")
	END TestMutIntLoose;

	PROCEDURE TestMutLitPrefix*;
	BEGIN UnitAssert.True(Red(WebChain.mutLitPrefix, LiteralScenario), "литерал по префиксу ловится")
	END TestMutLitPrefix;

	PROCEDURE TestMutAfterForward*;
	BEGIN UnitAssert.True(Red(WebChain.mutAfterForward, GroupScenario), "After в прямом порядке ловится")
	END TestMutAfterForward;

	PROCEDURE TestMutNoEncode*;
	BEGIN UnitAssert.True(Red(WebChain.mutNoEncode, PrintScenario), "печать без кодирования ловится")
	END TestMutNoEncode;

	PROCEDURE TestMutAnyMethod*;
	BEGIN UnitAssert.True(Red(WebChain.mutAnyMethod, MethodScenario), "маршрут без проверки метода ловится")
	END TestMutAnyMethod;

	PROCEDURE TestMutNoGroupPipe*;
	BEGIN UnitAssert.True(Red(WebChain.mutNoGroupPipe, GroupScenario), "группа без звеньев ловится")
	END TestMutNoGroupPipe;

	PROCEDURE TestMutSkipIsDone*;
	BEGIN UnitAssert.True(Red(WebChain.mutSkipIsDone, SkipScenario), "skip как done ловится")
	END TestMutSkipIsDone;

	PROCEDURE TestMutHeadNoGet*;
	BEGIN UnitAssert.True(Red(WebChain.mutHeadNoGet, HeadScenario), "HEAD без GET ловится")
	END TestMutHeadNoGet;

END Web_devChain.

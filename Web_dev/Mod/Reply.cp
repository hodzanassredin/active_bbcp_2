MODULE Web_devReply;
(** Тесты WebReply: поток разметки и JSON в буфер, Reply, отправка в соединение. Порчи WebReply.mutations
	проверяются здесь же: тест-сценарий при порче обязан стать красным (Red). Клиент — сырой поток,
	ведомый тем же главным циклом, что и сервер. *)

	IMPORT S := SYSTEM, Kernel, Console, Strings, CommStreams, CommTCP, Poller, WebServer, WebReply, UnitAssert;

	CONST
		rxCap = 1048576;
		crlf = 0DX + 0AX;

	TYPE
		Rp = POINTER TO RECORD (WebServer.Handler) END;

	VAR
		srv: WebServer.Server;
		cli: ARRAY 2 OF CommStreams.Stream;
		rx: ARRAY rxCap OF BYTE;
		rxLen: INTEGER;
		body: WebReply.Body;
		rp: Rp;

	(* --- обработчик ------------------------------------------------------------------------------- *)

	PROCEDURE (h: Rp) Serve (c: WebServer.Conn);
		VAR r: WebReply.Reply; hh: WebReply.Html; j: WebReply.Json; i: INTEGER; ok: BOOLEAN;
	BEGIN
		r.Init(body);
		IF c.PathIs("/text") THEN r.Text(200, "hello <b>")
		ELSIF c.PathIs("/html") THEN
			r.StartHtml(200, hh);
			hh.Open("p"); hh.Attr("title", 'a"b'); hh.Text("x<y"); hh.Close
		ELSIF c.PathIs("/json") THEN
			r.StartJson(201, j);
			j.BeginObj; j.Key("n"); j.Int(-5); j.Key("s"); j.Str("q"); j.EndObj
		ELSIF c.PathIs("/redir") THEN r.Redirect(302, "/target?x=1&y=2")
		ELSIF c.PathIs("/hdr") THEN
			ok := r.Header("X-A", "1"); ok := r.Header("X-B", "two"); r.Text(200, "h")
		ELSIF c.PathIs("/big") THEN
			r.Text(200, "");
			FOR i := 1 TO 20000 DO r.body.Put("0123456789") END
		ELSE r.NotFound END;
		r.Send(c)
	END Serve;

	(* --- клиент ------------------------------------------------------------------------------------ *)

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
	BEGIN
		srv := WebServer.NewServer();
		body := WebReply.NewBody(64);
		NEW(rp);
		srv.Handle("/", WebServer.allMethods, FALSE, rp);
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		rxLen := 0; WebReply.mutations := {}
	END Setup;

	PROCEDURE Teardown*;
		VAR i: INTEGER;
	BEGIN
		WebReply.mutations := {};
		FOR i := 0 TO LEN(cli) - 1 DO IF cli[i] # NIL THEN cli[i].Close; cli[i] := NIL END END;
		srv.CloseAll; Pump(20); srv := NIL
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

	PROCEDURE Get (IN path: ARRAY OF SHORTCHAR; bodyLen: INTEGER): BOOLEAN;
		(* запрос, дождаться заголовка и bodyLen байт тела *)
		VAR t0: LONGINT; n, k: INTEGER;
	BEGIN
		rxLen := 0;
		Send(0, "GET " + path + " HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		t0 := Kernel.Time();
		LOOP
			Pump(1);
			cli[0].ReadBytes(rx, rxLen, rxCap - rxLen, n);
			IF n > 0 THEN INC(rxLen, n) END;
			IF Count(crlf + crlf) >= 1 THEN
				k := 0; WHILE (k < rxLen - 3) & ~((rx[k] = 13) & (rx[k + 1] = 10) & (rx[k + 2] = 13) & (rx[k + 3] = 10)) DO INC(k) END;
				IF rxLen - (k + 4) >= bodyLen THEN RETURN TRUE END
			END;
			IF Kernel.Time() - t0 > 3000 THEN RETURN FALSE END
		END
	END Get;

	(* --- сценарии (их же гоняют порчи) ---------------------------------------------------------- *)

	PROCEDURE HtmlScenario;
		VAR b: WebReply.Body; h: WebReply.Html;
	BEGIN
		b := WebReply.NewBody(16);
		h.Init(b);
		h.Open("div"); h.Attr("class", 'a"b'); h.Attr("id", "x");
		h.Open("p"); h.Text("1 < 2 & 3"); h.Close;
		h.Leaf("br");
		h.Open("span"); h.Close;
		h.Close;
		UnitAssert.True(b.Is('<div class="a&quot;b" id="x"><p>1 &lt; 2 &amp; 3</p><br><span></span></div>'), "разметка");
		UnitAssert.EqualInt(0, h.depth, "всё закрыто")
	END HtmlScenario;

	PROCEDURE JsonScenario;
		VAR b: WebReply.Body; j: WebReply.Json;
	BEGIN
		b := WebReply.NewBody(16);
		j.Init(b);
		j.BeginObj; j.Key("a"); j.Int(1);
		j.Key("b"); j.BeginArr; j.Int(1); j.Str('x"y' + 0AX); j.Null; j.Bool(TRUE); j.EndArr;
		j.Key("c"); j.BeginObj; j.EndObj; j.EndObj;
		UnitAssert.True(b.Is('{"a":1,"b":[1,"x\"y\n",null,true],"c":{}}'), "JSON");
		UnitAssert.EqualInt(0, j.depth, "глубина 0")
	END JsonScenario;

	PROCEDURE RedirScenario;
		VAR b: WebReply.Body; r: WebReply.Reply;
	BEGIN
		b := WebReply.NewBody(16);
		r.Init(b);
		r.Redirect(303, "/to");
		UnitAssert.EqualInt(303, r.status, "статус редиректа");
		UnitAssert.EqualInt(1, r.nh, "Location поставлен")
	END RedirScenario;

	PROCEDURE SendScenario;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		UnitAssert.True(Get("/redir", 0), "ответ редиректа");
		UnitAssert.EqualInt(1, Count("HTTP/1.1 302"), "302");
		UnitAssert.EqualInt(1, Count("Location: /target?x=1&y=2"), "Location")
	END SendScenario;

	PROCEDURE Red (m: INTEGER; sc: PROCEDURE): BOOLEAN;
		(* сценарий при порче m обязан дать провал; сам провал не засчитывается *)
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		WebReply.mutations := {m};
		sc;
		WebReply.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END Red;

	(* --- тесты -------------------------------------------------------------------------------------- *)

	PROCEDURE TestHtml*;
	BEGIN HtmlScenario
	END TestHtml;

	PROCEDURE TestJson*;
	BEGIN JsonScenario
	END TestJson;

	PROCEDURE TestEscapeBytes*;
		(* параметр пути — байты: экранируются так же *)
		VAR b: WebReply.Body; h: WebReply.Html; j: WebReply.Json; x: ARRAY 8 OF BYTE;
	BEGIN
		x[0] := 60; x[1] := 38; x[2] := 34; x[3] := 92;
		b := WebReply.NewBody(16); h.Init(b);
		h.Open("i"); h.TextBytes(x, 0, 4); h.Close;
		UnitAssert.True(b.Is('<i>&lt;&amp;"\</i>'), "TextBytes");
		b := WebReply.NewBody(16); j.Init(b);
		j.StrBytes(x, 0, 4);
		UnitAssert.True(b.Is('"<&\"\\"'), "StrBytes")
	END TestEscapeBytes;

	PROCEDURE TestBodyGrowth*;
		VAR b: WebReply.Body; i: INTEGER;
	BEGIN
		b := WebReply.NewBody(8);
		FOR i := 1 TO 1000 DO b.Put("0123456789") END;
		UnitAssert.EqualInt(10000, b.n, "длина");
		UnitAssert.EqualInt(48 + 7, b.Byte(7), "содержимое после роста");
		UnitAssert.EqualInt(48 + 9, b.Byte(9999), "последний байт");
		b.PutInt(-1234567890123);
		UnitAssert.True(b.Find("-1234567890123") = 10000, "число");
		b.Reset;
		UnitAssert.EqualInt(0, b.n, "сброс")
	END TestBodyGrowth;

	PROCEDURE TestRedirect*;
	BEGIN RedirScenario
	END TestRedirect;

	PROCEDURE TestHeaders*;
		VAR b: WebReply.Body; r: WebReply.Reply; i: INTEGER; ok: BOOLEAN;
	BEGIN
		b := WebReply.NewBody(16); r.Init(b);
		FOR i := 1 TO WebReply.maxHdr DO ok := r.Header("X", "v"); UnitAssert.True(ok, "влезло") END;
		UnitAssert.True(~r.Header("X", "v"), "больше maxHdr — отказ");
		r.Clear;
		UnitAssert.EqualInt(0, r.nh, "Clear снимает заголовки");
		UnitAssert.True(~r.Header("X", "0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789"
			+ "0123456789012345678901234567890123456789012345678901234567890123456789"), "слишком длинное значение")
	END TestHeaders;

	PROCEDURE TestSend*;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		UnitAssert.True(Get("/text", 9), "text");
		UnitAssert.EqualInt(1, Count("HTTP/1.1 200 OK"), "200");
		UnitAssert.EqualInt(1, Count("Content-Type: text/plain; charset=utf-8"), "тип");
		UnitAssert.EqualInt(1, Count("Content-Length: 9"), "длина");
		UnitAssert.EqualInt(1, Count("hello <b>"), "тело (текст не экранируется)");
		UnitAssert.True(Get("/html", 30), "html");
		UnitAssert.EqualInt(1, Count("Content-Type: text/html; charset=utf-8"), "тип html");
		UnitAssert.EqualInt(1, Count('<p title="a&quot;b">x&lt;y</p>'), "тело html");
		UnitAssert.True(Get("/json", 16), "json");
		UnitAssert.EqualInt(1, Count("HTTP/1.1 201 Created"), "201");
		UnitAssert.EqualInt(1, Count("Content-Type: application/json"), "тип json");
		UnitAssert.EqualInt(1, Count('{"n":-5,"s":"q"}'), "тело json");
		UnitAssert.True(Get("/redir", 0), "redir");
		UnitAssert.EqualInt(1, Count("HTTP/1.1 302"), "302");
		UnitAssert.EqualInt(1, Count("Location: /target?x=1&y=2"), "Location");
		UnitAssert.True(Get("/hdr", 1), "hdr");
		UnitAssert.EqualInt(1, Count("X-A: 1"), "заголовок A");
		UnitAssert.EqualInt(1, Count("X-B: two"), "заголовок B");
		UnitAssert.True(Get("/nothing", 9), "404");
		UnitAssert.EqualInt(1, Count("HTTP/1.1 404"), "404")
	END TestSend;

	PROCEDURE TestBigBody*;
		(* тело 200 КБ растёт в буфере и уходит целиком; следующий запрос получает чистый буфер *)
		VAR k: INTEGER;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		UnitAssert.True(Get("/big", 200000), "big");
		UnitAssert.EqualInt(1, Count("Content-Length: 200000"), "длина 200000");
		k := 0; WHILE (k < rxLen - 3) & ~((rx[k] = 13) & (rx[k + 1] = 10) & (rx[k + 2] = 13) & (rx[k + 3] = 10)) DO INC(k) END;
		UnitAssert.EqualInt(48 + 3, rx[k + 4 + 199993] MOD 256, "последняя цифра на месте");
		UnitAssert.True(Get("/text", 9), "после большого");
		UnitAssert.EqualInt(1, Count("Content-Length: 9"), "буфер сброшен")
	END TestBigBody;

	PROCEDURE Line (IN key: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Console.WriteStr(key); Console.WriteStr(s)
	END Line;

	PROCEDURE TestProcNoAllocationsInSteadyState*;
		(* после прогрева ответ (разметка, JSON, редирект) не выделяет объектов кучи на стороне сервера:
		   клиент — тот же поток CommStreams, его выделения вычитаются замером на «голом» /text *)
		VAR i: INTEGER; a0, a1, a2, a3: LONGINT;
	BEGIN
		UnitAssert.True(Connect(0), "клиент");
		FOR i := 1 TO 30 DO
			UnitAssert.True(Get("/html", 30), "прогрев html"); UnitAssert.True(Get("/json", 16), "прогрев json");
			UnitAssert.True(Get("/text", 9), "прогрев text")
		END;
		a0 := Kernel.AllocCount();
		FOR i := 1 TO 200 DO UnitAssert.True(Get("/text", 9), "text") END;
		a1 := Kernel.AllocCount();
		FOR i := 1 TO 200 DO
			UnitAssert.True(Get("/html", 30), "html"); UnitAssert.True(Get("/json", 16), "json")
		END;
		a2 := Kernel.AllocCount();
		FOR i := 1 TO 200 DO UnitAssert.True(Get("/text", 9), "text") END;
		a3 := Kernel.AllocCount();
		Line("Reply allocs text=", a1 - a0); Line(" html+json(400)=", a2 - a1); Line(" text=", a3 - a2); Console.WriteLn;
		UnitAssert.EqualInt(a1 - a0, a3 - a2, "голый text стабилен");
		UnitAssert.EqualInt(a1 - a0, (a2 - a1) DIV 2, "html и json выделяют не больше голого text")
	END TestProcNoAllocationsInSteadyState;

	(* --- порчи: каждая обязана покраснеть ------------------------------------------------------------ *)

	PROCEDURE TestMutTextRaw*;
	BEGIN UnitAssert.True(Red(WebReply.mutTextRaw, HtmlScenario), "Text без экранирования ловится")
	END TestMutTextRaw;

	PROCEDURE TestMutAttrRaw*;
	BEGIN UnitAssert.True(Red(WebReply.mutAttrRaw, HtmlScenario), "атрибут без экранирования ловится")
	END TestMutAttrRaw;

	PROCEDURE TestMutCloseNoName*;
	BEGIN UnitAssert.True(Red(WebReply.mutCloseNoName, HtmlScenario), "Close без имени ловится")
	END TestMutCloseNoName;

	PROCEDURE TestMutJsonNoSep*;
	BEGIN UnitAssert.True(Red(WebReply.mutJsonNoSep, JsonScenario), "JSON без запятых ловится")
	END TestMutJsonNoSep;

	PROCEDURE TestMutJsonRaw*;
	BEGIN UnitAssert.True(Red(WebReply.mutJsonRaw, JsonScenario), "JSON без экранирования ловится")
	END TestMutJsonRaw;

	PROCEDURE TestMutNoLocation*;
	BEGIN UnitAssert.True(Red(WebReply.mutNoLocation, RedirScenario), "Redirect без Location ловится")
	END TestMutNoLocation;

	PROCEDURE TestMutNoStatus*;
	BEGIN UnitAssert.True(Red(WebReply.mutNoStatus, RedirScenario), "Redirect без статуса ловится")
	END TestMutNoStatus;

	PROCEDURE TestMutNoLocationOnWire*;
	BEGIN UnitAssert.True(Red(WebReply.mutNoLocation, SendScenario), "Location на проводе ловится")
	END TestMutNoLocationOnWire;

END Web_devReply.

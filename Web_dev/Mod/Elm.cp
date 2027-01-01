MODULE Web_devElm;
(** WebElm (ADR 0099): сессия-актор на браузер, события по WebSocket и по SSE + POST, вид целиком после обновления,
	слияние видов пачки событий, кредит, обратное давление медленного клиента, Debounce и Throttle на таймере актора,
	письмо подписки (Broadcast), чужой жетон, ноль выделений на событие. Порчи WebElm.mutations краснеют (Red).
	Клиенты — сырые потоки, ведомые тем же главным циклом, что сервер и последовательный исполнитель ActorV. *)

	IMPORT S := SYSTEM, Kernel, Console, Strings, CommStreams, CommTCP, Poller, ActorV, WebServer, WebReply, WebWs, WebElm,
		UnitAssert;

	CONST
		rxCap = 1048576;
		crlf = 0DX + 0AX;
		(* коды событий модели *)
		cInc = 1; cText = 2; cDebounce = 3; cThrottle = 4; cBig = 5; cNoop = 6;
		maxBig = 16384;	(* предел строк большого вида (64 знака строка — 1 МиБ); e5 с большим числом урезается *)

	TYPE
		Counter = RECORD (WebElm.Model)
			n, dues, trail, now, ticks, big: INTEGER;
			text: ARRAY 64 OF SHORTCHAR
		END;

		Tick = RECORD (ActorV.Msg) END;

		Cli = RECORD
			s: CommStreams.Stream;
			rx: POINTER TO ARRAY OF BYTE;
			n, pos: INTEGER;		(* принято; разобрано (WebSocket) *)
			frames, confirm: INTEGER;	(* кадров вида; из них «V» *)
			last: POINTER TO ARRAY OF BYTE; lastLen: INTEGER;	(* последний вид без первой буквы (разница уже применена) *)
			tmp: POINTER TO ARRAY OF BYTE;
			diffs, badCut: INTEGER	(* кадров «d»/«D»; из них с границей не по знаку UTF-8 *)
		END;

	VAR
		srv: WebServer.Server;
		app, credApp, diffApp: WebElm.App;
		pfx: ARRAY 8 OF SHORTCHAR;	(* префикс приложения для SseOpen и Post *)
		a, b, ev: Cli;
		sample: Counter;
		bigLine: ARRAY 65 OF SHORTCHAR;

	(* --- модель -------------------------------------------------------------------------------------- *)

	PROCEDURE (VAR c: Counter) Start (IN self: ActorV.Ref);
	BEGIN
		c.n := 0; c.dues := 0; c.trail := 0; c.now := 0; c.ticks := 0; c.big := 0; c.text := ""
	END Start;

	PROCEDURE (VAR c: Counter) Update (IN self: ActorV.Ref; IN m: ActorV.Msg): BOOLEAN;
		VAR v: INTEGER;
	BEGIN
		WITH m: WebElm.Event DO
			CASE m.code OF
			| cInc: INC(c.n)
			| cText: m.Str(c.text)
			| cDebounce: c.Debounce(self, 0, 200); RETURN FALSE
			| cThrottle: IF c.Throttle(self, 1, 150) THEN INC(c.now) ELSE RETURN FALSE END
			| cBig: IF m.Int(v) THEN c.big := MAX(0, MIN(v, maxBig)) END; INC(c.n)	(* число от клиента: не больше maxBig строк *)
			ELSE RETURN FALSE
			END
		| m: WebElm.Due DO
			IF m.t = 0 THEN INC(c.dues) ELSE INC(c.trail) END
		| m: Tick DO INC(c.ticks)
		ELSE RETURN FALSE
		END;
		RETURN TRUE
	END Update;

	PROCEDURE (VAR c: Counter) View (VAR h: WebReply.Html);
		VAR i: INTEGER;
	BEGIN
		h.Open("p"); h.Attr("id", "n");
		h.Raw("n="); h.Int(c.n); h.Raw(" d="); h.Int(c.dues); h.Raw(" r="); h.Int(c.trail);
		h.Raw(" th="); h.Int(c.now); h.Raw(" k="); h.Int(c.ticks); h.Raw(" t="); h.Text(c.text); h.Raw(";");
		h.Close;
		h.Open("button"); h.AttrInt("data-click", cInc); h.Raw("+"); h.Close;
		FOR i := 1 TO c.big DO h.Raw(bigLine) END
	END View;

	(* --- главный цикл и клиенты --------------------------------------------------------------------- *)

	PROCEDURE Pump (ms: INTEGER);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT
			IF ActorV.Drain() >= 0 THEN END;
			IF Poller.Wait(1) THEN END;
			IF srv # NIL THEN srv.Expire END;
			IF ActorV.Drain() >= 0 THEN END
		UNTIL Kernel.Time() - t0 >= ms
	END Pump;

	PROCEDURE Init (VAR c: Cli);
	BEGIN
		c.s := NIL; c.n := 0; c.pos := 0; c.frames := 0; c.confirm := 0; c.lastLen := 0; c.diffs := 0; c.badCut := 0;
		IF c.rx = NIL THEN NEW(c.rx, rxCap); NEW(c.last, rxCap); NEW(c.tmp, rxCap) END
	END Init;

	PROCEDURE Connect (VAR c: Cli): BOOLEAN;
		VAR res, p: INTEGER; adr: ARRAY 32 OF CHAR; t: ARRAY 12 OF CHAR;
	BEGIN
		Init(c);
		p := srv.Port();
		t[0] := CHR(48 + p DIV 10000 MOD 10); t[1] := CHR(48 + p DIV 1000 MOD 10); t[2] := CHR(48 + p DIV 100 MOD 10);
		t[3] := CHR(48 + p DIV 10 MOD 10); t[4] := CHR(48 + p MOD 10); t[5] := 0X;
		adr := "127.0.0.1:"; adr := adr + t;
		CommTCP.NewStream("", adr, c.s, res);
		Pump(5);
		RETURN (res = CommStreams.done) & (c.s # NIL)
	END Connect;

	PROCEDURE Close (VAR c: Cli);
	BEGIN
		IF c.s # NIL THEN c.s.Close; c.s := NIL END
	END Close;

	PROCEDURE SendB (VAR c: Cli; IN x: ARRAY OF BYTE; n: INTEGER);
		VAR w, k: INTEGER;
	BEGIN
		k := 0;
		WHILE k < n DO c.s.WriteBytes(x, k, n - k, w); INC(k, w); IF w = 0 THEN Pump(1) END END
	END SendB;

	PROCEDURE SendS (VAR c: Cli; IN s: ARRAY OF SHORTCHAR);
		VAR x: ARRAY 2048 OF BYTE; n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO x[n] := S.VAL(BYTE, ORD(s[n])); INC(n) END;
		SendB(c, x, n)
	END SendS;

	PROCEDURE Read (VAR c: Cli);
		VAR k: INTEGER;
	BEGIN
		IF c.n < rxCap THEN
			c.s.ReadBytes(c.rx^, c.n, rxCap - c.n, k); IF k > 0 THEN INC(c.n, k) END
		END
	END Read;

	PROCEDURE Frames (VAR c: Cli);
		(* целые кадры сервера (без маски) от c.pos; текст — вид; разобранное сдвигается к началу *)
		VAR p, hl, len, op, i, k, cut, tail, m: INTEGER;
	BEGIN
		LOOP
			p := c.pos;
			IF c.n - p < 2 THEN EXIT END;
			op := c.rx[p] MOD 16; len := c.rx[p + 1] MOD 128; hl := 2;
			IF len = 126 THEN
				IF c.n - p < 4 THEN EXIT END;
				len := (c.rx[p + 2] MOD 256) * 256 + c.rx[p + 3] MOD 256; hl := 4
			ELSIF len = 127 THEN
				IF c.n - p < 10 THEN EXIT END;
				len := 0; FOR i := 6 TO 9 DO len := len * 256 + c.rx[p + i] MOD 256 END; hl := 10
			END;
			IF c.n - p < hl + len THEN EXIT END;
			IF (op = WebWs.opText) & (len > 0) THEN
				INC(c.frames);
				IF (c.rx[p + hl] = ORD("d")) OR (c.rx[p + hl] = ORD("D")) THEN
					(* «d<p> <s>» LF середина: новый вид = начало p + середина + конец s прошлого вида *)
					INC(c.diffs); IF c.rx[p + hl] = ORD("D") THEN INC(c.confirm) END;
					k := p + hl + 1; cut := 0; tail := 0;
					WHILE c.rx[k] # ORD(" ") DO cut := cut * 10 + c.rx[k] - ORD("0"); INC(k) END; INC(k);
					WHILE c.rx[k] # 10 DO tail := tail * 10 + c.rx[k] - ORD("0"); INC(k) END; INC(k);
					m := p + hl + len - k;
					FOR i := 0 TO cut - 1 DO c.tmp[i] := c.last[i] END;
					FOR i := 0 TO m - 1 DO c.tmp[cut + i] := c.rx[k + i] END;
					FOR i := 0 TO tail - 1 DO c.tmp[cut + m + i] := c.last[c.lastLen - tail + i] END;
					IF (m > 0) & ((c.rx[k] MOD 256) DIV 64 = 2) THEN INC(c.badCut) END;
					IF (m > 0) & (tail > 0) & ((c.tmp[cut + m] MOD 256) DIV 64 = 2) THEN INC(c.badCut) END;
					c.lastLen := cut + m + tail;
					FOR i := 0 TO c.lastLen - 1 DO c.last[i] := c.tmp[i] END
				ELSE
					IF c.rx[p + hl] = ORD("V") THEN INC(c.confirm) END;
					FOR i := 1 TO len - 1 DO c.last[i - 1] := c.rx[p + hl + i] END;
					c.lastLen := len - 1
				END
			END;
			c.pos := p + hl + len
		END;
		IF c.pos > 0 THEN
			FOR i := c.pos TO c.n - 1 DO c.rx[i - c.pos] := c.rx[i] END;
			DEC(c.n, c.pos); c.pos := 0
		END
	END Frames;

	PROCEDURE Has (VAR c: Cli; IN pat: ARRAY OF SHORTCHAR): BOOLEAN;
		(* последний вид содержит pat *)
		VAR i, j, m: INTEGER;
	BEGIN
		m := 0; WHILE pat[m] # 0X DO INC(m) END;
		FOR i := 0 TO c.lastLen - m DO
			j := 0;
			WHILE (j < m) & (c.last[i + j] MOD 256 = ORD(pat[j])) DO INC(j) END;
			IF j = m THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Has;

	PROCEDURE WaitView (VAR c: Cli; IN pat: ARRAY OF SHORTCHAR; ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		LOOP
			Pump(1); Read(c); Frames(c);
			IF (c.lastLen > 0) & Has(c, pat) THEN RETURN TRUE END;
			IF Kernel.Time() - t0 > ms THEN RETURN FALSE END
		END
	END WaitView;

	PROCEDURE Drain (VAR c: Cli; ms: INTEGER);
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		REPEAT Pump(1); Read(c); Frames(c) UNTIL Kernel.Time() - t0 >= ms
	END Drain;

	PROCEDURE DumpLast (VAR c: Cli);
		(* последний вид — сообщением провала *)
		VAR i: INTEGER; m: ARRAY 80 OF CHAR;
	BEGIN
		FOR i := 0 TO MIN(c.lastLen, 79) - 1 DO m[i] := CHR(c.last[i] MOD 256) END;
		m[MIN(c.lastLen, 79)] := 0X;
		UnitAssert.Fail(m)
	END DumpLast;

	PROCEDURE Open (VAR c: Cli; IN path: ARRAY OF SHORTCHAR);
		(* рукопожатие WebSocket и первый вид *)
		VAR k: INTEGER;
	BEGIN
		UnitAssert.True(Connect(c), "клиент");
		SendS(c, "GET " + path + " HTTP/1.1" + crlf + "Host: t" + crlf + "Upgrade: websocket" + crlf
			+ "Connection: Upgrade" + crlf + "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==" + crlf
			+ "Sec-WebSocket-Version: 13" + crlf + crlf);
		k := 0;
		WHILE (k < 200) & (c.n < 129) DO Pump(1); Read(c); INC(k) END;
		UnitAssert.True(c.n >= 129, "101");
		FOR k := 129 TO c.n - 1 DO c.rx[k - 129] := c.rx[k] END; DEC(c.n, 129);
		UnitAssert.True(WaitView(c, "n=0 ", 2000), "первый вид")
	END Open;

	PROCEDURE Ev (VAR c: Cli; IN s: ARRAY OF SHORTCHAR);
		(* текстовый кадр клиента с маской *)
		VAR f: ARRAY 2100 OF BYTE; pos, i, n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO INC(n) END;
		pos := 0; i := WebWs.PutHeader(f, pos, TRUE, WebWs.opText, n, TRUE, 01020304H);
		FOR i := 0 TO n - 1 DO f[pos + i] := S.VAL(BYTE, ORD(s[i])) END;
		WebWs.Unmask(f, pos - 4, pos, n);
		SendB(c, f, pos + n)
	END Ev;

	PROCEDURE Setup*;
	BEGIN
		WebElm.mutations := {};
		srv := WebServer.NewServer();
		app := WebElm.NewApp(sample, "counter <test>"); WebElm.Mount(srv, "/c/", app);
		credApp := WebElm.NewApp(sample, "credit"); credApp.SetCredit(2); WebElm.Mount(srv, "/k/", credApp);
		diffApp := WebElm.NewApp(sample, "diff"); diffApp.SetDiff(TRUE); WebElm.Mount(srv, "/df/", diffApp);
		pfx := "/c/";
		UnitAssert.True(srv.Listen("127.0.0.1:0"), "слушатель");
		Init(a); Init(b); Init(ev)
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		Close(a); Close(b); Close(ev);
		IF srv # NIL THEN srv.CloseAll; Pump(30); srv := NIL END;
		WebElm.mutations := {}
	END Teardown;

	(* --- сценарии --------------------------------------------------------------------------------------- *)

	PROCEDURE CountScenario;
		VAR i: INTEGER;
	BEGIN
		Open(a, "/c/ws");
		FOR i := 1 TO 3 DO Ev(a, "e1"); Pump(5) END;
		UnitAssert.True(WaitView(a, "n=3 ", 2000), "три нажатия");
		Ev(a, "e2 <b>&"); UnitAssert.True(WaitView(a, "t=&lt;b&gt;&amp;;", 2000), "текст экранирован");
		UnitAssert.EqualInt(0, a.confirm, "без кредита — «v»")
	END CountScenario;

	PROCEDURE ConflateScenario;
		(* 100 событий одной записью в сокет: пачка в ящике — меньше видов, последний — итог *)
		VAR f: ARRAY 2000 OF BYTE; pos, i, k, f0: INTEGER;
	BEGIN
		Open(a, "/c/ws"); Drain(a, 20); f0 := a.frames;
		pos := 0;
		FOR i := 1 TO 100 DO
			k := WebWs.PutHeader(f, pos, TRUE, WebWs.opText, 2, TRUE, 0);
			f[pos] := ORD("e"); f[pos + 1] := ORD("1"); INC(pos, 2)
		END;
		SendB(a, f, pos);
		UnitAssert.True(WaitView(a, "n=100 ", 3000), "итог 100");
		Drain(a, 30);
		UnitAssert.True(a.frames - f0 < 50, "слияние: видов меньше половины событий")
	END ConflateScenario;

	PROCEDURE CreditScenario;
		(* кредит 2: без подтверждений не больше двух видов («V»); подтверждение даёт следующий *)
		VAR i: INTEGER;
	BEGIN
		Open(a, "/k/ws");	(* первый вид съел единицу кредита *)
		UnitAssert.EqualInt(1, a.confirm, "вид с «V»");
		FOR i := 1 TO 5 DO Ev(a, "e1"); Drain(a, 15) END;
		UnitAssert.EqualInt(2, a.frames, "без подтверждений — два вида");
		Ev(a, "a");
		UnitAssert.True(WaitView(a, "n=5 ", 2000), "подтверждение — свежий вид");
		UnitAssert.EqualInt(3, a.frames, "ровно один вид на подтверждение")
	END CreditScenario;

	PROCEDURE DebounceScenario;
		(* 10 событий подряд (меньше 200 мс между ними) — одно Due через 200 мс после последнего *)
		VAR i: INTEGER;
	BEGIN
		Open(a, "/c/ws");
		FOR i := 1 TO 10 DO Ev(a, "e3"); Pump(1) END;
		Drain(a, 100);
		UnitAssert.True(Has(a, "d=0 "), "до срока Due нет");
		Drain(a, 350);
		UnitAssert.True(Has(a, "d=1 "), "одно Due"); IF ~Has(a, "d=1 ") THEN DumpLast(a) END
	END DebounceScenario;

	PROCEDURE ThrottleScenario;
		(* окно 150 мс: первое сразу, остальные в окне — одно Due в конце окна *)
		VAR i: INTEGER;
	BEGIN
		Open(a, "/c/ws");
		FOR i := 1 TO 10 DO Ev(a, "e4"); Pump(2) END;
		Drain(a, 300);
		UnitAssert.True(Has(a, "r=1 th=1 "), "одно сразу и одно в конце окна")
	END ThrottleScenario;

	PROCEDURE IsolationScenario;
		(* две сессии: события одной не трогают другую; Broadcast — письмо обеим *)
		VAR t: Tick;
	BEGIN
		Open(a, "/c/ws"); Open(b, "/c/ws");
		UnitAssert.EqualInt(2, app.sessions, "две сессии");
		Ev(a, "e1"); Ev(a, "e1");
		UnitAssert.True(WaitView(a, "n=2 ", 2000), "a: 2");
		Drain(b, 20); UnitAssert.True(Has(b, "n=0 "), "b не тронута");
		UnitAssert.EqualInt(2, app.Broadcast(t), "письмо двум сессиям");
		UnitAssert.True(WaitView(a, "k=1 ", 2000), "a: подписка");
		UnitAssert.True(WaitView(b, "k=1 ", 2000), "b: подписка");
		Close(b); Drain(a, 30);
		UnitAssert.EqualInt(1, app.sessions, "закрытая сессия снята")
	END IsolationScenario;

	(* SSE + POST *)

	PROCEDURE SseFind (VAR c: Cli; IN pat: ARRAY OF SHORTCHAR; from: INTEGER): INTEGER;
		VAR i, j, m: INTEGER;
	BEGIN
		m := 0; WHILE pat[m] # 0X DO INC(m) END;
		FOR i := from TO c.n - m DO
			j := 0;
			WHILE (j < m) & (c.rx[i + j] MOD 256 = ORD(pat[j])) DO INC(j) END;
			IF j = m THEN RETURN i END
		END;
		RETURN -1
	END SseFind;

	PROCEDURE SseOpen (VAR c: Cli; OUT ses, tok: ARRAY OF SHORTCHAR);
		(* GET /c/sse (chunked: событие — один кусок, образцы внутри события целы); «сессия жетон» из события s *)
		VAR p, k, t0: INTEGER;
	BEGIN
		UnitAssert.True(Connect(c), "клиент SSE");
		SendS(c, "GET " + pfx + "sse HTTP/1.1" + crlf + "Host: t" + crlf + crlf);
		t0 := 0; p := -1;
		WHILE (p < 0) & (t0 < 300) DO Pump(2); Read(c); p := SseFind(c, "event: v" + 0AX, 0); INC(t0) END;
		UnitAssert.True(p >= 0, "первый вид SSE");
		p := SseFind(c, "event: s" + 0AX + "data: ", 0); UnitAssert.True(p >= 0, "событие s");
		INC(p, 15); k := 0;
		WHILE c.rx[p] # ORD(" ") DO ses[k] := SHORT(CHR(c.rx[p])); INC(k); INC(p) END; ses[k] := 0X; INC(p);
		k := 0;
		WHILE c.rx[p] # 10 DO tok[k] := SHORT(CHR(c.rx[p])); INC(k); INC(p) END; tok[k] := 0X
	END SseOpen;

	PROCEDURE Post (IN body: ARRAY OF SHORTCHAR; OUT status: INTEGER);
		(* POST /c/ev по соединению ev (keep-alive); ответ без тела *)
		VAR n, t0: INTEGER; num: ARRAY 8 OF SHORTCHAR;
	BEGIN
		ev.n := 0;
		n := 0; WHILE body[n] # 0X DO INC(n) END;
		SendS(ev, "POST " + pfx + "ev HTTP/1.1" + crlf + "Host: t" + crlf + "Content-Length: ");
		num[0] := SHORT(CHR(48 + n DIV 100 MOD 10)); num[1] := SHORT(CHR(48 + n DIV 10 MOD 10));
		num[2] := SHORT(CHR(48 + n MOD 10)); num[3] := 0X;
		SendS(ev, num + crlf + crlf); SendS(ev, body);
		status := 0; t0 := 0;
		WHILE (t0 < 500) & (SseFind(ev, crlf + crlf, 0) < 0) DO Pump(1); Read(ev); INC(t0) END;
		IF ev.n >= 12 THEN status := (ev.rx[9] - 48) * 100 + (ev.rx[10] - 48) * 10 + ev.rx[11] - 48 END
	END Post;

	PROCEDURE SseView (VAR c: Cli; IN pat: ARRAY OF SHORTCHAR; ms: INTEGER): BOOLEAN;
		VAR t0: LONGINT;
	BEGIN
		t0 := Kernel.Time();
		LOOP
			Pump(1); Read(c);
			IF SseFind(c, pat, 0) >= 0 THEN RETURN TRUE END;
			IF Kernel.Time() - t0 > ms THEN RETURN FALSE END
		END
	END SseView;

	PROCEDURE SseScenario;
		VAR ses, tok: ARRAY 16 OF SHORTCHAR; st: INTEGER;
	BEGIN
		SseOpen(a, ses, tok);
		UnitAssert.True(Connect(ev), "клиент POST");
		Post(ses + " " + tok + " e1", st); UnitAssert.EqualInt(204, st, "событие принято");
		Post(ses + " " + tok + " e2 x" + 0AX + "y", st); UnitAssert.EqualInt(204, st, "второе");
		UnitAssert.True(SseView(a, "data: <p id=" + '"' + "n" + '"' + ">n=1 ", 2000), "вид по SSE");
		UnitAssert.True(SseView(a, "t=x" + 0AX + "data: y;", 2000), "перевод строки — новая строка data:")
	END SseScenario;

	PROCEDURE TokenScenario;
		VAR ses, tok: ARRAY 16 OF SHORTCHAR; st: INTEGER;
	BEGIN
		SseOpen(a, ses, tok);
		UnitAssert.True(Connect(ev), "клиент POST");
		Post(ses + " 1 e1", st);
		IF tok = "1" THEN Post(ses + " 2 e1", st) END;
		UnitAssert.EqualInt(403, st, "чужой жетон отвергнут");
		Drain(a, 30);
		UnitAssert.True(SseFind(a, "n=1 ", 0) < 0, "модель не тронута")
	END TokenScenario;

	PROCEDURE SseTail (VAR c: Cli; IN pat: ARRAY OF SHORTCHAR; ms: INTEGER): BOOLEAN;
		(* читать поток, отбрасывая прочитанное (хвост 64 байта — образец на стыке) *)
		VAR t0: LONGINT; i, keep: INTEGER;
	BEGIN
		t0 := Kernel.Time();
		LOOP
			Pump(1); Read(c);
			IF SseFind(c, pat, 0) >= 0 THEN RETURN TRUE END;
			IF c.n > 64 THEN
				keep := 64; FOR i := 0 TO keep - 1 DO c.rx[i] := c.rx[c.n - keep + i] END; c.n := keep
			END;
			IF Kernel.Time() - t0 > ms THEN RETURN FALSE END
		END
	END SseTail;

	PROCEDURE BackpressureScenario;
		(* вид 512 КиБ по SSE, клиент потока не читает, события идут по POST: вывод сервера не копит каждый вид;
		   потом клиент читает — итог. (По WebSocket давление дал бы сам сервер: пока вывод не ушёл, он не читает
		   соединение, и события медленного клиента ждут в его сокете.) *)
		VAR ses, tok: ARRAY 16 OF SHORTCHAR; body: ARRAY 48 OF SHORTCHAR; i, st: INTEGER;
	BEGIN
		SseOpen(a, ses, tok);
		UnitAssert.True(Connect(ev), "клиент POST");
		Post(ses + " " + tok + " e5 8192", st); UnitAssert.EqualInt(204, st, "большой вид");
		body := ses + " " + tok + " e1";
		FOR i := 1 TO 59 DO Post(body, st); Pump(4) END;
		Pump(50);
		UnitAssert.True(app.Pending() < 4 * 1048576, "вывод меньше 4 МиБ (без давления — десятки)");
		UnitAssert.True(SseTail(a, "n=60 ", 10000), "итог после чтения")
	END BackpressureScenario;

	PROCEDURE DiffScenario;
		(* Diff: после первого вида целиком идут разницы; браузер (клиент теста) собирает тот же вид; границы — на знаках UTF-8;
		   в сокет уходит в разы меньше, чем целыми видами *)
		VAR i: INTEGER; t: ARRAY 16 OF SHORTCHAR;
	BEGIN
		Open(a, "/df/ws");
		UnitAssert.EqualInt(0, a.diffs, "первый вид — целиком");
		Ev(a, "e5 20"); UnitAssert.True(WaitView(a, "n=1 ", 2000), "большой вид");
		FOR i := 2 TO 4 DO Ev(a, "e1"); Drain(a, 15) END;
		UnitAssert.True(WaitView(a, "n=4 ", 2000), "три нажатия — вид собран из разниц");
		UnitAssert.True(a.diffs >= 3, "разницы пошли");
		t := "e2 x..y"; t[4] := 0D0X; t[5] := 096X; t[6] := "y"; t[7] := 0X;
		Ev(a, t); Drain(a, 15);
		t[5] := 097X; Ev(a, t); Drain(a, 15);
		t := "t=x"; t[3] := 0D0X; t[4] := 097X; t[5] := "y"; t[6] := ";"; t[7] := 0X;
		UnitAssert.True(Has(a, t), "знак с общим ведущим байтом заменён целиком");
		UnitAssert.EqualInt(0, a.badCut, "середина и конец начинаются на границе знака");
		UnitAssert.True(Has(a, "n=4 ") & (a.lastLen > 1000), "вид цел");
		UnitAssert.True(diffApp.diffs >= 5, "счётчик разниц приложения");
		UnitAssert.True(diffApp.sentBytes * 3 < diffApp.fullBytes, "в сокет ушло меньше трети от видов целиком")
	END DiffScenario;

	PROCEDURE DiffSseScenario;
		(* Diff по SSE: событие «d» с «p s» и серединой по строкам data: *)
		VAR ses, tok: ARRAY 16 OF SHORTCHAR; st, i: INTEGER;
	BEGIN
		pfx := "/df/";
		SseOpen(a, ses, tok);
		UnitAssert.True(Connect(ev), "клиент POST");
		Post(ses + " " + tok + " e5 20", st); UnitAssert.EqualInt(204, st, "большой вид");
		FOR i := 1 TO 3 DO Post(ses + " " + tok + " e1", st); Pump(10) END;
		UnitAssert.True(SseView(a, "event: d" + 0AX + "data: ", 2000), "событие d");
		Drain(a, 30);
		UnitAssert.True(diffApp.diffs >= 3, "разницами ушли нажатия после большого вида")
	END DiffSseScenario;

	PROCEDURE Red (m: INTEGER; sc: PROCEDURE): BOOLEAN;
		(* сценарий при порче m обязан дать провал *)
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		Teardown; Setup;
		UnitAssert.Save(st); UnitAssert.Reset;
		WebElm.mutations := {m};
		sc;
		WebElm.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END Red;

	(* --- тесты ------------------------------------------------------------------------------------------- *)

	PROCEDURE TestCount*;
	BEGIN CountScenario
	END TestCount;

	PROCEDURE TestConflate*;
	BEGIN ConflateScenario
	END TestConflate;

	PROCEDURE TestCredit*;
	BEGIN CreditScenario
	END TestCredit;

	PROCEDURE TestDebounce*;
	BEGIN DebounceScenario
	END TestDebounce;

	PROCEDURE TestThrottle*;
	BEGIN ThrottleScenario
	END TestThrottle;

	PROCEDURE TestIsolationAndBroadcast*;
	BEGIN IsolationScenario
	END TestIsolationAndBroadcast;

	PROCEDURE TestSse*;
	BEGIN SseScenario
	END TestSse;

	PROCEDURE TestToken*;
	BEGIN TokenScenario
	END TestToken;

	PROCEDURE TestBackpressure*;
	BEGIN BackpressureScenario
	END TestBackpressure;

	PROCEDURE TestDiff*;
	BEGIN DiffScenario
	END TestDiff;

	PROCEDURE TestDiffSse*;
	BEGIN DiffSseScenario
	END TestDiffSse;

	PROCEDURE TestDiffNoAllocations*;
		(* разницы после прогрева не выделяют: основа — буфер сессии *)
		VAR i: INTEGER; a0, a1: LONGINT;
	BEGIN
		Open(a, "/df/ws");
		Ev(a, "e5 20");
		FOR i := 1 TO 30 DO Ev(a, "e1"); Drain(a, 1) END;
		Drain(a, 20);
		a0 := Kernel.AllocCount();
		FOR i := 1 TO 120 DO Ev(a, "e1"); Drain(a, 1) END;
		Drain(a, 20);
		a1 := Kernel.AllocCount();
		UnitAssert.True(WaitView(a, "n=151 ", 2000), "все события дошли");
		UnitAssert.True(a.diffs > 20, "виды шли разницами");
		UnitAssert.EqualInt(0, a1 - a0, "ноль выделений на событие с Diff")
	END TestDiffNoAllocations;

	PROCEDURE TestPage*;
		VAR t0: INTEGER;
	BEGIN
		UnitAssert.True(Connect(a), "клиент");
		SendS(a, "GET /c/ HTTP/1.0" + crlf + "Host: t" + crlf + crlf);
		t0 := 0;
		WHILE (t0 < 300) & (SseFind(a, "</html>", 0) < 0) DO Pump(1); Read(a); INC(t0) END;
		UnitAssert.True(SseFind(a, '<div id="elm">', 0) > 0, "корень");
		UnitAssert.True(SseFind(a, 'B="/c/"', 0) > 0, "префикс в сценарии");
		UnitAssert.True(SseFind(a, "&lt;test>", 0) > 0, "заголовок экранирован");
		UnitAssert.True(SseFind(a, 'getAttribute("data-upload")', 0) > 0, "поле с data-upload отправляет файл само (ADR 0183)");
		UnitAssert.True(SseFind(a, "new FormData", 0) > 0, "файл — частью FormData");
		UnitAssert.True(SseFind(a, '"!"+r.status', 0) > 0, "отказ сервера — событием «!код»")
	END TestPage;

	PROCEDURE TestEventArgs*;
		VAR e: WebElm.Event; s: ARRAY 3 OF SHORTCHAR; v: INTEGER;
	BEGIN
		e.code := 1; e.len := 4; e.arg[0] := ORD("a"); e.arg[1] := S.VAL(BYTE, 0D0H); e.arg[2] := S.VAL(BYTE, 0B6H);
		e.arg[3] := ORD("b");
		e.Str(s); UnitAssert.EqualInt(1, LEN(s$), "знак UTF-8 не режется");
		UnitAssert.EqualInt(8 + 4, e.Used(), "письмо по длине аргумента");
		e.len := 3; e.arg[0] := ORD("-"); e.arg[1] := ORD("4"); e.arg[2] := ORD("2");
		UnitAssert.True(e.Int(v) & (v = -42), "целое");
		e.arg[1] := ORD("x"); UnitAssert.True(~e.Int(v), "не целое")
	END TestEventArgs;

	PROCEDURE TestNoAllocationsPerEvent*;
		(* 240 событий WebSocket и 120 POST + SSE после прогрева: ноль выделений, клиент включён в счёт *)
		VAR i, st: INTEGER; a0, a1: LONGINT; num: ARRAY 24 OF CHAR; ses, tok: ARRAY 16 OF SHORTCHAR; body: ARRAY 48 OF SHORTCHAR;
	BEGIN
		Open(a, "/c/ws"); SseOpen(b, ses, tok);
		UnitAssert.True(Connect(ev), "клиент POST");
		body := ses + " " + tok + " e1";
		FOR i := 1 TO 30 DO Ev(a, "e1"); Ev(a, "e2 abc"); Post(body, st); Drain(a, 1); b.n := 0 END;
		Drain(a, 20); b.n := 0;
		a0 := Kernel.AllocCount();
		FOR i := 1 TO 120 DO Ev(a, "e1"); Ev(a, "e2 abc"); Post(body, st); Drain(a, 1); b.n := 0 END;
		Drain(a, 20);
		a1 := Kernel.AllocCount();
		Strings.IntToString(a1 - a0, num); Console.WriteStr("Elm allocs (360 событий)=" + num); Console.WriteLn;
		UnitAssert.True(WaitView(a, "n=150 ", 2000), "все события дошли");
		UnitAssert.EqualInt(204, st, "POST принят");
		UnitAssert.EqualInt(0, a1 - a0, "ноль выделений на событие")
	END TestNoAllocationsPerEvent;

	(* --- порчи ------------------------------------------------------------------------------------------- *)

	PROCEDURE TestMutNoConflate*;
	BEGIN UnitAssert.True(Red(WebElm.mutNoConflate, ConflateScenario), "вид на каждое событие ловится")
	END TestMutNoConflate;

	PROCEDURE TestMutNoCredit*;
	BEGIN UnitAssert.True(Red(WebElm.mutNoCredit, CreditScenario), "вид без кредита ловится")
	END TestMutNoCredit;

	PROCEDURE TestMutStaleDue*;
	BEGIN UnitAssert.True(Red(WebElm.mutStaleDue, DebounceScenario), "устаревшее Due ловится")
	END TestMutStaleDue;

	PROCEDURE TestMutAnyToken*;
	BEGIN UnitAssert.True(Red(WebElm.mutAnyToken, TokenScenario), "событие с чужим жетоном ловится")
	END TestMutAnyToken;

	PROCEDURE TestMutNoBackpressure*;
	BEGIN UnitAssert.True(Red(WebElm.mutNoBackpressure, BackpressureScenario), "вывод без давления ловится")
	END TestMutNoBackpressure;

	PROCEDURE TestMutDiffByteCut*;
	BEGIN UnitAssert.True(Red(WebElm.mutDiffByteCut, DiffScenario), "разрез знака UTF-8 ловится")
	END TestMutDiffByteCut;

	PROCEDURE TestMutDiffNoBase*;
	BEGIN UnitAssert.True(Red(WebElm.mutDiffNoBase, DiffScenario), "Diff без основы ловится")
	END TestMutDiffNoBase;

BEGIN
	bigLine := "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
END Web_devElm.

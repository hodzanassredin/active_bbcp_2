MODULE ObxWebApp;
(** Мини-веб-приложение на WebChain и WebReply: маршруты с параметрами, группа с цепочкой «журнал + проверка
	заголовка», JSON, HTML и редирект по обратной печати маршрута. Интерфейсы WebChain и WebReply не
	согласованы и могут измениться.

	/                  страница-оглавление (HTML), ссылки напечатаны по маршрутам
	/json              {"message":"Hello, World!"}
	/go/{id:i}         редирект на маршрут "user" с тем же id (обратная печать)
	/api/users/{id:i}  JSON пользователя; группа /api: журнал, затем проверка заголовка X-Token: secret
	/api/greet/{name}  HTML-приветствие (имя из пути экранируется)
	/api/log           последние строки журнала (JSON)

	Запуск: ObxWebApp.Run — слушает 127.0.0.1:8080; пример запроса:
	curl -H 'X-Token: secret' http://127.0.0.1:8080/api/users/7 *)

	IMPORT Console, WebHttp, WebServer, WebReply, WebChain;

	CONST
		maxLog = 8; lineLen = 80;
		token = "secret";

	TYPE
		Index = POINTER TO RECORD (WebChain.Step) END;
		Hello = POINTER TO RECORD (WebChain.Step) END;
		Go = POINTER TO RECORD (WebChain.Step) END;
		User = POINTER TO RECORD (WebChain.Step) END;
		Greet = POINTER TO RECORD (WebChain.Step) END;
		ShowLog = POINTER TO RECORD (WebChain.Step) END;
		Journal = POINTER TO RECORD (WebChain.Step) END;	(* звено: запись строки запроса, статус — в After *)
		Auth = POINTER TO RECORD (WebChain.Step) END;		(* звено: проверка заголовка *)

	VAR
		table: WebChain.Table;
		rUser, rGreet: INTEGER;			(* маршруты, на которые печатаются ссылки *)
		lines: ARRAY maxLog OF ARRAY lineLen OF SHORTCHAR;
		total: LONGINT;					(* строк записано всего *)
		cur: INTEGER;					(* слот строки текущего запроса *)

	(* --- журнал -------------------------------------------------------------------------------- *)

	PROCEDURE Append (VAR s: ARRAY OF SHORTCHAR; VAR n: INTEGER; IN t: ARRAY OF SHORTCHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (t[i] # 0X) & (n < LEN(s) - 1) DO s[n] := t[i]; INC(n); INC(i) END;
		s[n] := 0X
	END Append;

	PROCEDURE AppendInt (VAR s: ARRAY OF SHORTCHAR; VAR n: INTEGER; v: INTEGER);
		VAR t: ARRAY 12 OF SHORTCHAR; i: INTEGER;
	BEGIN
		i := 0;
		REPEAT t[i] := SHORT(CHR(48 + v MOD 10)); v := v DIV 10; INC(i) UNTIL v = 0;
		WHILE (i > 0) & (n < LEN(s) - 1) DO DEC(i); s[n] := t[i]; INC(n) END;
		s[n] := 0X
	END AppendInt;

	PROCEDURE (s: Journal) Run* (VAR c: WebChain.Ctx): INTEGER;
		VAR n, i, k: INTEGER; w: WebServer.Work;
	BEGIN
		cur := SHORT(total MOD maxLog); INC(total);
		n := 0; lines[cur][0] := 0X;
		CASE c.Method() OF
		| WebHttp.mGet: Append(lines[cur], n, "GET ")
		| WebHttp.mPost: Append(lines[cur], n, "POST ")
		ELSE Append(lines[cur], n, "? ") END;
		w := c.conn.w; k := w.req.pathLen;
		FOR i := 0 TO k - 1 DO
			IF n < lineLen - 12 THEN lines[cur][n] := SHORT(CHR(w.in[c.PathStart() + i] MOD 256)); INC(n) END
		END;
		lines[cur][n] := 0X;
		RETURN WebChain.next
	END Run;

	PROCEDURE (s: Journal) After* (VAR c: WebChain.Ctx);
		VAR n: INTEGER;
	BEGIN
		n := LEN(lines[cur]$);
		Append(lines[cur], n, " "); AppendInt(lines[cur], n, c.rep.status)
	END After;

	PROCEDURE (s: Auth) Run* (VAR c: WebChain.Ctx): INTEGER;
	BEGIN
		IF c.HeaderIs("X-Token", token) THEN RETURN WebChain.next END;
		c.rep.Text(401, "Unauthorized");
		RETURN WebChain.done
	END Run;

	(* --- обработчики ----------------------------------------------------------------------------- *)

	PROCEDURE (s: Index) Run* (VAR c: WebChain.Ctx): INTEGER;
		VAR h: WebReply.Html; a: WebChain.Args; url: ARRAY 64 OF SHORTCHAR; res: INTEGER;
	BEGIN
		c.rep.StartHtml(200, h);
		h.Open("html"); h.Open("body"); h.Open("h1"); h.Text("ObxWebApp"); h.Close;
		h.Open("ul");
		h.Open("li"); h.Open("a"); h.Attr("href", "/json"); h.Text("/json"); h.Close; h.Close;
		a.Reset; a.Int(7); c.Print(rUser, a, url, res);
		h.Open("li"); h.Open("a"); h.Attr("href", url); h.Text(url); h.Close; h.Text(" (X-Token: secret)"); h.Close;
		a.Reset; a.Str("Ann & Bob"); c.Print(rGreet, a, url, res);
		h.Open("li"); h.Open("a"); h.Attr("href", url); h.Text(url); h.Close; h.Text(" (X-Token: secret)"); h.Close;
		h.Open("li"); h.Open("a"); h.Attr("href", "/go/3"); h.Text("/go/3"); h.Close; h.Text(" (redirect)"); h.Close;
		h.CloseAll;
		RETURN WebChain.done
	END Run;

	PROCEDURE (s: Hello) Run* (VAR c: WebChain.Ctx): INTEGER;
		VAR j: WebReply.Json;
	BEGIN
		c.rep.StartJson(200, j);
		j.BeginObj; j.Key("message"); j.Str("Hello, World!"); j.EndObj;
		RETURN WebChain.done
	END Run;

	PROCEDURE (s: Go) Run* (VAR c: WebChain.Ctx): INTEGER;
		VAR a: WebChain.Args; v: LONGINT; url: ARRAY 64 OF SHORTCHAR; res: INTEGER;
	BEGIN
		IF ~c.Int(0, v) THEN RETURN WebChain.skip END;
		a.Reset; a.Int(v);
		c.Print(rUser, a, url, res);
		c.rep.Redirect(302, url);
		RETURN WebChain.done
	END Run;

	PROCEDURE (s: User) Run* (VAR c: WebChain.Ctx): INTEGER;
		VAR j: WebReply.Json; v: LONGINT;
	BEGIN
		IF ~c.Int(0, v) THEN RETURN WebChain.skip END;
		c.rep.StartJson(200, j);
		j.BeginObj; j.Key("id"); j.Int(v); j.Key("name"); j.Str("user"); j.EndObj;
		RETURN WebChain.done
	END Run;

	PROCEDURE (s: Greet) Run* (VAR c: WebChain.Ctx): INTEGER;
		VAR h: WebReply.Html; name: ARRAY 64 OF SHORTCHAR; ok: BOOLEAN;
	BEGIN
		ok := c.Str(0, name);	(* %XX раскодирован; Text экранирует *)
		c.rep.StartHtml(200, h);
		h.Open("h1"); h.Text("Hello, "); h.Text(name); h.Close;
		RETURN WebChain.done
	END Run;

	PROCEDURE (s: ShowLog) Run* (VAR c: WebChain.Ctx): INTEGER;
		VAR j: WebReply.Json; i: LONGINT;
	BEGIN
		c.rep.StartJson(200, j);
		j.BeginArr;
		i := total - maxLog; IF i < 0 THEN i := 0 END;
		WHILE i < total DO j.Str(lines[i MOD maxLog]); INC(i) END;
		j.EndArr;
		RETURN WebChain.done
	END Run;

	(* --- сборка --------------------------------------------------------------------------------- *)

	PROCEDURE NewIndex (): Index;
		VAR k: Index;
	BEGIN NEW(k); RETURN k
	END NewIndex;

	PROCEDURE NewHello (): Hello;
		VAR k: Hello;
	BEGIN NEW(k); RETURN k
	END NewHello;

	PROCEDURE NewGo (): Go;
		VAR k: Go;
	BEGIN NEW(k); RETURN k
	END NewGo;

	PROCEDURE NewUser (): User;
		VAR k: User;
	BEGIN NEW(k); RETURN k
	END NewUser;

	PROCEDURE NewGreet (): Greet;
		VAR k: Greet;
	BEGIN NEW(k); RETURN k
	END NewGreet;

	PROCEDURE NewShowLog (): ShowLog;
		VAR k: ShowLog;
	BEGIN NEW(k); RETURN k
	END NewShowLog;

	PROCEDURE Build* (srv: WebServer.Server): WebChain.Table;
		(** Таблица маршрутов приложения, подключённая к серверу srv. *)
		VAR none, pipe: WebChain.Chain; j: Journal; a: Auth; g, r, res: INTEGER;
	BEGIN
		table := WebChain.NewTable();
		total := 0; cur := 0;
		none.Init;
		table.Add(WebChain.root, {WebHttp.mGet}, "/", "index", none, NewIndex(), r, res); ASSERT(res = WebChain.ok, 100);
		table.Add(WebChain.root, {WebHttp.mGet}, "/json", "json", none, NewHello(), r, res); ASSERT(res = WebChain.ok, 101);
		table.Add(WebChain.root, {WebHttp.mGet}, "/go/{id:i}", "go", none, NewGo(), r, res); ASSERT(res = WebChain.ok, 102);
		(* группа /api: журнал, затем проверка заголовка; звенья группы идут раньше звеньев маршрута *)
		NEW(j); NEW(a);
		pipe.Init; pipe.Add(j, res); pipe.Add(a, res);
		table.Group("/api", pipe, g, res); ASSERT(res = WebChain.ok, 103);
		table.Add(g, {WebHttp.mGet}, "/users/{id:i}", "user", none, NewUser(), rUser, res); ASSERT(res = WebChain.ok, 104);
		table.Add(g, {WebHttp.mGet}, "/greet/{name}", "greet", none, NewGreet(), rGreet, res); ASSERT(res = WebChain.ok, 105);
		table.Add(g, {WebHttp.mGet}, "/log", "log", none, NewShowLog(), r, res); ASSERT(res = WebChain.ok, 106);
		WebChain.Mount(srv, "/", table);
		RETURN table
	END Build;

	PROCEDURE Run*;
		VAR srv: WebServer.Server; t: WebChain.Table;
	BEGIN
		srv := WebServer.NewServer();
		t := Build(srv);
		IF srv.Listen("127.0.0.1:8080") THEN Console.WriteStr("ObxWebApp: http://127.0.0.1:8080/"); Console.WriteLn
		ELSE Console.WriteStr("ObxWebApp: порт 8080 занят"); Console.WriteLn END
	END Run;

END ObxWebApp.

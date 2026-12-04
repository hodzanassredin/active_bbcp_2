MODULE ObxWebElm;
(** Пример WebElm (ADR 0099): счётчик и список задач — модель, сообщение, обновление, вид на сессию-актор ActorV.
	Каждая вкладка браузера — своя сессия (свой актор, своя модель); кнопки и поля шлют события по WebSocket
	(или по SSE + POST: /elm/?t=sse), сервер отвечает видом целиком.

	События: «+»/«−» — счётчик; форма — новая задача (текст из поля); флажок — сделано/не сделано (data-arg —
	номер задачи); «×» — удалить; «Убрать сделанные»; фильтр «все / активные / сделанные». Поле поиска ищет по
	задачам с Debounce: модель запоминает текст сразу, а фильтрует по сроку Due (300 мс тишины).

	Запуск: ObxWebElm.Run — слушает 127.0.0.1:8080, страница http://127.0.0.1:8080/elm/; ActorV.Attach ставит
	исполнитель в главный цикл. *)

	IMPORT Console, ActorV, WebServer, WebReply, WebElm;

	CONST
		maxItems* = 32; textLen = 80;
		(* коды событий *)
		inc* = 1; dec* = 2; add* = 3; toggle* = 4; remove* = 5; clear* = 6; filter* = 7; search* = 8;
		fAll = 0; fActive = 1; fDone = 2;

	TYPE
		Item = RECORD done: BOOLEAN; text: ARRAY textLen OF SHORTCHAR END;

		Todo = RECORD (WebElm.Model)
			count: INTEGER;			(* счётчик *)
			n: INTEGER;				(* задач *)
			items: ARRAY maxItems OF Item;
			show: INTEGER;			(* фильтр fAll .. fDone *)
			typed, query: ARRAY textLen OF SHORTCHAR	(* поиск: набранное и применённое (после Debounce) *)
		END;

	VAR
		app-: WebElm.App;
		sample: Todo;

	PROCEDURE Has (IN s, sub: ARRAY OF SHORTCHAR): BOOLEAN;
		(* sub входит в s (байты, с учётом регистра) *)
		VAR i, j: INTEGER;
	BEGIN
		IF sub = "" THEN RETURN TRUE END;
		i := 0;
		WHILE s[i] # 0X DO
			j := 0; WHILE (sub[j] # 0X) & (s[i + j] = sub[j]) DO INC(j) END;
			IF sub[j] = 0X THEN RETURN TRUE END;
			INC(i)
		END;
		RETURN FALSE
	END Has;

	PROCEDURE (VAR t: Todo) Start (IN self: ActorV.Ref);
	BEGIN
		t.count := 0; t.n := 0; t.show := fAll; t.typed := ""; t.query := ""
	END Start;

	PROCEDURE (VAR t: Todo) Update (IN self: ActorV.Ref; IN m: ActorV.Msg): BOOLEAN;
		VAR k, i: INTEGER;
	BEGIN
		WITH m: WebElm.Event DO
			CASE m.code OF
			| inc: INC(t.count)
			| dec: DEC(t.count)
			| add:
				IF (m.len = 0) OR (t.n = maxItems) THEN RETURN FALSE END;
				m.Str(t.items[t.n].text); t.items[t.n].done := FALSE; INC(t.n)
			| toggle: IF ~m.Int(k) OR (k < 0) OR (k >= t.n) THEN RETURN FALSE END; t.items[k].done := ~t.items[k].done
			| remove:
				IF ~m.Int(k) OR (k < 0) OR (k >= t.n) THEN RETURN FALSE END;
				FOR i := k TO t.n - 2 DO t.items[i] := t.items[i + 1] END; DEC(t.n)
			| clear:
				k := 0;
				FOR i := 0 TO t.n - 1 DO IF ~t.items[i].done THEN t.items[k] := t.items[i]; INC(k) END END;
				t.n := k
			| filter: IF ~m.Int(k) OR (k < fAll) OR (k > fDone) THEN RETURN FALSE END; t.show := k
			| search: m.Str(t.typed); t.Debounce(self, 0, 300); RETURN FALSE	(* вид — по сроку *)
			ELSE RETURN FALSE
			END
		| m: WebElm.Due DO t.query := t.typed$
		ELSE RETURN FALSE
		END;
		RETURN TRUE
	END Update;

	PROCEDURE Button (VAR h: WebReply.Html; code, arg: INTEGER; IN label: ARRAY OF SHORTCHAR);
	BEGIN
		h.Open("button"); h.AttrInt("data-click", code); IF arg >= 0 THEN h.AttrInt("data-arg", arg) END;
		h.Text(label); h.Close
	END Button;

	PROCEDURE (VAR t: Todo) View (VAR h: WebReply.Html);
		VAR i, left: INTEGER;
	BEGIN
		h.Open("h2"); h.Text("Counter"); h.Close;
		h.Open("p");
		Button(h, dec, -1, "-"); h.Open("b"); h.Attr("id", "count"); h.Int(t.count); h.Close; Button(h, inc, -1, "+");
		h.Close;
		h.Open("h2"); h.Text("Todo"); h.Close;
		h.Open("form"); h.AttrInt("data-submit", add);
		h.Leaf("input"); h.Attr("id", "new"); h.Attr("placeholder", "what to do"); h.Attr("autocomplete", "off");
		h.Close;
		h.Open("p");
		h.Leaf("input"); h.Attr("id", "q"); h.Attr("placeholder", "search"); h.AttrInt("data-input", search);
		h.Attr("value", t.typed);
		h.Raw(" "); Button(h, filter, fAll, "all"); Button(h, filter, fActive, "active"); Button(h, filter, fDone, "done");
		h.Close;
		h.Open("ul"); left := 0;
		FOR i := 0 TO t.n - 1 DO
			IF ~t.items[i].done THEN INC(left) END;
			IF ((t.show = fAll) OR ((t.show = fActive) = ~t.items[i].done)) & Has(t.items[i].text, t.query) THEN
				h.Open("li");
				h.Leaf("input"); h.Attr("type", "checkbox"); h.AttrInt("data-change", toggle); h.AttrInt("data-arg", i);
				IF t.items[i].done THEN h.Attr("checked", "") END;
				h.Raw(" ");
				IF t.items[i].done THEN h.Open("s"); h.Text(t.items[i].text); h.Close ELSE h.Text(t.items[i].text) END;
				h.Raw(" "); Button(h, remove, i, "x");
				h.Close
			END
		END;
		h.Close;
		h.Open("p"); h.Attr("id", "left"); h.Int(left); h.Text(" left "); Button(h, clear, -1, "clear done"); h.Close
	END View;

	PROCEDURE Build* (srv: WebServer.Server): WebElm.App;
		(** Приложение под /elm/ на сервере srv. *)
	BEGIN
		app := WebElm.NewApp(sample, "ObxWebElm");
		WebElm.Mount(srv, "/elm/", app);
		RETURN app
	END Build;

	PROCEDURE Run*;
		VAR srv: WebServer.Server; a: WebElm.App;
	BEGIN
		srv := WebServer.NewServer();
		a := Build(srv);
		ActorV.Attach;
		IF srv.Listen("127.0.0.1:8080") THEN Console.WriteStr("ObxWebElm: http://127.0.0.1:8080/elm/"); Console.WriteLn
		ELSE Console.WriteStr("ObxWebElm: порт 8080 занят"); Console.WriteLn END
	END Run;

END ObxWebElm.

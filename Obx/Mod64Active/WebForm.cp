MODULE ObxWebForm;
(** Пример WebForm (ADR 0101): форма регистрации на WebElm. Описание формы (поля, проверки, зависимости, условная
	группа) — один раз при старте модуля и отдельно от вида; вид рисует WebForm.State.Render; ввод приходит событиями
	WebElm; ошибки — по полям; отправка — целиком.

	Поля: имя (2..24 знака; «admin» занято — ошибка, которую знает только актор), почта, возраст (18..120), пароль
	(от 8 знаков) и его повтор (зависит от пароля: изменили пароль — повтор перепроверен), тип учётной записи
	(частная / компания), группа «компания» — название и ИНН (видны только при типе «компания»), согласие.

	Запуск: ObxWebForm.Run — слушает 127.0.0.1:8080, страница http://127.0.0.1:8080/reg/. *)

	IMPORT Console, ActorV, WebServer, WebReply, WebElm, WebForm;

	CONST
		base* = 100;		(** первый код событий формы *)
		fName* = 0; fEmail* = 1; fAge* = 2; fPass* = 3; fPass2* = 4; fType* = 5; fCompany* = 6; fTaxId* = 7; fTerms* = 8;
		tPrivate* = 0; tCompany* = 1;
		cReset = 1;

	TYPE
		Reg = RECORD (WebElm.Model)
			fs: WebForm.State;
			sent, taken: INTEGER	(** принятых форм; отказов «имя занято» *)
		END;

	VAR
		app-: WebElm.App;
		form-: WebForm.Form;
		sample: Reg;

	PROCEDURE Describe;
		VAR i: INTEGER;
	BEGIN
		form.Init(base, "Register");
		form.Add("name", "Name", WebForm.text, i); form.Required(i); form.MinLen(i, 2); form.MaxLen(i, 24);
		form.Add("email", "Email", WebForm.text, i); form.Required(i); form.Email(i);
		form.Add("age", "Age", WebForm.int, i); form.Required(i); form.Range(i, 18, 120);
		form.Add("pass", "Password", WebForm.password, i); form.Required(i); form.MinLen(i, 8);
		form.Add("pass2", "Repeat password", WebForm.password, i); form.Same(i, fPass);
		form.Add("type", "Account", WebForm.select, i); form.Required(i);
		form.Option(i, "private"); form.Option(i, "company");
		form.Add("company", "Company", WebForm.text, i); form.Required(i);
		form.Add("taxid", "Tax id", WebForm.int, i); form.Required(i);
		form.Group(fCompany, fTaxId, fType, WebForm.eq, tCompany);
		form.Add("terms", "I accept the terms", WebForm.check, i); form.MustCheck(i)
	END Describe;

	PROCEDURE (VAR r: Reg) Start (IN self: ActorV.Ref);
	BEGIN
		r.fs.Init(form); r.sent := 0; r.taken := 0
	END Start;

	PROCEDURE (VAR r: Reg) Update (IN self: ActorV.Ref; IN m: ActorV.Msg): BOOLEAN;
		VAR name: ARRAY WebForm.valLen OF SHORTCHAR;
	BEGIN
		WITH m: WebElm.Event DO
			IF m.code = cReset THEN r.fs.Init(form); RETURN TRUE END;
			CASE r.fs.Handle(form, m) OF
			| WebForm.hNone: RETURN FALSE
			| WebForm.hSubmit:
				IF r.fs.accepted THEN
					r.fs.Str(fName, name);
					IF name = "admin" THEN r.fs.SetError(form, fName, WebForm.errExternal); INC(r.taken)
					ELSE INC(r.sent) END
				END
			ELSE
			END;
			RETURN TRUE
		ELSE RETURN FALSE
		END
	END Update;

	PROCEDURE (VAR r: Reg) View (VAR h: WebReply.Html);
		VAR name: ARRAY WebForm.valLen OF SHORTCHAR;
	BEGIN
		h.Open("h2"); h.Text("Registration"); h.Close;
		r.fs.Render(form, h);
		IF r.fs.accepted THEN
			r.fs.Str(fName, name);
			h.Open("p"); h.Attr("id", "welcome"); h.Text("Welcome, "); h.Text(name); h.Text("! sent="); h.Int(r.sent); h.Close;
			h.Open("button"); h.AttrInt("data-click", cReset); h.Text("new form"); h.Close
		END
	END View;

	PROCEDURE Build* (srv: WebServer.Server): WebElm.App;
		(** Приложение под /reg/ на сервере srv. *)
	BEGIN
		app := WebElm.NewApp(sample, "ObxWebForm");
		WebElm.Mount(srv, "/reg/", app);
		RETURN app
	END Build;

	PROCEDURE Run*;
		VAR srv: WebServer.Server; a: WebElm.App;
	BEGIN
		srv := WebServer.NewServer();
		a := Build(srv);
		ActorV.Attach;
		IF srv.Listen("127.0.0.1:8080") THEN Console.WriteStr("ObxWebForm: http://127.0.0.1:8080/reg/"); Console.WriteLn
		ELSE Console.WriteStr("ObxWebForm: порт 8080 занят"); Console.WriteLn END
	END Run;

BEGIN
	Describe
END ObxWebForm.

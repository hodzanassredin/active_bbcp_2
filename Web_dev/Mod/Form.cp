MODULE Web_devForm;
(** WebForm (ADR 0101): описание формы отдельно от вида; проверки полей; зависимости по индексам (повтор пароля);
	условная группа полей; отправка целиком; внешняя ошибка актора; вид и JSON из одного описания; ноль выделений на
	событие. Порчи WebForm.mutations краснеют (Red): пропуск проверки при вводе, при отправке, потеря зависимости,
	зависимость не в ту сторону, проверка скрытых полей. Модуль не открывает сокетов — события строятся напрямую; путь
	«браузер → WebElm → форма» проверяет Obx_devWebForm. *)

	IMPORT S := SYSTEM, Kernel, Console, Strings, ActorV, WebReply, WebElm, WebForm, UnitAssert;

	CONST
		base = 10;
		fName = 0; fEmail = 1; fAge = 2; fPass = 3; fPass2 = 4; fType = 5; fCompany = 6; fTerms = 7;

	VAR
		form: WebForm.Form;
		body: WebReply.Body;

	PROCEDURE Build;
		VAR i: INTEGER;
	BEGIN
		form.Init(base, "Send");
		form.Add("name", "Name", WebForm.text, i); form.Required(i); form.MinLen(i, 2); form.MaxLen(i, 8);
		form.Add("email", "Email", WebForm.text, i); form.Required(i); form.Email(i);
		form.Add("age", "Age", WebForm.int, i); form.Range(i, 18, 120);
		form.Add("pass", "Password", WebForm.password, i); form.Required(i); form.MinLen(i, 6);
		form.Add("pass2", "Repeat", WebForm.password, i); form.Same(i, fPass);
		form.Add("type", "Type", WebForm.select, i); form.Required(i); form.Option(i, "private"); form.Option(i, "firm");
		form.Add("company", "Company", WebForm.text, i); form.Required(i); form.ShowWhen(i, fType, WebForm.eq, 1);
		form.Add("terms", "Terms <ok>", WebForm.check, i); form.MustCheck(i)
	END Build;

	PROCEDURE Fill (VAR s: WebForm.State);
		(* все обязательные поля верно; тип «частный» *)
	BEGIN
		s.Set(form, fName, "anna"); s.Set(form, fEmail, "a@b.cd"); s.Set(form, fAge, "30");
		s.Set(form, fPass, "secret1"); s.Set(form, fPass2, "secret1"); s.Set(form, fType, "0"); s.Set(form, fTerms, "1")
	END Fill;

	PROCEDURE Ev (code: INTEGER; IN a: ARRAY OF SHORTCHAR; OUT e: WebElm.Event);
		VAR n, i: INTEGER;
	BEGIN
		n := 0; WHILE a[n] # 0X DO INC(n) END;
		e.code := code; e.len := n;
		FOR i := 0 TO n - 1 DO e.arg[i] := S.VAL(BYTE, ORD(a[i])) END
	END Ev;

	(* --- сценарии --------------------------------------------------------------------------------------- *)

	PROCEDURE RulesScenario;
		VAR s: WebForm.State; u: ARRAY 4 OF SHORTCHAR;
	BEGIN
		s.Init(form);
		UnitAssert.True(~s.valid, "пустая форма не верна");
		UnitAssert.EqualInt(WebForm.errRequired, s.err[fName], "имя обязательно");
		UnitAssert.True(~s.Shown(fName), "ошибка нетронутого поля не видна");
		s.Set(form, fName, "a"); UnitAssert.EqualInt(WebForm.errShort, s.err[fName], "короткое имя");
		UnitAssert.True(s.Shown(fName), "тронутое — видна");
		s.Set(form, fName, "abcdefghi"); UnitAssert.EqualInt(WebForm.errLong, s.err[fName], "длинное имя");
		s.Set(form, fName, "ab"); UnitAssert.EqualInt(WebForm.ok, s.err[fName], "имя верно");
		u[0] := 0D0X; u[1] := 090X; u[2] := 0X;	(* «А»: два байта, один знак *)
		s.Set(form, fName, u); UnitAssert.EqualInt(WebForm.errShort, s.err[fName], "длина — в знаках, не в байтах");
		s.Set(form, fEmail, "bad"); UnitAssert.EqualInt(WebForm.errEmail, s.err[fEmail], "почта без @");
		s.Set(form, fEmail, "a@b"); UnitAssert.EqualInt(WebForm.errEmail, s.err[fEmail], "почта без точки");
		s.Set(form, fEmail, "a@b.c d"); UnitAssert.EqualInt(WebForm.errEmail, s.err[fEmail], "пробел");
		s.Set(form, fEmail, "a@b.cd"); UnitAssert.EqualInt(WebForm.ok, s.err[fEmail], "почта верна");
		s.Set(form, fAge, "x1"); UnitAssert.EqualInt(WebForm.errNotInt, s.err[fAge], "не число");
		s.Set(form, fAge, "17"); UnitAssert.EqualInt(WebForm.errRange, s.err[fAge], "мало");
		s.Set(form, fAge, "121"); UnitAssert.EqualInt(WebForm.errRange, s.err[fAge], "много");
		s.Set(form, fAge, "30"); UnitAssert.EqualInt(WebForm.ok, s.err[fAge], "возраст верен");
		s.Set(form, fAge, ""); UnitAssert.EqualInt(WebForm.ok, s.err[fAge], "пустой возраст не обязателен");
		s.Set(form, fType, "7"); UnitAssert.EqualInt(WebForm.errRequired, s.err[fType], "нет такого варианта");
		s.Set(form, fType, "1"); UnitAssert.EqualInt(1, s.Int(fType), "вариант выбран");
		s.Set(form, fTerms, "0"); UnitAssert.EqualInt(WebForm.errMust, s.err[fTerms], "согласие обязательно");
		s.Set(form, fTerms, "1"); UnitAssert.EqualInt(WebForm.ok, s.err[fTerms], "согласие дано")
	END RulesScenario;

	PROCEDURE NoCheckScenario;
		(* ввод обязан обновить ошибку поля; без проверки она остаётся от прошлого значения *)
		VAR s: WebForm.State;
	BEGIN
		s.Init(form);
		s.Set(form, fEmail, "bad");
		UnitAssert.EqualInt(WebForm.errEmail, s.err[fEmail], "ввод проверен")
	END NoCheckScenario;

	PROCEDURE DepScenario;
		(* повтор пароля зависит от пароля: правка пароля перепроверяет повтор *)
		VAR s: WebForm.State;
	BEGIN
		s.Init(form); Fill(s);
		UnitAssert.EqualInt(WebForm.ok, s.err[fPass2], "повтор верен");
		s.Set(form, fPass, "another1");
		UnitAssert.EqualInt(WebForm.errSame, s.err[fPass2], "пароль изменён — повтор расходится");
		UnitAssert.True(fPass2 IN s.bad, "и в множестве ошибок");
		s.Set(form, fPass2, "another1");
		UnitAssert.EqualInt(WebForm.ok, s.err[fPass2], "повтор снова верен");
		UnitAssert.EqualInt(WebForm.ok, s.err[fPass], "пароль не тронут зависимостью")
	END DepScenario;

	PROCEDURE GroupScenario;
		(* поле «company» видно при типе «firm»; скрытое не проверяется и не блокирует отправку *)
		VAR s: WebForm.State;
	BEGIN
		s.Init(form); Fill(s);
		UnitAssert.True(~(fCompany IN s.vis), "группа скрыта, пока тип не выбран «firm»");
		UnitAssert.True(s.Submit(form), "скрытое обязательное поле не мешает");
		s.Set(form, fType, "1");
		UnitAssert.True(fCompany IN s.vis, "группа открылась");
		UnitAssert.EqualInt(WebForm.errRequired, s.err[fCompany], "открытое поле проверено сразу");
		UnitAssert.True(~s.accepted, "правка сняла признак «принято»");
		UnitAssert.True(~s.Submit(form), "открытое пустое поле блокирует");
		s.Set(form, fCompany, "Acme");
		UnitAssert.True(s.Submit(form), "заполнено — принято");
		s.Set(form, fType, "0");
		UnitAssert.True(~(fCompany IN s.vis) & (s.err[fCompany] = WebForm.ok), "группа закрылась, ошибка снята")
	END GroupScenario;

	PROCEDURE GateScenario;
		(* отправка пустой формы отвергается; ошибки становятся видны; верной — принимается *)
		VAR s: WebForm.State;
	BEGIN
		s.Init(form);
		UnitAssert.True(~s.Submit(form), "пустая форма не принята");
		UnitAssert.EqualInt(1, s.rejects, "отказ посчитан");
		UnitAssert.True(s.Shown(fName) & s.Shown(fEmail), "после отправки ошибки видны");
		Fill(s);
		UnitAssert.True(s.Submit(form), "верная форма принята");
		UnitAssert.EqualInt(1, s.submits, "приём посчитан")
	END GateScenario;

	PROCEDURE Scenarios;
	BEGIN
		RulesScenario; DepScenario; GroupScenario; GateScenario; NoCheckScenario
	END Scenarios;

	PROCEDURE Red (m: INTEGER; sc: PROCEDURE): BOOLEAN;
		(* сценарий при порче m обязан дать провал *)
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		WebForm.mutations := {m};
		sc;
		WebForm.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		RETURN red
	END Red;

	(* --- тесты ------------------------------------------------------------------------------------------- *)

	PROCEDURE Setup*;
	BEGIN
		WebForm.mutations := {}; Build
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		WebForm.mutations := {}
	END Teardown;

	PROCEDURE TestRules*;
	BEGIN RulesScenario
	END TestRules;

	PROCEDURE TestDependency*;
	BEGIN DepScenario
	END TestDependency;

	PROCEDURE TestGroup*;
	BEGIN GroupScenario
	END TestGroup;

	PROCEDURE TestSubmitGate*;
	BEGIN GateScenario
	END TestSubmitGate;

	PROCEDURE TestExternalError*;
		VAR s: WebForm.State;
	BEGIN
		s.Init(form); Fill(s);
		UnitAssert.True(s.Submit(form), "принято");
		s.SetError(form, fName, WebForm.errExternal);
		UnitAssert.EqualInt(WebForm.errExternal, s.err[fName], "внешняя ошибка");
		UnitAssert.True(~s.valid & ~s.accepted, "форма не верна");
		UnitAssert.True(~s.Submit(form), "внешняя ошибка держит отправку");
		s.Set(form, fName, "anna2");
		UnitAssert.EqualInt(WebForm.ok, s.err[fName], "ввод снимает внешнюю ошибку");
		UnitAssert.True(s.Submit(form), "принято снова")
	END TestExternalError;

	PROCEDURE TestHandle*;
		(* события WebElm: ввод в поле, отправка, чужой код *)
		VAR s: WebForm.State; e: WebElm.Event; v: ARRAY 16 OF SHORTCHAR;
	BEGIN
		s.Init(form);
		Ev(base + fName, "bob", e); UnitAssert.EqualInt(WebForm.hEdit, s.Handle(form, e), "ввод");
		s.Str(fName, v); UnitAssert.True(v = "bob", "значение записано");
		Ev(base + fTerms, "1", e); UnitAssert.EqualInt(WebForm.hEdit, s.Handle(form, e), "флажок");
		UnitAssert.True(s.Checked(fTerms), "флажок отмечен");
		Ev(base + WebForm.maxField, "", e); UnitAssert.EqualInt(WebForm.hSubmit, s.Handle(form, e), "отправка");
		UnitAssert.True(~s.accepted & s.submitted, "пустая форма отвергнута");
		Ev(base - 1, "x", e); UnitAssert.EqualInt(WebForm.hNone, s.Handle(form, e), "код ниже формы");
		Ev(base + 20, "x", e); UnitAssert.EqualInt(WebForm.hNone, s.Handle(form, e), "поля с таким номером нет");
		Ev(base + WebForm.maxField + 1, "x", e); UnitAssert.EqualInt(WebForm.hNone, s.Handle(form, e), "код выше формы")
	END TestHandle;

	PROCEDURE TestRender*;
		VAR s: WebForm.State; h: WebReply.Html; j: WebReply.Json;
	BEGIN
		s.Init(form); body.Reset(); h.Init(body); s.Render(form, h); h.CloseAll;
		UnitAssert.True(~h.bad, "разметка закрыта");
		UnitAssert.True(body.Find('<form data-submit="42" data-arg="">') = 0, "форма отправляется целиком, пустой аргумент");
		UnitAssert.True((body.Find('id="f-name"') > 0) & (body.Find('data-input="10"') > 0), "поле имени");
		UnitAssert.True(body.Find('id="f-company"') < 0, "скрытая группа не нарисована");
		UnitAssert.True(body.Find('class="err"') < 0, "нетронутые поля без ошибок");
		UnitAssert.True(body.Find("Terms &lt;ok&gt;") > 0, "подпись экранирована");
		s.Set(form, fName, "<"); s.Set(form, fType, "1");
		body.Reset(); h.Init(body); s.Render(form, h); h.CloseAll;
		UnitAssert.True(body.Find('value="&lt;"') > 0, "значение в атрибуте экранировано");
		UnitAssert.True(body.Find('id="e-name">at least 2 characters') > 0, "ошибка имени показана с числом из MinLen");
		UnitAssert.True(body.Find('id="f-company"') > 0, "группа открылась");
		UnitAssert.True(body.Find('<option value="1" selected="">firm') > 0, "вариант выбран");
		UnitAssert.True(body.Find('id="e-email"') < 0, "ошибка нетронутого поля не показана");
		UnitAssert.True(body.Find('id="form-bad"') < 0, "итога отказа до отправки нет");
		Fill(s); s.Set(form, fType, "1"); s.Set(form, fCompany, "A&B");
		UnitAssert.True(s.Submit(form), "принято");
		body.Reset(); h.Init(body); s.Render(form, h); h.CloseAll;
		UnitAssert.True(body.Find('id="form-ok"') > 0, "итог приёма");
		body.Reset(); j.Init(body); s.WriteJson(form, j);
		UnitAssert.True(body.Is('{"name":"anna","email":"a@b.cd","age":30,"pass":"secret1","pass2":"secret1","type":"firm","company":"A&B","terms":true}'), "JSON из той же формы");
		s.Set(form, fType, "0"); s.Set(form, fAge, "");
		body.Reset(); j.Init(body); s.WriteJson(form, j);
		UnitAssert.True((body.Find('"age":null') > 0) & (body.Find("company") < 0), "пустое — null; скрытое не пишется")
	END TestRender;

	PROCEDURE TestNoAllocationsPerEvent*;
		(* 2000 событий формы (ввод, зависимость, группа, отправка, вид, JSON) после прогрева — ни одного выделения *)
		VAR s: WebForm.State; e: WebElm.Event; h: WebReply.Html; j: WebReply.Json; i: INTEGER; a0, a1: LONGINT;
			num: ARRAY 24 OF CHAR;

		PROCEDURE Round;
		BEGIN
			Ev(base + fName, "anna", e); IF s.Handle(form, e) = 0 THEN END;
			Ev(base + fPass, "secret1", e); IF s.Handle(form, e) = 0 THEN END;
			Ev(base + fPass2, "secret2", e); IF s.Handle(form, e) = 0 THEN END;
			Ev(base + fType, "1", e); IF s.Handle(form, e) = 0 THEN END;
			Ev(base + fCompany, "A<B", e); IF s.Handle(form, e) = 0 THEN END;
			Ev(base + fType, "0", e); IF s.Handle(form, e) = 0 THEN END;
			Ev(base + WebForm.maxField, "", e); IF s.Handle(form, e) = 0 THEN END;
			body.Reset(); h.Init(body); s.Render(form, h); h.CloseAll;
			body.Reset(); j.Init(body); s.WriteJson(form, j)
		END Round;

	BEGIN
		s.Init(form);
		FOR i := 1 TO 50 DO Round END;
		a0 := Kernel.AllocCount();
		FOR i := 1 TO 250 DO Round END;
		a1 := Kernel.AllocCount();
		Strings.IntToString(a1 - a0, num); Console.WriteStr("Form allocs (2250 событий)=" + num); Console.WriteLn;
		UnitAssert.EqualInt(0, a1 - a0, "ноль выделений на событие формы")
	END TestNoAllocationsPerEvent;

	(* --- порчи ------------------------------------------------------------------------------------------- *)

	PROCEDURE TestMutNoCheck*;
	BEGIN UnitAssert.True(Red(WebForm.mutNoCheck, NoCheckScenario), "пропуск проверки при вводе ловится")
	END TestMutNoCheck;

	PROCEDURE TestMutNoDep*;
	BEGIN UnitAssert.True(Red(WebForm.mutNoDep, DepScenario), "потеря зависимости ловится")
	END TestMutNoDep;

	PROCEDURE TestMutWrongDep*;
	BEGIN UnitAssert.True(Red(WebForm.mutWrongDep, DepScenario), "зависимость не в ту сторону ловится")
	END TestMutWrongDep;

	PROCEDURE TestMutNoGate*;
	BEGIN UnitAssert.True(Red(WebForm.mutNoGate, GateScenario), "приём формы с ошибками ловится")
	END TestMutNoGate;

	PROCEDURE TestMutHiddenChecked*;
	BEGIN UnitAssert.True(Red(WebForm.mutHiddenChecked, GroupScenario), "проверка скрытого поля ловится")
	END TestMutHiddenChecked;

BEGIN
	body := WebReply.NewBody(4096)
END Web_devForm.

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

	TYPE
		(** запись для привязки через Meta: экспортированные поля видов INTEGER, SHORTINT, BOOLEAN, ARRAY OF CHAR; остальное пропускается *)
		Person* = RECORD
			name*: ARRAY 24 OF CHAR;
			age*: INTEGER;
			member*: BOOLEAN;
			level*: INTEGER;
			about*: ARRAY 40 OF CHAR;
			tiny*: SHORTINT;
			secret: INTEGER;			(* не экспортировано *)
			total*: LONGINT;			(* вид не поддержан *)
			ptr*: POINTER TO RECORD x: INTEGER END
		END;

		Other = RECORD a: INTEGER END;

		(** вложенные записи и массивы записей (ADR 0143): поля разворачиваются в имена с точкой *)
		Addr* = RECORD city*: ARRAY 16 OF CHAR; zip*: INTEGER; note: INTEGER END;
		Line* = RECORD qty*: INTEGER; ok*: BOOLEAN END;
		Order* = RECORD
			id*: INTEGER;
			home*: Addr;
			lines*: ARRAY 2 OF Line;
			hid: Addr;				(* не экспортировано — пропускается целиком *)
			tail*: SHORTINT
		END;

	VAR
		form, big: WebForm.Form;
		body: WebReply.Body;
		pform: WebForm.Form;
		sink: Person;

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
		UnitAssert.True(s.Bad(fPass2), "и в множестве ошибок");
		s.Set(form, fPass2, "another1");
		UnitAssert.EqualInt(WebForm.ok, s.err[fPass2], "повтор снова верен");
		UnitAssert.EqualInt(WebForm.ok, s.err[fPass], "пароль не тронут зависимостью")
	END DepScenario;

	PROCEDURE GroupScenario;
		(* поле «company» видно при типе «firm»; скрытое не проверяется и не блокирует отправку *)
		VAR s: WebForm.State;
	BEGIN
		s.Init(form); Fill(s);
		UnitAssert.True(~(s.Visible(fCompany)), "группа скрыта, пока тип не выбран «firm»");
		UnitAssert.True(s.Submit(form), "скрытое обязательное поле не мешает");
		s.Set(form, fType, "1");
		UnitAssert.True(s.Visible(fCompany), "группа открылась");
		UnitAssert.EqualInt(WebForm.errRequired, s.err[fCompany], "открытое поле проверено сразу");
		UnitAssert.True(~s.accepted, "правка сняла признак «принято»");
		UnitAssert.True(~s.Submit(form), "открытое пустое поле блокирует");
		s.Set(form, fCompany, "Acme");
		UnitAssert.True(s.Submit(form), "заполнено — принято");
		s.Set(form, fType, "0");
		UnitAssert.True(~(s.Visible(fCompany)) & (s.err[fCompany] = WebForm.ok), "группа закрылась, ошибка снята")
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

	PROCEDURE Name (n: INTEGER; OUT s: ARRAY OF SHORTCHAR);
		(* «f<n>» *)
	BEGIN
		s[0] := "f"; s[1] := SHORT(CHR(48 + n DIV 100 MOD 10)); s[2] := SHORT(CHR(48 + n DIV 10 MOD 10));
		s[3] := SHORT(CHR(48 + n MOD 10)); s[4] := 0X
	END Name;

	PROCEDURE BuildBig;
		(* 100 полей: 33 и 95 — целые («с» меньше «по»), 64 и 99 обязательны, 80 видно при длине поля 5 равной 3 *)
		VAR i: INTEGER; nm: ARRAY 8 OF SHORTCHAR;
	BEGIN
		big.Init(200, "Go");
		FOR i := 0 TO 99 DO
			Name(i, nm);
			IF (i = 33) OR (i = 95) THEN big.Add(nm, "Num", WebForm.int, i) ELSE big.Add(nm, "Txt", WebForm.text, i) END
		END;
		big.Required(64); big.Required(99); big.Less(33, 95); big.ShowWhen(80, 5, WebForm.eq, 3); big.Required(80)
	END BuildBig;

	PROCEDURE BigScenario;
		(* формы больше 32 полей: ошибки, видимость и зависимость в старших словах множеств *)
		VAR s: WebForm.State; h: WebReply.Html; j: WebReply.Json;
	BEGIN
		BuildBig;
		s.Init(big);
		UnitAssert.EqualInt(WebForm.errRequired, s.err[99], "обязательное поле 99");
		UnitAssert.True(s.Bad(99) & s.Bad(64), "оба старших поля с ошибкой");
		UnitAssert.True(~s.Visible(80), "поле 80 скрыто");
		s.Set(big, 99, "x"); UnitAssert.True(~s.Bad(99), "поле 99 исправлено");
		UnitAssert.True(~s.Submit(big), "поле 64 пусто — не принято");
		s.Set(big, 64, "y"); UnitAssert.True(s.Submit(big), "принято");
		s.Set(big, 5, "abc");
		UnitAssert.True(s.Visible(80) & (s.err[80] = WebForm.errRequired), "поле 80 открылось и проверено");
		s.Set(big, 80, "z"); UnitAssert.True(s.Submit(big), "принято с полем 80");
		s.Set(big, 95, "3"); s.Set(big, 33, "5");
		UnitAssert.EqualInt(WebForm.errLess, s.err[33], "«с» не меньше «по»");
		s.Set(big, 95, "9");
		UnitAssert.EqualInt(WebForm.ok, s.err[33], "«по» изменили — «с» перепроверено через слово множества");
		UnitAssert.True(s.Submit(big), "принято");
		body.Reset(); h.Init(body); s.Render(big, h); h.CloseAll;
		UnitAssert.True((body.Find('id="f-f099"') > 0) & (body.Find('<form data-submit="328"') = 0), "вид содержит поле 99, отправка — база + maxField");
		body.Reset(); j.Init(body); s.WriteJson(big, j);
		UnitAssert.True((body.Find('"f099":"x"') > 0) & (body.Find('"f033":5') > 0), "JSON с полями из старших слов")
	END BigScenario;

	PROCEDURE CondScenario;
		(* условия из нескольких полей: И, ИЛИ, вложенная цепочка *)
		VAR f: WebForm.Form; s: WebForm.State; i: INTEGER;
	BEGIN
		f.Init(300, "Ok");
		f.Add("a", "A", WebForm.select, i); f.Option(i, "x"); f.Option(i, "y"); f.Option(i, "z");
		f.Add("b", "B", WebForm.check, i);
		f.Add("c", "C", WebForm.text, i); f.Required(i); f.ShowWhen(i, 0, WebForm.eq, 1); f.AndWhen(i, 1, WebForm.eq, 1);
		f.Add("d", "D", WebForm.text, i); f.ShowWhen(i, 0, WebForm.eq, 0); f.OrWhen(i, 1, WebForm.eq, 1);
		f.Add("e", "E", WebForm.text, i); f.ShowWhen(i, 1, WebForm.eq, 1);
		f.Add("g", "G", WebForm.text, i); f.Required(i); f.ShowWhen(i, 4, WebForm.ne, 0);
		s.Init(f);
		UnitAssert.True(~s.Visible(2) & ~s.Visible(3), "ничего не выбрано — c и d скрыты");
		s.Set(f, 0, "1"); UnitAssert.True(~s.Visible(2) & ~s.Visible(3), "a=1, b=0: И не выполнено, ИЛИ не выполнено");
		s.Set(f, 1, "1"); UnitAssert.True(s.Visible(2) & s.Visible(3), "a=1, b=1: И выполнено, ИЛИ по второму члену");
		s.Set(f, 0, "0"); UnitAssert.True(~s.Visible(2), "a=0: И не выполнено");
		UnitAssert.True(s.Visible(3), "a=0, b=1: ИЛИ выполнено");
		s.Set(f, 1, "0"); UnitAssert.True(s.Visible(3), "a=0, b=0: ИЛИ — по первому члену");
		s.Set(f, 0, "2"); UnitAssert.True(~s.Visible(3), "a=2, b=0: ИЛИ не выполнено");
		s.Set(f, 1, "1");
		UnitAssert.True(s.Visible(4) & ~s.Visible(5), "e видно, g скрыто, пока e пусто");
		s.Set(f, 4, "xx"); UnitAssert.True(s.Visible(5) & (s.err[5] = WebForm.errRequired), "g открылось и проверено");
		s.Set(f, 1, "0"); UnitAssert.True(~s.Visible(4) & ~s.Visible(5), "e скрыто — вложенное g скрыто следом");
		UnitAssert.EqualInt(WebForm.ok, s.err[5], "ошибка скрытого g снята")
	END CondScenario;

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

	PROCEDURE TestMoreThan32Fields*;
	BEGIN BigScenario
	END TestMoreThan32Fields;

	PROCEDURE TestMultiFieldConditions*;
	BEGIN CondScenario
	END TestMultiFieldConditions;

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
		UnitAssert.True(body.Find('<form data-submit="138" data-arg="">') = 0, "форма отправляется целиком, пустой аргумент");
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

	(* --- привязка к записи, файлы, несколько форм (ADR 0126) --------------------------------------------- *)

	PROCEDURE PBuild (OUT n: INTEGER);
		(* форма из записи Person: поля по смещениям; правила — обычными методами *)
		VAR p: Person; i: INTEGER;
	BEGIN
		pform.Init(50, "Save");
		n := pform.FromRecord(p);
		pform.Required(pform.Index("name")); pform.MinLen(pform.Index("name"), 2);
		pform.Range(pform.Index("age"), 18, 120);
		i := pform.Index("level"); pform.AsKind(i, WebForm.select);
		pform.Option(i, "low"); pform.Option(i, "mid"); pform.Option(i, "high");
		pform.ShowWhen(pform.Index("about"), pform.Index("member"), WebForm.eq, 1)
	END PBuild;

	PROCEDURE MetaFieldsScenario;
		VAR n, i: INTEGER; k: ARRAY 12 OF SHORTCHAR;
	BEGIN
		PBuild(n);
		UnitAssert.EqualInt(6, n, "шесть полей записи: имя, возраст, членство, уровень, о себе, tiny");
		UnitAssert.EqualInt(6, pform.n, "в форме те же поля");
		UnitAssert.True(pform.Bound(), "форма привязана");
		pform.Name(0, k); UnitAssert.True(k = "name", "порядок — по смещению: первое name");
		pform.Name(4, k); UnitAssert.True(k = "about", "пятое about");
		UnitAssert.EqualInt(WebForm.text, pform.Kind(0), "ARRAY OF CHAR — text");
		UnitAssert.EqualInt(WebForm.int, pform.Kind(1), "INTEGER — int");
		UnitAssert.EqualInt(WebForm.check, pform.Kind(2), "BOOLEAN — check");
		UnitAssert.EqualInt(WebForm.select, pform.Kind(3), "AsKind: список");
		UnitAssert.EqualInt(WebForm.int, pform.Kind(5), "SHORTINT — int");
		UnitAssert.EqualInt(-1, pform.Index("secret"), "неэкспортированное поле пропущено");
		UnitAssert.EqualInt(-1, pform.Index("total"), "LONGINT пропущен");
		UnitAssert.EqualInt(-1, pform.Index("ptr"), "указатель пропущен");
		FOR i := 0 TO 5 DO IF pform.Kind(i) = WebForm.check THEN END END
	END MetaFieldsScenario;

	PROCEDURE MetaRoundScenario;
		VAR s: WebForm.State; p, q: Person; n: INTEGER; v: ARRAY 64 OF SHORTCHAR; ok: BOOLEAN;
	BEGIN
		PBuild(n);
		p.name := "Анна"; p.age := 5; p.member := FALSE; p.level := 2; p.about := "скрыто"; p.tiny := -7;
		s.Init(pform); s.Load(pform, p);
		s.Str(0, v); UnitAssert.EqualInt(8, LEN(v$), "имя прочитано из записи (UTF-8, два байта на знак)");
		UnitAssert.EqualInt(4, s.Int(0), "длина имени в знаках");
		UnitAssert.EqualInt(5, s.Int(1), "число из записи");
		UnitAssert.EqualInt(2, s.Int(3), "вариант списка из записи");
		UnitAssert.EqualInt(-7, s.Int(5), "SHORTINT со знаком");
		UnitAssert.True(~s.Checked(2) & ~s.Visible(4), "члена нет — поле «о себе» скрыто");
		UnitAssert.EqualInt(WebForm.errRange, s.err[1], "возраст 5 вне диапазона");
		UnitAssert.True(~s.Shown(1), "ошибка загруженного значения не показана, пока поле не тронуто");
		(* принимаем только после исправления *)
		q.name := "keep"; q.age := 99; q.about := "keep"; q.level := 9;
		UnitAssert.True(~s.Store(pform, q), "непринятая форма запись не меняет");
		UnitAssert.True((q.age = 99) & (q.name = "keep"), "запись не тронута");
		s.Set(pform, 1, "30"); s.Set(pform, 3, "1");
		UnitAssert.True(s.Submit(pform), "принято");
		UnitAssert.True(s.Store(pform, q), "Store после приёма");
		UnitAssert.True(q.name = "Анна", "текст вернулся в запись (UTF-16)");
		UnitAssert.EqualInt(30, q.age, "число в запись");
		UnitAssert.True(~q.member & (q.level = 1) & (q.tiny = -7), "булево, список, SHORTINT");
		UnitAssert.True(q.about = "keep", "скрытое поле записи не тронуто");
		s.Set(pform, 2, "1"); s.Set(pform, 4, "about me"); ok := s.Submit(pform);
		UnitAssert.True(ok & s.Store(pform, q), "приём с открытой группой");
		UnitAssert.True(q.member, "член записан"); UnitAssert.EqualStr("about me", q.about$, "о себе записано (после текста — ровно 0X)");
		s.Set(pform, 1, "31");
		q.age := 99;
		UnitAssert.True(~s.Store(pform, q) & (q.age = 99), "после правки форма снова не принята")
	END MetaRoundScenario;

	PROCEDURE WrongTypeBody;
		VAR s: WebForm.State; o: Other;
	BEGIN
		s.Init(pform); s.Load(pform, o)
	END WrongTypeBody;

	PROCEDURE FileScenario;
		VAR f: WebForm.Form; s: WebForm.State; i: INTEGER; h: WebReply.Html; j: WebReply.Json; v: ARRAY 40 OF SHORTCHAR;
	BEGIN
		f.Init(70, "Send");
		f.Add("doc", "Document", WebForm.file, i); f.Required(i); f.MaxSize(i, 1000);
		s.Init(f);
		UnitAssert.EqualInt(WebForm.errRequired, s.err[0], "файл обязателен");
		s.SetFile(f, 0, "a.pdf", 500);
		UnitAssert.EqualInt(WebForm.ok, s.err[0], "файл в пределе");
		s.SetFile(f, 0, "b.pdf", 5000);
		UnitAssert.EqualInt(WebForm.errTooBig, s.err[0], "файл больше предела");
		UnitAssert.True(s.Shown(0), "ошибка видна");
		s.SetFile(f, 0, "c.pdf", 1000);
		UnitAssert.EqualInt(WebForm.ok, s.err[0], "ровно в пределе");
		UnitAssert.EqualInt(1000, s.Int(0), "размер запомнен");
		body.Reset(); h.Init(body); s.Render(f, h); h.CloseAll;
		UnitAssert.True(body.Find('<input id="f-doc" type="file" name="doc">') > 0, "поле выбора файла");
		UnitAssert.True(body.Find('<span class="file" id="n-doc">c.pdf</span>') > 0, "имя полученного файла");
		body.Reset(); j.Init(body); s.WriteJson(f, j);
		UnitAssert.True(body.Is('{"doc":"c.pdf"}'), "JSON: имя файла");
		(* значение input type=file из браузера — путь; имя без пути, размер неизвестен (0) *)
		s.Set(f, 0, "C:\fakepath\My Doc.pdf");
		s.Str(0, v); UnitAssert.True(v = "My Doc.pdf", "имя без пути");
		UnitAssert.EqualInt(0, s.Int(0), "размер от браузера неизвестен");
		s.SetFile(f, 0, "", 0);
		UnitAssert.EqualInt(WebForm.errRequired, s.err[0], "файл снят — снова обязателен");
		body.Reset(); j.Init(body); s.WriteJson(f, j);
		UnitAssert.True(body.Is('{"doc":null}'), "JSON: файла нет — null")
	END FileScenario;

	PROCEDURE MultiScenario;
		(* две формы одной страницы: свои коды событий, свои id, независимое состояние *)
		VAR a, b, c: WebForm.Form; sa, sb: WebForm.State; i: INTEGER; h: WebReply.Html; e: WebElm.Event;
	BEGIN
		a.Init(10, "Save"); a.SetId("a"); a.Add("name", "Name", WebForm.text, i); a.Required(i);
		b.Init(200, "Send"); b.SetId("b"); b.Add("name", "Name", WebForm.text, i); b.MinLen(i, 3);
		c.Init(100, "X");
		UnitAssert.True(WebForm.Disjoint(a, b), "коды 10.. и 200.. не пересекаются");
		UnitAssert.True(~WebForm.Disjoint(a, c), "10..138 и 100..228 пересекаются");
		sa.Init(a); sb.Init(b);
		Ev(10, "x", e);
		UnitAssert.True(a.Owns(e) & ~b.Owns(e), "событие — первой форме");
		UnitAssert.EqualInt(WebForm.hEdit, sa.Handle(a, e), "первая форма приняла ввод");
		UnitAssert.EqualInt(WebForm.hNone, sb.Handle(b, e), "вторая форма — чужое событие");
		Ev(200, "yy", e);
		UnitAssert.EqualInt(WebForm.hEdit, sb.Handle(b, e), "вторая форма приняла ввод");
		UnitAssert.EqualInt(WebForm.hNone, sa.Handle(a, e), "первая — чужое событие");
		UnitAssert.True((sa.err[0] = WebForm.ok) & (sb.err[0] = WebForm.errShort), "состояния независимы");
		body.Reset(); h.Init(body);
		sa.Render(a, h); sb.Render(b, h); h.CloseAll;
		UnitAssert.True((body.Find('id="a-f-name"') > 0) & (body.Find('id="b-f-name"') > 0), "id полей с приставками");
		UnitAssert.True(body.Find('id="f-name"') < 0, "общих id нет");
		UnitAssert.True((body.Find('id="a-form"') > 0) & (body.Find('id="b-e-name">at least 3 characters') > 0), "id формы и ошибки с приставкой");
		UnitAssert.True((body.Find('data-submit="138"') > 0) & (body.Find('data-submit="328"') > 0), "у каждой формы своя отправка")
	END MultiScenario;

	PROCEDURE AllocScenario;
		VAR s: WebForm.State; p, q: Person; i, n: INTEGER; a0, a1: LONGINT; ok: BOOLEAN;
	BEGIN
		PBuild(n);
		p.name := "Анна"; p.age := 30; p.member := TRUE; p.level := 1; p.about := "x";
		s.Init(pform);
		FOR i := 1 TO 20 DO s.Load(pform, p); ok := s.Submit(pform); ok := s.Store(pform, q) END;
		a0 := Kernel.AllocCount();
		FOR i := 1 TO 500 DO s.Load(pform, p); ok := s.Submit(pform); ok := s.Store(pform, q) END;
		a1 := Kernel.AllocCount();
		UnitAssert.EqualInt(0, a1 - a0, "Load, Submit и Store — без выделений")
	END AllocScenario;

	(* --- вложенные записи (ADR 0143) ------------------------------------------------------------------- *)

	PROCEDURE NestScenario;
		VAR f: WebForm.Form; s: WebForm.State; o, q: Order; n: INTEGER; k: ARRAY 32 OF SHORTCHAR;
			a0, a1: LONGINT; i: INTEGER; ok: BOOLEAN; j: WebReply.Json;
	BEGIN
		f.Init(300, "Save");
		n := f.FromRecord(o);
		UnitAssert.EqualInt(8, n, "id, home.city, home.zip, lines.0.qty, lines.0.ok, lines.1.qty, lines.1.ok, tail");
		f.Name(1, k); UnitAssert.True(k = "home.city", "поле вложенной записи — имя с точкой");
		f.Name(2, k); UnitAssert.True(k = "home.zip", "второе поле вложенной записи");
		f.Name(5, k); UnitAssert.True(k = "lines.1.qty", "элемент массива записей — номер в имени");
		f.Name(7, k); UnitAssert.True(k = "tail", "после вложенных — поле внешней записи");
		UnitAssert.EqualInt(-1, f.Index("home.note"), "неэкспортированное поле вложенной пропущено");
		UnitAssert.EqualInt(-1, f.Index("hid.zip"), "неэкспортированная вложенная запись пропущена");
		UnitAssert.EqualInt(WebForm.check, f.Kind(f.Index("lines.0.ok")), "BOOLEAN в элементе массива — check");
		f.Range(f.Index("lines.1.qty"), 1, 9);
		o.id := 7; o.home.city := "Тверь"; o.home.zip := 170000; o.lines[0].qty := 3; o.lines[0].ok := TRUE;
		o.lines[1].qty := 4; o.lines[1].ok := FALSE; o.tail := -2;
		s.Init(f); s.Load(f, o);
		UnitAssert.EqualInt(170000, s.Int(2), "home.zip из записи");
		UnitAssert.EqualInt(4, s.Int(5), "lines.1.qty из записи");
		UnitAssert.True(s.Checked(4) & ~s.Checked(6), "флажки элементов массива");
		s.Str(1, k); UnitAssert.EqualInt(10, LEN(k$), "home.city (UTF-8)");
		s.Set(f, 3, "5"); s.Set(f, 6, "1"); s.Set(f, 2, "101000");
		UnitAssert.True(s.Submit(f), "принято");
		q.home.note := 77; q.hid.zip := 55;
		UnitAssert.True(s.Store(f, q), "Store");
		UnitAssert.True((q.id = 7) & (q.home.city = "Тверь") & (q.home.zip = 101000), "вложенная запись записана");
		UnitAssert.True((q.lines[0].qty = 5) & q.lines[0].ok & (q.lines[1].qty = 4) & q.lines[1].ok, "массив записей записан");
		UnitAssert.EqualInt(-2, q.tail, "хвост записан");
		UnitAssert.True((q.home.note = 77) & (q.hid.zip = 55), "неэкспортированное не тронуто");
		body.Reset(); j.Init(body); s.WriteJson(f, j);
		UnitAssert.True(body.Find('"home.city":"') > 0, "JSON: ключ с точкой");
		a0 := Kernel.AllocCount();
		FOR i := 1 TO 200 DO s.Load(f, o); ok := s.Submit(f); ok := s.Store(f, q) END;
		a1 := Kernel.AllocCount();
		UnitAssert.EqualInt(0, a1 - a0, "вложенные — без выделений")
	END NestScenario;

	PROCEDURE TestNestedRecords*;
	BEGIN NestScenario
	END TestNestedRecords;

	PROCEDURE TestMutNestOffset*;
	BEGIN UnitAssert.True(Red(WebForm.mutNestOffset, NestScenario), "смещение вложенного поля без смещения записи ловится")
	END TestMutNestOffset;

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

	PROCEDURE TestMutOrAsAnd*;
	BEGIN UnitAssert.True(Red(WebForm.mutOrAsAnd, CondScenario), "ИЛИ как И ловится")
	END TestMutOrAsAnd;

	PROCEDURE TestMutHighFields*;
	BEGIN UnitAssert.True(Red(WebForm.mutHighFields, BigScenario), "непроверка полей от 32 ловится")
	END TestMutHighFields;

	PROCEDURE TestMetaFields*;
	BEGIN MetaFieldsScenario
	END TestMetaFields;

	PROCEDURE TestMetaLoadStore*;
	BEGIN MetaRoundScenario
	END TestMetaLoadStore;

	PROCEDURE TestMetaWrongType*;
	BEGIN UnitAssert.Traps(WrongTypeBody, "запись другого типа — трап 25")
	END TestMetaWrongType;

	PROCEDURE TestMetaNoAllocations*;
	BEGIN AllocScenario
	END TestMetaNoAllocations;

	PROCEDURE TestFileField*;
	BEGIN FileScenario
	END TestFileField;

	PROCEDURE TestTwoFormsOnePage*;
	BEGIN MultiScenario
	END TestTwoFormsOnePage;

	PROCEDURE TestMutLoadTouched*;
	BEGIN UnitAssert.True(Red(WebForm.mutLoadTouched, MetaRoundScenario), "ошибки загруженных полей показаны сразу — ловится")
	END TestMutLoadTouched;

	PROCEDURE TestMutStoreHidden*;
	BEGIN UnitAssert.True(Red(WebForm.mutStoreHidden, MetaRoundScenario), "запись скрытых полей ловится")
	END TestMutStoreHidden;

	PROCEDURE TestMutStoreAlways*;
	BEGIN UnitAssert.True(Red(WebForm.mutStoreAlways, MetaRoundScenario), "запись непринятой формы ловится")
	END TestMutStoreAlways;

	PROCEDURE TestMutFileNoSize*;
	BEGIN UnitAssert.True(Red(WebForm.mutFileNoSize, FileScenario), "забытый размер файла ловится")
	END TestMutFileNoSize;

	PROCEDURE TestMutNoPrefix*;
	BEGIN UnitAssert.True(Red(WebForm.mutNoPrefix, MultiScenario), "одинаковые id двух форм ловятся")
	END TestMutNoPrefix;

BEGIN
	body := WebReply.NewBody(4096)
END Web_devForm.

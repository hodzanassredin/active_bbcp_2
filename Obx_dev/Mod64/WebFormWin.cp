MODULE Obx_devWebFormWin;
(** Тест окна BlackBox из описания формы (ADR 0108, несколько окон — ADR 0126): элементы управления строятся по
	WebForm.Form, связаны с переменными окна, ввод идёт через State.Set, ошибки — по полям, условная группа добавляет и
	убирает строки, отправка целиком. Несколько окон одной формы: у каждого свои значения, ошибки, строки и итог; когда
	мест нет, новое окно занимает самое старое. Ввод моделируется теми же процедурами, что зовёт уведомитель элемента. *)

	IMPORT Strings, Meta, Views, FormModels, WebForm, ObxWebForm, ObxWebFormWin, UnitAssert;

	CONST
		fName = 0; fEmail = 1; fAge = 2; fPass = 3; fPass2 = 4; fType = 5; fCompany = 6; fTaxId = 7; fTerms = 8;

	PROCEDURE Count (w: INTEGER): INTEGER;
		(* элементов в форме окна w *)
		VAR rd: FormModels.Reader; v: Views.View; n: INTEGER;
	BEGIN
		rd := ObxWebFormWin.Model(w).NewReader(NIL); rd.Set(NIL); n := 0;
		LOOP
			rd.ReadView(v);
			IF v = NIL THEN EXIT END;
			INC(n)
		END;
		RETURN n
	END Count;

	PROCEDURE Resolves (IN path: ARRAY OF CHAR): BOOLEAN;
		(* ссылка элемента находит переменную или процедуру модуля окна *)
		VAR it: Meta.Item;
	BEGIN
		Meta.LookupPath(path, it);
		RETURN it.Valid()
	END Resolves;

	PROCEDURE Fill (w: INTEGER; IN name: ARRAY OF CHAR);
		(* все видимые обязательные поля верно; тип «частный» *)
	BEGIN
		ObxWebFormWin.SetText(w, fName, name); ObxWebFormWin.SetText(w, fEmail, "a@b.cd"); ObxWebFormWin.SetText(w, fAge, "30");
		ObxWebFormWin.SetText(w, fPass, "secret12"); ObxWebFormWin.SetText(w, fPass2, "secret12");
		ObxWebFormWin.SetOption(w, fType, 0); ObxWebFormWin.SetCheck(w, fTerms, TRUE)
	END Fill;

	PROCEDURE Has (w: INTEGER; IN pat: ARRAY OF CHAR): BOOLEAN;
		VAR pos: INTEGER;
	BEGIN
		Strings.Find(ObxWebFormWin.win[w].json, pat, 0, pos);
		RETURN pos >= 0
	END Has;

	PROCEDURE Open (OUT w: INTEGER);
		VAR v: Views.View;
	BEGIN
		ObxWebFormWin.Build(ObxWebForm.form, v, w);
		UnitAssert.True(v # NIL, "окно построено")
	END Open;

	PROCEDURE TestBuild*;
		VAR w: INTEGER; e: ARRAY 64 OF CHAR;
	BEGIN
		Open(w);
		UnitAssert.EqualInt(7, ObxWebFormWin.Rows(w), "видимых полей 7 из 9: группа «компания» скрыта");
		(* имя, почта, возраст, пароль, повтор — по 3 элемента; тип — подпись, 2 переключателя, ошибка; согласие — 2; кнопка и итог *)
		UnitAssert.EqualInt(15 + 4 + 2 + 2, Count(w), "элементов управления");
		UnitAssert.True(Resolves("ObxWebFormWin.win[0].txt[3]") & Resolves("ObxWebFormWin.win[0].chk[8]")
			& Resolves("ObxWebFormWin.win[0].sel[5]") & Resolves("ObxWebFormWin.win[0].msg[0]"), "ссылки на элементы массивов находят переменные");
		UnitAssert.True(Resolves("ObxWebFormWin.SendWin") & Resolves("ObxWebFormWin.win[0].status") & Resolves("ObxWebFormWin.Changed")
			& Resolves("ObxWebFormWin.ReadOnly"), "кнопка, итог, уведомитель и защита — в модуле");
		ObxWebFormWin.Error(w, fName, e); UnitAssert.True(e = "", "нетронутое поле — без ошибки")
	END TestBuild;

	PROCEDURE TestErrorsAndGroup*;
		VAR w: INTEGER; e: ARRAY 64 OF CHAR; base: INTEGER;
	BEGIN
		Open(w); base := Count(w);
		ObxWebFormWin.SetText(w, fName, "a");
		ObxWebFormWin.Error(w, fName, e); UnitAssert.True(e = "at least 2 characters", "ошибка имени в окне");
		ObxWebFormWin.SetText(w, fName, "ab");
		ObxWebFormWin.Error(w, fName, e); UnitAssert.True(e = "", "исправлено — ошибки нет");
		ObxWebFormWin.SetText(w, fPass, "secret12"); ObxWebFormWin.SetText(w, fPass2, "secret12");
		ObxWebFormWin.SetText(w, fPass, "another12");
		ObxWebFormWin.Error(w, fPass2, e); UnitAssert.True(e = "does not match", "повтор перепроверен при правке пароля");
		ObxWebFormWin.SetOption(w, fType, 1);
		UnitAssert.EqualInt(9, ObxWebFormWin.Rows(w), "группа открылась: ещё две строки");
		UnitAssert.EqualInt(base + 6, Count(w), "три элемента на строку");
		ObxWebFormWin.SetOption(w, fType, 0);
		UnitAssert.EqualInt(7, ObxWebFormWin.Rows(w), "группа закрылась");
		UnitAssert.EqualInt(base, Count(w), "элементы строк убраны")
	END TestErrorsAndGroup;

	PROCEDURE TestSend*;
		VAR w: INTEGER;
	BEGIN
		Open(w);
		ObxWebFormWin.SendWin(w);
		UnitAssert.True(~ObxWebFormWin.win[w].accepted, "пустая форма не принята");
		UnitAssert.True(ObxWebFormWin.win[w].status = "fix the errors", "итог отказа");
		Fill(w, "anna");
		ObxWebFormWin.SendWin(w);
		UnitAssert.True(ObxWebFormWin.win[w].accepted, "форма принята");
		UnitAssert.True(ObxWebFormWin.win[w].status = "accepted", "итог приёма");
		UnitAssert.True(Has(w, '"name":"anna"'), "JSON — значения видимых полей");
		UnitAssert.True(~Has(w, '"company"'), "скрытое поле не в JSON")
	END TestSend;

	PROCEDURE TestTwoWindows*;
		(* одна форма в двух окнах: значения, ошибки, строки и итог у каждого свои; ссылки каждого окна — на его переменные *)
		VAR a, b: INTEGER; e: ARRAY 64 OF CHAR;
	BEGIN
		Open(a); Open(b);
		UnitAssert.True(a # b, "два разных места");
		UnitAssert.True(Resolves("ObxWebFormWin.win[1].txt[3]") & Resolves("ObxWebFormWin.win[1].msg[0]"), "переменные второго окна");
		ObxWebFormWin.SetText(a, fName, "a");
		ObxWebFormWin.Error(a, fName, e); UnitAssert.True(e = "at least 2 characters", "ошибка в первом окне");
		ObxWebFormWin.Error(b, fName, e); UnitAssert.True(e = "", "второе окно её не видит");
		ObxWebFormWin.SetOption(b, fType, 1);
		UnitAssert.EqualInt(9, ObxWebFormWin.Rows(b), "группа открыта во втором окне");
		UnitAssert.EqualInt(7, ObxWebFormWin.Rows(a), "в первом закрыта");
		Fill(a, "anna"); Fill(b, "boris");
		ObxWebFormWin.SendWin(a);
		UnitAssert.True(ObxWebFormWin.win[a].accepted & ~ObxWebFormWin.win[b].accepted & (ObxWebFormWin.win[b].status = ""), "отправка первого окна второго не трогает");
		UnitAssert.True(Has(a, '"name":"anna"') & ~Has(b, '"name"'), "JSON у каждого свой");
		(* второе окно: группа «компания» открыта и пуста — не принято; закрыть группу и отправить *)
		ObxWebFormWin.SetOption(b, fType, 1); ObxWebFormWin.SendWin(b);
		UnitAssert.True(~ObxWebFormWin.win[b].accepted, "во втором окне поля группы обязательны");
		ObxWebFormWin.SetOption(b, fType, 0); ObxWebFormWin.SendWin(b);
		UnitAssert.True(ObxWebFormWin.win[b].accepted & Has(b, '"name":"boris"') & Has(a, '"name":"anna"'), "оба приняты со своими значениями")
	END TestTwoWindows;

	PROCEDURE TestWindowSlots*;
		(* мест maxWin; следующее окно занимает самое старое *)
		VAR w, i, n: INTEGER; v: Views.View; ws: ARRAY ObxWebFormWin.maxWin OF INTEGER;
	BEGIN
		FOR i := 0 TO ObxWebFormWin.maxWin - 1 DO
			ObxWebFormWin.Build(ObxWebForm.form, v, ws[i]); ObxWebFormWin.SetText(ws[i], fName, "keep")
		END;
		n := 0; FOR i := 0 TO ObxWebFormWin.maxWin - 1 DO IF ObxWebFormWin.Live(i) THEN INC(n) END END;
		UnitAssert.EqualInt(ObxWebFormWin.maxWin, n, "заняты все места");
		ObxWebFormWin.Build(ObxWebForm.form, v, w);
		UnitAssert.True((w >= 0) & (w < ObxWebFormWin.maxWin) & ObxWebFormWin.Live(w), "новое окно получило место");
		UnitAssert.True(ObxWebFormWin.win[w].txt[fName] = "", "место сброшено для нового окна");
		UnitAssert.EqualInt(7, ObxWebFormWin.Rows(w), "строки нового окна")
	END TestWindowSlots;

END Obx_devWebFormWin.

MODULE Obx_devWebFormWin;
(** Тест окна BlackBox из описания формы (ADR 0108): элементы управления строятся по WebForm.Form, связаны с переменными
	окна, ввод идёт через State.Set, ошибки — по полям, условная группа добавляет и убирает строки, отправка целиком.
	Ввод моделируется теми же процедурами, что зовёт уведомитель элемента. *)

	IMPORT Strings, Meta, Views, FormModels, WebForm, ObxWebForm, ObxWebFormWin, UnitAssert;

	CONST
		fName = 0; fEmail = 1; fAge = 2; fPass = 3; fPass2 = 4; fType = 5; fCompany = 6; fTaxId = 7; fTerms = 8;

	PROCEDURE Count (): INTEGER;
		(* элементов в форме окна *)
		VAR rd: FormModels.Reader; v: Views.View; n: INTEGER;
	BEGIN
		rd := ObxWebFormWin.Model().NewReader(NIL); rd.Set(NIL); n := 0;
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

	PROCEDURE Fill;
		(* все видимые обязательные поля верно; тип «частный» *)
	BEGIN
		ObxWebFormWin.SetText(fName, "anna"); ObxWebFormWin.SetText(fEmail, "a@b.cd"); ObxWebFormWin.SetText(fAge, "30");
		ObxWebFormWin.SetText(fPass, "secret12"); ObxWebFormWin.SetText(fPass2, "secret12");
		ObxWebFormWin.SetOption(fType, 0); ObxWebFormWin.SetCheck(fTerms, TRUE)
	END Fill;

	PROCEDURE Has (IN pat: ARRAY OF CHAR): BOOLEAN;
		VAR pos: INTEGER;
	BEGIN
		Strings.Find(ObxWebFormWin.json, pat, 0, pos);
		RETURN pos >= 0
	END Has;

	PROCEDURE TestBuild*;
		VAR v: Views.View; e: ARRAY 64 OF CHAR;
	BEGIN
		ObxWebFormWin.Build(ObxWebForm.form, v);
		UnitAssert.True(v # NIL, "окно построено");
		UnitAssert.EqualInt(7, ObxWebFormWin.Rows(), "видимых полей 7 из 9: группа «компания» скрыта");
		(* имя, почта, возраст, пароль, повтор — по 3 элемента; тип — подпись, 2 переключателя, ошибка; согласие — 2; кнопка и итог *)
		UnitAssert.EqualInt(15 + 4 + 2 + 2, Count(), "элементов управления");
		UnitAssert.True(Resolves("ObxWebFormWin.txt[3]") & Resolves("ObxWebFormWin.chk[8]") & Resolves("ObxWebFormWin.sel[5]")
			& Resolves("ObxWebFormWin.msg[0]"), "ссылки на элементы массивов находят переменные");
		UnitAssert.True(Resolves("ObxWebFormWin.Send") & Resolves("ObxWebFormWin.status") & Resolves("ObxWebFormWin.Changed")
			& Resolves("ObxWebFormWin.ReadOnly"), "кнопка, итог, уведомитель и защита — в модуле");
		ObxWebFormWin.Error(fName, e); UnitAssert.True(e = "", "нетронутое поле — без ошибки")
	END TestBuild;

	PROCEDURE TestErrorsAndGroup*;
		VAR v: Views.View; e: ARRAY 64 OF CHAR; base: INTEGER;
	BEGIN
		ObxWebFormWin.Build(ObxWebForm.form, v); base := Count();
		ObxWebFormWin.SetText(fName, "a");
		ObxWebFormWin.Error(fName, e); UnitAssert.True(e = "at least 2 characters", "ошибка имени в окне");
		ObxWebFormWin.SetText(fName, "ab");
		ObxWebFormWin.Error(fName, e); UnitAssert.True(e = "", "исправлено — ошибки нет");
		ObxWebFormWin.SetText(fPass, "secret12"); ObxWebFormWin.SetText(fPass2, "secret12");
		ObxWebFormWin.SetText(fPass, "another12");
		ObxWebFormWin.Error(fPass2, e); UnitAssert.True(e = "does not match", "повтор перепроверен при правке пароля");
		ObxWebFormWin.SetOption(fType, 1);
		UnitAssert.EqualInt(9, ObxWebFormWin.Rows(), "группа открылась: ещё две строки");
		UnitAssert.EqualInt(base + 6, Count(), "три элемента на строку");
		ObxWebFormWin.SetOption(fType, 0);
		UnitAssert.EqualInt(7, ObxWebFormWin.Rows(), "группа закрылась");
		UnitAssert.EqualInt(base, Count(), "элементы строк убраны")
	END TestErrorsAndGroup;

	PROCEDURE TestSend*;
		VAR v: Views.View;
	BEGIN
		ObxWebFormWin.Build(ObxWebForm.form, v);
		ObxWebFormWin.Send;
		UnitAssert.True(~ObxWebFormWin.accepted, "пустая форма не принята");
		UnitAssert.True(ObxWebFormWin.status = "fix the errors", "итог отказа");
		Fill;
		ObxWebFormWin.Send;
		UnitAssert.True(ObxWebFormWin.accepted, "форма принята");
		UnitAssert.True(ObxWebFormWin.status = "accepted", "итог приёма");
		UnitAssert.True(Has('"name":"anna"'), "JSON — значения видимых полей");
		UnitAssert.True(~Has('"company"'), "скрытое поле не в JSON")
	END TestSend;

END Obx_devWebFormWin.

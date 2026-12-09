MODULE Obx_devWebFormWin;
(** Тест окна BlackBox из описания формы (ADR 0108, несколько окон — ADR 0126): элементы управления строятся по
	WebForm.Form, связаны с переменными окна, ввод идёт через State.Set, ошибки — по полям, условная группа добавляет и
	убирает строки, отправка целиком. Несколько окон одной формы: у каждого свои значения, ошибки, строки и итог; когда
	мест нет, новое окно занимает самое старое; закрытие окна освобождает место (подписка Windows.SubscribeClosed, ADR 0164).
	Окно для закрытия — тестовое (Win, порт и бегунок без рисования, каталог — только базовый Open), без хоста окон. Ввод моделируется теми же процедурами, что зовёт уведомитель элемента. *)

	IMPORT Strings, Meta, Fonts, Ports, Views, Documents, Windows, FormModels, WebForm, ObxWebForm, ObxWebFormWin, UnitAssert;

	CONST
		fName = 0; fEmail = 1; fAge = 2; fPass = 3; fPass2 = 4; fType = 5; fCompany = 6; fTaxId = 7; fTerms = 8;

	TYPE
		Rec* = RECORD		(** запись для привязки окна (FromRecord: тип экспортирован и назван) *)
			name*: ARRAY 24 OF CHAR;
			age*: INTEGER;
			news*: BOOLEAN
		END;

		Port = POINTER TO RECORD (Ports.Port) END;
		Rider = POINTER TO RECORD (Ports.Rider) base: Port END;
		Win = POINTER TO RECORD (Windows.Window) END;
		Dir = POINTER TO RECORD (Windows.Directory) END;

	VAR
		seen: INTEGER;		(* окон, о закрытии которых сообщил Windows подписчику Seen *)
		seenDoc: Views.View;

	(* --- порт без рисования ------------------------------------------------------------------------------ *)

	PROCEDURE (p: Port) GetSize (OUT w, h: INTEGER);
	BEGIN w := 400; h := 300
	END GetSize;
	PROCEDURE (p: Port) SetSize (w, h: INTEGER);
	END SetSize;
	PROCEDURE (p: Port) NewRider (): Ports.Rider;
		VAR r: Rider;
	BEGIN NEW(r); r.base := p; RETURN r
	END NewRider;
	PROCEDURE (p: Port) OpenBuffer (l, t, r, b: INTEGER);
	END OpenBuffer;
	PROCEDURE (p: Port) CloseBuffer;
	END CloseBuffer;

	PROCEDURE (rd: Rider) SetRect (l, t, r, b: INTEGER);
	END SetRect;
	PROCEDURE (rd: Rider) GetRect (OUT l, t, r, b: INTEGER);
	BEGIN l := 0; t := 0; r := 400; b := 300
	END GetRect;
	PROCEDURE (rd: Rider) Base (): Ports.Port;
	BEGIN RETURN rd.base
	END Base;
	PROCEDURE (rd: Rider) Move (dx, dy: INTEGER);
	END Move;
	PROCEDURE (rd: Rider) SaveRect (l, t, r, b: INTEGER; VAR res: INTEGER);
	BEGIN res := 1
	END SaveRect;
	PROCEDURE (rd: Rider) RestoreRect (l, t, r, b: INTEGER; dispose: BOOLEAN);
	END RestoreRect;
	PROCEDURE (rd: Rider) DrawRect (l, t, r, b, s: INTEGER; col: Ports.Color);
	END DrawRect;
	PROCEDURE (rd: Rider) DrawOval (l, t, r, b, s: INTEGER; col: Ports.Color);
	END DrawOval;
	PROCEDURE (rd: Rider) DrawLine (x0, y0, x1, y1, s: INTEGER; col: Ports.Color);
	END DrawLine;
	PROCEDURE (rd: Rider) DrawPath (IN p: ARRAY OF Ports.Point; n, s: INTEGER; col: Ports.Color; path: INTEGER);
	END DrawPath;
	PROCEDURE (rd: Rider) MarkRect (l, t, r, b, s, mode: INTEGER; show: BOOLEAN);
	END MarkRect;
	PROCEDURE (rd: Rider) Scroll (dx, dy: INTEGER);
	END Scroll;
	PROCEDURE (rd: Rider) SetCursor (cursor: INTEGER);
	END SetCursor;
	PROCEDURE (rd: Rider) Input (OUT x, y: INTEGER; OUT modifiers: SET; OUT isDown: BOOLEAN);
	BEGIN x := 0; y := 0; modifiers := {}; isDown := FALSE
	END Input;
	PROCEDURE (rd: Rider) DrawString (x, y: INTEGER; col: Ports.Color; IN s: ARRAY OF CHAR; font: Fonts.Font);
	END DrawString;
	PROCEDURE (rd: Rider) DrawSpace (x, y, w: INTEGER; col: Ports.Color; font: Fonts.Font);
	END DrawSpace;
	PROCEDURE (rd: Rider) CharIndex (x, pos: INTEGER; IN s: ARRAY OF CHAR; font: Fonts.Font): INTEGER;
	BEGIN RETURN 0
	END CharIndex;
	PROCEDURE (rd: Rider) CharPos (x, index: INTEGER; IN s: ARRAY OF CHAR; font: Fonts.Font): INTEGER;
	BEGIN RETURN x
	END CharPos;
	PROCEDURE (rd: Rider) DrawSString (x, y: INTEGER; col: Ports.Color; IN s: ARRAY OF SHORTCHAR; font: Fonts.Font);
	END DrawSString;
	PROCEDURE (rd: Rider) SCharIndex (x, pos: INTEGER; IN s: ARRAY OF SHORTCHAR; font: Fonts.Font): INTEGER;
	BEGIN RETURN 0
	END SCharIndex;
	PROCEDURE (rd: Rider) SCharPos (x, index: INTEGER; IN s: ARRAY OF SHORTCHAR; font: Fonts.Font): INTEGER;
	BEGIN RETURN x
	END SCharPos;

	(* --- окно и каталог без хоста: только базовые Open и Close Windows ------------------------------------- *)

	PROCEDURE (w: Win) SetTitle (title: Views.Title);
	END SetTitle;
	PROCEDURE (w: Win) GetTitle (OUT title: Views.Title);
	BEGIN title := "test"
	END GetTitle;
	PROCEDURE (w: Win) RefreshTitle;
	END RefreshTitle;
	PROCEDURE (w: Win) MouseDown (x, y, time: INTEGER; modifiers: SET);
	END MouseDown;

	PROCEDURE (d: Dir) First (): Windows.Window;
	BEGIN RETURN NIL
	END First;
	PROCEDURE (d: Dir) Next (w: Windows.Window): Windows.Window;
	BEGIN RETURN NIL
	END Next;
	PROCEDURE (d: Dir) New (): Windows.Window;
		VAR w: Win;
	BEGIN NEW(w); RETURN w
	END New;
	PROCEDURE (d: Dir) Focus (target: BOOLEAN): Windows.Window;
	BEGIN RETURN NIL
	END Focus;
	PROCEDURE (d: Dir) GetThisWindow (p: Ports.Port; px, py: INTEGER; OUT x, y: INTEGER; OUT w: Windows.Window);
	BEGIN x := 0; y := 0; w := NIL
	END GetThisWindow;
	PROCEDURE (d: Dir) Select (w: Windows.Window; lazy: BOOLEAN);
	END Select;
	PROCEDURE (d: Dir) Close (w: Windows.Window);
	BEGIN w.Close
	END Close;
	PROCEDURE (d: Dir) GetBounds (OUT w, h: INTEGER);
	BEGIN w := 400; h := 300
	END GetBounds;

	PROCEDURE OpenWin (v: Views.View): Windows.Window;
		(* окно с документом v (как Views.OpenAux, но без хоста) *)
		VAR d: Dir; w: Windows.Window; p: Port;
	BEGIN
		NEW(d); w := d.New(); NEW(p); p.Init(Ports.point, FALSE); w.Init(p);
		d.Open(w, v(Documents.Document), {Windows.isAux}, "test", NIL, "", NIL);
		UnitAssert.True(w.doc = v, "окно держит документ формы");
		RETURN w
	END OpenWin;

	PROCEDURE Seen (w: Windows.Window);
	BEGIN
		INC(seen); seenDoc := w.doc
	END Seen;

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

	PROCEDURE TestClosedSubscribe*;
		(* общий механизм ядра окон: подписчик видит закрытие с документом окна; повторная подписка не удваивает вызов;
			снятая подписка не зовётся *)
		VAR v: Views.View; w: INTEGER; ok: BOOLEAN; win: Windows.Window;
	BEGIN
		seen := 0; seenDoc := NIL;
		Windows.SubscribeClosed(Seen, ok); UnitAssert.True(ok, "подписка");
		Windows.SubscribeClosed(Seen, ok); UnitAssert.True(ok, "повторная подписка — та же");
		ObxWebFormWin.Build(ObxWebForm.form, v, w);
		win := OpenWin(v); win.Close;
		UnitAssert.EqualInt(1, seen, "одно закрытие — один вызов");
		UnitAssert.True(seenDoc = v, "подписчик видит документ закрытого окна");
		Windows.UnsubscribeClosed(Seen);
		ObxWebFormWin.Build(ObxWebForm.form, v, w);
		win := OpenWin(v); win.Close;
		UnitAssert.EqualInt(1, seen, "после снятия не зовётся")
	END TestClosedSubscribe;

	PROCEDURE TestCloseFreesSlot*;
		(* закрытие окна освобождает его место, другие места не трогает; порча mutKeepOnClose — место остаётся *)
		VAR va, vb: Views.View; a, b: INTEGER; win: Windows.Window;
	BEGIN
		ObxWebFormWin.mutations := {};
		ObxWebFormWin.Build(ObxWebForm.form, va, a); ObxWebFormWin.Build(ObxWebForm.form, vb, b);
		win := OpenWin(va); win.Close;
		UnitAssert.True(~ObxWebFormWin.Live(a), "место закрытого окна свободно");
		UnitAssert.True(ObxWebFormWin.Live(b), "место другого окна занято");
		win := OpenWin(vb);
		ObxWebFormWin.mutations := {ObxWebFormWin.mutKeepOnClose};
		win.Close;
		ObxWebFormWin.mutations := {};
		UnitAssert.True(ObxWebFormWin.Live(b), "порча: закрытие не освобождает место")
	END TestCloseFreesSlot;

	PROCEDURE RecForm (OUT f: WebForm.Form);
		VAR r: Rec; n: INTEGER;
	BEGIN
		f.Init(500, "Save"); n := f.FromRecord(r);
		UnitAssert.EqualInt(3, n, "три поля из записи");
		f.Required(f.Index("name")); f.MinLen(f.Index("name"), 2); f.Range(f.Index("age"), 18, 120)
	END RecForm;

	PROCEDURE TestLoadStoreRecord*;
		(* окно, привязанное к записи: значения записи видны в элементах окна, правка в окне после приёма — в записи;
			непринятая форма запись не трогает; порча mutLoadNoWin — окно пустое *)
		VAR f: WebForm.Form; r: Rec; v: Views.View; w, iName, iAge, iNews: INTEGER; e: ARRAY 64 OF CHAR;
	BEGIN
		ObxWebFormWin.mutations := {};
		RecForm(f); iName := f.Index("name"); iAge := f.Index("age"); iNews := f.Index("news");
		r.name := "Анна"; r.age := 30; r.news := TRUE;
		ObxWebFormWin.Build(f, v, w); ObxWebFormWin.Load(w, r);
		UnitAssert.True(ObxWebFormWin.win[w].txt[iName] = "Анна", "имя из записи в поле окна");
		UnitAssert.True(ObxWebFormWin.win[w].txt[iAge] = "30", "возраст из записи");
		UnitAssert.True(ObxWebFormWin.win[w].chk[iNews], "флажок из записи");
		ObxWebFormWin.Error(w, iName, e); UnitAssert.True(e = "", "загруженное не показывает ошибок");
		ObxWebFormWin.SetText(w, iName, "B");
		ObxWebFormWin.SendWin(w);
		UnitAssert.True(~ObxWebFormWin.Store(w, r), "непринятая форма не пишет запись");
		UnitAssert.True(r.name = "Анна", "запись не тронута");
		ObxWebFormWin.SetText(w, iName, "Борис"); ObxWebFormWin.SetCheck(w, iNews, FALSE); ObxWebFormWin.SendWin(w);
		UnitAssert.True(ObxWebFormWin.Store(w, r), "принятая форма пишет запись");
		UnitAssert.True((r.name = "Борис") & (r.age = 30) & ~r.news, "правка окна в записи");
		ObxWebFormWin.mutations := {ObxWebFormWin.mutLoadNoWin};
		ObxWebFormWin.Build(f, v, w); ObxWebFormWin.Load(w, r);
		ObxWebFormWin.mutations := {};
		UnitAssert.True(ObxWebFormWin.win[w].txt[iName] = "", "порча: значения записи не в окне")
	END TestLoadStoreRecord;

	PROCEDURE TestProfileWindow*;
		(* пример окна профиля: открыто из записи profile, принятое окно пишет её обратно *)
		VAR v: Views.View; w: INTEGER;
	BEGIN
		ObxWebFormWin.profile.name := "Анна"; ObxWebFormWin.profile.age := 30; ObxWebFormWin.profile.news := FALSE;
		ObxWebFormWin.BuildProfile(v, w);
		UnitAssert.True(ObxWebFormWin.win[w].txt[0] = "Анна", "окно профиля — из записи");
		ObxWebFormWin.SetText(w, 0, "Вера"); ObxWebFormWin.SendWin(w);
		UnitAssert.True(ObxWebFormWin.win[w].accepted, "профиль принят");
		UnitAssert.True(ObxWebFormWin.profile.name = "Вера", "принятое окно записало профиль")
	END TestProfileWindow;

END Obx_devWebFormWin.

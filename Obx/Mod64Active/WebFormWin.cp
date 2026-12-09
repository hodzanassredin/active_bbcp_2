MODULE ObxWebFormWin;
(** Окно BlackBox из описания формы WebForm.Form (ADR 0108, несколько окон — ADR 0126): то же описание, что рисует
	страница WebElm, здесь рисует форму диалога BlackBox — подписи, поля ввода, флажки, переключатели вариантов списка,
	поле ошибки справа от каждого поля, кнопка отправки и итог. Проверки, зависимости, условные группы и отправка — те же
	методы WebForm.State: окно только переносит значения между элементами управления и состоянием.

	Окон до maxWin одновременно (форма у каждого своя, в том числе одна и та же форма в двух окнах). Окно — место w в
	массиве win: элементы управления связаны с переменными win[w].txt[i], .chk[i], .sel[i], .msg[i] по именам (Meta находит
	экспортированную переменную по пути), уведомитель Changed(n) получает n = w * 256 + номер поля, кнопка — SendWin(w).
	Место занимает Build; закрытие окна освобождает его место (подписка Windows.SubscribeClosed, ADR 0164); когда мест
	нет, новое окно занимает самое старое — оно устаревает (его элементы больше не связаны). Уведомитель Changed читает значение поля i окна w, зовёт State.Set, обновляет тексты ошибок и показывает или
	убирает строки полей, чья видимость изменилась (строка — на своём месте, свободное место остаётся пустым: строку, на
	которой стоит курсор, убирать нельзя, а условие поля ссылается только на поле с меньшим номером, поэтому убираются
	лишь строки ниже изменённой).

	Привязка к записи (ADR 0126, живой показ — п.28): форма из записи (WebForm.Form.FromRecord), Load(w, rec) — значения записи
	в состояние и в элементы окна w, Store(w, rec) — принятые значения окна в запись. Пример — окно профиля (OpenProfile):
	открывается из записи profile, принятое окно пишет её обратно.

	Команды: ObxWebFormWin.OpenRegistration — окно формы регистрации ObxWebForm (можно звать повторно: ещё одно окно);
	OpenProfile — окно профиля из записи profile;
	SendWin(w) — отправка (кнопка окна w). Итог отправки: win[w].status, при приёме — win[w].json (значения видимых
	полей, как у WriteJson) и StdLog. *)

	IMPORT Strings, Utf, Dialog, Ports, Views, Documents, Windows, Containers, Controls, FormModels, FormViews, FormControllers,
		StdLog, WebReply, WebForm, ObxWebForm;

	CONST
		maxField = WebForm.maxField; maxOpt = WebForm.maxOpt;
		maxWin* = 8;			(** окон одновременно *)
		valChars = 64;
		rowH = 8 * Ports.mm; top = 2 * Ports.mm;
		labX = 2 * Ports.mm; labW = 38 * Ports.mm;
		ctlX = 42 * Ports.mm; ctlW = 70 * Ports.mm;
		errX = 114 * Ports.mm; errW = 60 * Ports.mm;
		width = 178 * Ports.mm;
		me = "ObxWebFormWin";

		(** порчи — только для тестов (mutations) *)
		mutKeepOnClose* = 0;	(** закрытие окна не освобождает место *)
		mutLoadNoWin* = 1;		(** Load не переносит значения в элементы окна *)

	TYPE
		(** Запись примера окна профиля. *)
		Profile* = RECORD
			name*: ARRAY 24 OF CHAR;
			age*: INTEGER;
			news*: BOOLEAN
		END;

		Row = RECORD
			n: INTEGER;
			v: ARRAY maxOpt + 2 OF Views.View
		END;

		(** Переменные окна, с которыми связаны элементы управления (экспорт нужен Meta). *)
		Win* = RECORD
			txt*: ARRAY maxField OF ARRAY valChars OF CHAR;	(* текст, пароль, целое *)
			chk*: ARRAY maxField OF BOOLEAN;
			sel*: ARRAY maxField OF INTEGER;
			msg*: ARRAY maxField OF ARRAY 64 OF CHAR;		(* ошибка поля, пока она видна *)
			status*: ARRAY 64 OF CHAR;
			json*: ARRAY 1024 OF CHAR;
			accepted*: BOOLEAN
		END;

		Inst = POINTER TO RECORD
			form: WebForm.Form;
			st: WebForm.State;
			model: FormModels.Model;
			fview: FormViews.View;
			doc: Views.View;	(* документ окна: по нему закрытие окна находит место *)
			isProfile: BOOLEAN;	(* окно профиля: принятое пишет запись profile *)
			row: ARRAY maxField OF Row;
			on: ARRAY maxField OF BOOLEAN	(* строка поля сейчас в окне *)
		END;

	VAR
		win*: ARRAY maxWin OF Win;
		profile*: Profile;		(** запись окна профиля *)
		pform: WebForm.Form;
		inst: ARRAY maxWin OF Inst;
		nextWin: INTEGER;			(* место, которое займёт следующее окно, когда свободных нет *)
		jbody: WebReply.Body;
		mutations*: SET;	(** порчи для тестов *)

	(* --- строки и ссылки ---------------------------------------------------------------------------- *)

	PROCEDURE Ws (IN s: ARRAY OF SHORTCHAR; OUT w: ARRAY OF CHAR);
		VAR res: INTEGER;
	BEGIN
		Utf.Utf8ToString(s, w, res)
	END Ws;

	PROCEDURE Link (w: INTEGER; IN var: ARRAY OF CHAR; i: INTEGER; OUT l: Dialog.String);
		(* me.win[w].var[i] *)
		VAR n, k: ARRAY 12 OF CHAR;
	BEGIN
		Strings.IntToString(i, n); Strings.IntToString(w, k); l := me + ".win[" + k + "]." + var + "[" + n + "]"
	END Link;

	PROCEDURE Prop (): Controls.Prop;
		VAR p: Controls.Prop; k: INTEGER;
	BEGIN
		NEW(p); p.guard := ""; p.notifier := ""; p.label := ""; p.link := ""; p.level := 0;
		FOR k := 0 TO 4 DO p.opt[k] := FALSE END;
		RETURN p
	END Prop;

	(* --- строка поля ------------------------------------------------------------------------------- *)

	PROCEDURE Put (x: Inst; i: INTEGER; v: Views.View; l, w: INTEGER);
		(* элемент в строку поля i: левый край l, ширина w *)
		VAR t: INTEGER;
	BEGIN
		t := top + i * rowH;
		x.model.Insert(v, l, t, l + w, t + rowH - 2 * Ports.mm);
		x.row[i].v[x.row[i].n] := v; INC(x.row[i].n)
	END Put;

	PROCEDURE Note (w, i: INTEGER; VAR p: Controls.Prop);
		(* уведомитель Changed(w * 256 + i) *)
		VAR n: ARRAY 12 OF CHAR;
	BEGIN
		Strings.IntToString(w * 256 + i, n); p.notifier := me + ".Changed(" + n + ")"
	END Note;

	PROCEDURE AddRow (w, i: INTEGER);
		VAR x: Inst; p: Controls.Prop; s: ARRAY 64 OF SHORTCHAR; k, nopt, cw: INTEGER; kind: INTEGER;
	BEGIN
		x := inst[w];
		x.row[i].n := 0; kind := x.form.Kind(i);
		IF kind # WebForm.check THEN
			p := Prop(); x.form.Label(i, s); Ws(s, p.label); Put(x, i, Controls.dir.NewCaption(p), labX, labW)
		END;
		CASE kind OF
		| WebForm.check:
			p := Prop(); x.form.Label(i, s); Ws(s, p.label); Link(w, "chk", i, p.link); Note(w, i, p);
			Put(x, i, Controls.dir.NewCheckBox(p), ctlX, ctlW)
		| WebForm.select:
			nopt := x.form.Options(i); cw := ctlW;
			IF nopt > 0 THEN cw := ctlW DIV nopt END;
			IF cw > 24 * Ports.mm THEN cw := 24 * Ports.mm END;
			FOR k := 0 TO nopt - 1 DO
				p := Prop(); x.form.OptionLabel(i, k, s); Ws(s, p.label); Link(w, "sel", i, p.link); Note(w, i, p); p.level := k;
				Put(x, i, Controls.dir.NewRadioButton(p), ctlX + k * cw, cw)
			END
		ELSE
			p := Prop(); Link(w, "txt", i, p.link); Note(w, i, p); p.opt[Controls.left] := TRUE;
			IF kind = WebForm.password THEN p.opt[Controls.password] := TRUE END;
			Put(x, i, Controls.dir.NewField(p), ctlX, ctlW)
		END;
		p := Prop(); Link(w, "msg", i, p.link); p.guard := me + ".ReadOnly(0)"; p.opt[Controls.left] := TRUE;
		Put(x, i, Controls.dir.NewField(p), errX, errW);
		x.on[i] := TRUE
	END AddRow;

	PROCEDURE DelRow (w, i: INTEGER);
		VAR x: Inst; k: INTEGER;
	BEGIN
		x := inst[w];
		FOR k := 0 TO x.row[i].n - 1 DO x.model.Delete(x.row[i].v[k]); x.row[i].v[k] := NIL END;
		x.row[i].n := 0; x.on[i] := FALSE
	END DelRow;

	PROCEDURE ReadOnly* (n: INTEGER; VAR par: Dialog.Par);
		(** Защита поля ошибки: только для чтения. *)
	BEGIN
		par.readOnly := TRUE
	END ReadOnly;

	(* --- значения между окном и состоянием ------------------------------------------------------------ *)

	PROCEDURE Take (w, i: INTEGER);
		(* значение элемента поля i окна w — в состояние *)
		VAR x: Inst; u: ARRAY 4 * valChars OF SHORTCHAR; res: INTEGER; n: ARRAY 12 OF SHORTCHAR; d: ARRAY 12 OF CHAR;
	BEGIN
		x := inst[w];
		CASE x.form.Kind(i) OF
		| WebForm.check:
			IF win[w].chk[i] THEN x.st.Set(x.form, i, "1") ELSE x.st.Set(x.form, i, "0") END
		| WebForm.select:
			Strings.IntToString(win[w].sel[i], d); Utf.StringToUtf8(d, n, res); x.st.Set(x.form, i, n)
		ELSE
			Utf.StringToUtf8(win[w].txt[i], u, res); x.st.Set(x.form, i, u)
		END
	END Take;

	PROCEDURE Refresh (w: INTEGER);
		(* тексты ошибок; строки, чья видимость изменилась; итог *)
		VAR x: Inst; i: INTEGER; t: ARRAY 48 OF SHORTCHAR; m: ARRAY 64 OF CHAR;
	BEGIN
		x := inst[w];
		FOR i := 0 TO x.form.n - 1 DO
			IF x.st.Shown(i) & x.st.Visible(i) THEN WebForm.ErrorText(x.form, i, x.st.err[i], t); Ws(t, m) ELSE m := "" END;
			IF m # win[w].msg[i] THEN win[w].msg[i] := m$; Dialog.UpdateString(win[w].msg[i]) END;
			IF x.st.Visible(i) & ~x.on[i] THEN AddRow(w, i)
			ELSIF ~x.st.Visible(i) & x.on[i] THEN DelRow(w, i) END
		END
	END Refresh;

	PROCEDURE Changed* (n, op, from, to: INTEGER);
		(** Уведомитель элементов поля n MOD 256 окна n DIV 256: значение — в состояние, ошибки и видимость — в окно. *)
		VAR w, i: INTEGER;
	BEGIN
		w := n DIV 256; i := n MOD 256;
		IF (w >= 0) & (w < maxWin) & (inst[w] # NIL) & (i < inst[w].form.n) THEN
			IF inst[w].st.accepted THEN win[w].status := ""; Dialog.UpdateString(win[w].status) END;
			Take(w, i); Refresh(w)
		END
	END Changed;

	PROCEDURE Show (w: INTEGER);
		(* значения состояния — в элементы окна w (после Load) *)
		VAR x: Inst; i: INTEGER; u: ARRAY WebForm.valLen OF SHORTCHAR;
	BEGIN
		x := inst[w];
		FOR i := 0 TO x.form.n - 1 DO
			CASE x.form.Kind(i) OF
			| WebForm.check: win[w].chk[i] := x.st.Checked(i); Dialog.UpdateBool(win[w].chk[i])
			| WebForm.select: win[w].sel[i] := x.st.Int(i); Dialog.UpdateInt(win[w].sel[i])
			ELSE x.st.Str(i, u); Ws(u, win[w].txt[i]); Dialog.UpdateString(win[w].txt[i])
			END
		END
	END Show;

	PROCEDURE Load* (w: INTEGER; IN rec: ANYREC);
		(** Значения записи rec — в состояние и в элементы окна w; ошибки не показаны, пока поле не тронуто. Пред: форма
			окна построена FromRecord для типа rec (иначе трап 25 WebForm.State.Load). *)
	BEGIN
		inst[w].st.Load(inst[w].form, rec);
		IF ~(mutLoadNoWin IN mutations) THEN Show(w) END;
		win[w].status := ""; win[w].json := ""; win[w].accepted := FALSE; Dialog.UpdateString(win[w].status);
		Refresh(w)
	END Load;

	PROCEDURE Store* (w: INTEGER; VAR rec: ANYREC): BOOLEAN;
		(** Принятые значения окна w — в запись rec (WebForm.State.Store): FALSE — окно не принято, запись не тронута. *)
	BEGIN
		RETURN inst[w].st.Store(inst[w].form, rec)
	END Store;

	(* --- окно -------------------------------------------------------------------------------------------- *)

	PROCEDURE Slot (): INTEGER;
		(* свободное место; нет — самое старое занятое (round robin) *)
		VAR w: INTEGER;
	BEGIN
		FOR w := 0 TO maxWin - 1 DO IF inst[w] = NIL THEN RETURN w END END;
		w := nextWin; nextWin := (nextWin + 1) MOD maxWin;
		RETURN w
	END Slot;

	PROCEDURE Build* (IN f: WebForm.Form; OUT v: Views.View; OUT w: INTEGER);
		(** Окно формы f на свободном месте w: форма диалога с элементами для видимых полей. Состояние — новое
			(WebForm.State.Init). Мест нет — окно занимает самое старое (его элементы устаревают). *)
		VAR i, h: INTEGER; c: Containers.Controller; p: Controls.Prop; s: ARRAY 48 OF SHORTCHAR; d: Views.View; x: Inst;
			k: ARRAY 12 OF CHAR;
	BEGIN
		ASSERT(f.n > 0, 20);
		w := Slot();
		NEW(x); inst[w] := x;
		x.form := f; x.st.Init(x.form); x.isProfile := FALSE;
		win[w].status := ""; win[w].json := ""; win[w].accepted := FALSE;
		FOR i := 0 TO maxField - 1 DO
			win[w].txt[i] := ""; win[w].chk[i] := FALSE; win[w].sel[i] := -1; win[w].msg[i] := ""; x.on[i] := FALSE; x.row[i].n := 0
		END;
		x.model := FormModels.dir.New();
		x.fview := FormViews.dir.New(x.model); c := x.fview.ThisController();
		IF c # NIL THEN c.SetOpts(Containers.mask) ELSE x.fview.SetController(FormControllers.dir.NewController(Containers.mask)) END;
		Refresh(w);
		(* кнопка отправки и итог — под последней строкой *)
		h := top + x.form.n * rowH;
		Strings.IntToString(w, k);
		p := Prop(); x.form.SubmitLabel(s); Ws(s, p.label); p.link := me + ".SendWin(" + k + ")"; p.opt[Controls.default] := TRUE;
		d := Controls.dir.NewPushButton(p); x.model.Insert(d, ctlX, h, ctlX + 30 * Ports.mm, h + 6 * Ports.mm);
		p := Prop(); p.link := me + ".win[" + k + "].status"; p.opt[Controls.left] := TRUE; p.guard := me + ".ReadOnly(0)";
		d := Controls.dir.NewField(p); x.model.Insert(d, errX - 30 * Ports.mm, h, width, h + 6 * Ports.mm);
		v := Documents.dir.New(x.fview, width, h + 10 * Ports.mm); x.doc := v
	END Build;

	PROCEDURE Closed (cw: Windows.Window);
		(* подписчик Windows: закрыто окно с документом места w — место свободно *)
		VAR w: INTEGER;
	BEGIN
		IF (cw.doc = NIL) OR (mutKeepOnClose IN mutations) THEN RETURN END;
		FOR w := 0 TO maxWin - 1 DO
			IF (inst[w] # NIL) & (inst[w].doc = cw.doc) THEN inst[w] := NIL END
		END
	END Closed;

	PROCEDURE Open* (IN f: WebForm.Form; IN title: ARRAY OF CHAR);
		VAR v: Views.View; t: Views.Title; w: INTEGER;
	BEGIN
		t := title$; Build(f, v, w); Views.OpenAux(v, t)
	END Open;

	PROCEDURE Rows* (w: INTEGER): INTEGER;
		(** Строк полей сейчас в окне w (видимых полей). *)
		VAR i, n: INTEGER;
	BEGIN
		n := 0; FOR i := 0 TO inst[w].form.n - 1 DO IF inst[w].on[i] THEN INC(n) END END;
		RETURN n
	END Rows;

	PROCEDURE Model* (w: INTEGER): FormModels.Model;
		(** Модель формы окна w (для проверки элементов). *)
	BEGIN
		RETURN inst[w].model
	END Model;

	PROCEDURE Live* (w: INTEGER): BOOLEAN;
		(** Место w занято окном. *)
	BEGIN
		RETURN (w >= 0) & (w < maxWin) & (inst[w] # NIL)
	END Live;

	PROCEDURE SetText* (w, i: INTEGER; IN s: ARRAY OF CHAR);
		(** Ввод в текстовое, парольное или целое поле i окна w — как правка в окне. *)
	BEGIN
		win[w].txt[i] := s$; Dialog.UpdateString(win[w].txt[i]); Changed(w * 256 + i, 0, 0, 0)
	END SetText;

	PROCEDURE SetCheck* (w, i: INTEGER; on: BOOLEAN);
		(** Флажок i окна w. *)
	BEGIN
		win[w].chk[i] := on; Dialog.UpdateBool(win[w].chk[i]); Changed(w * 256 + i, 0, 0, 0)
	END SetCheck;

	PROCEDURE SetOption* (w, i, k: INTEGER);
		(** Вариант k списка i окна w. *)
	BEGIN
		win[w].sel[i] := k; Dialog.UpdateInt(win[w].sel[i]); Changed(w * 256 + i, 0, 0, 0)
	END SetOption;

	PROCEDURE Error* (w, i: INTEGER; OUT s: ARRAY OF CHAR);
		(** Текст ошибки поля i, показанный в окне w («» — нет). *)
	BEGIN
		s := win[w].msg[i]$
	END Error;

	PROCEDURE SendWin* (w: INTEGER);
		(** Отправка окна w: проверка всех полей; при приёме — json и StdLog. *)
		VAR i: INTEGER; j: WebReply.Json; u: ARRAY 1024 OF SHORTCHAR; x: Inst;
	BEGIN
		IF (w < 0) OR (w >= maxWin) OR (inst[w] = NIL) THEN RETURN END;
		x := inst[w];
		win[w].accepted := x.st.Submit(x.form);
		Refresh(w);
		IF win[w].accepted THEN
			win[w].status := "accepted";
			jbody.Reset(); j.Init(jbody); x.st.WriteJson(x.form, j);
			FOR i := 0 TO MIN(jbody.n, LEN(u) - 1) - 1 DO u[i] := SHORT(CHR(jbody.Byte(i))) END;
			u[MIN(jbody.n, LEN(u) - 1)] := 0X;
			Ws(u, win[w].json); StdLog.String(win[w].json); StdLog.Ln;
			IF x.isProfile & Store(w, profile) THEN StdLog.String("profile saved: " + profile.name); StdLog.Ln END
		ELSE win[w].status := "fix the errors"; win[w].json := "" END;
		Dialog.UpdateString(win[w].status)
	END SendWin;

	PROCEDURE OpenRegistration*;
		(** Окно формы регистрации ObxWebForm: то же описание, что у страницы /reg/. Повторный вызов — ещё одно окно
			(до maxWin), у каждого своё состояние. *)
	BEGIN
		Open(ObxWebForm.form, "Registration")
	END OpenRegistration;

	PROCEDURE BuildProfile* (OUT v: Views.View; OUT w: INTEGER);
		(** Окно профиля на месте w: значения из записи profile; принятое окно пишет её обратно. *)
	BEGIN
		Build(pform, v, w); inst[w].isProfile := TRUE; Load(w, profile)
	END BuildProfile;

	PROCEDURE OpenProfile*;
		(** Окно профиля из записи profile. *)
		VAR v: Views.View; w: INTEGER;
	BEGIN
		BuildProfile(v, w); Views.OpenAux(v, "Profile")
	END OpenProfile;

	PROCEDURE Init;
		VAR ok: BOOLEAN; n: INTEGER; p: Profile;
	BEGIN
		pform.Init(700, "Save profile"); n := pform.FromRecord(p);
		pform.Required(pform.Index("name")); pform.MinLen(pform.Index("name"), 2); pform.MaxLen(pform.Index("name"), 20);
		pform.Range(pform.Index("age"), 18, 120);
		profile.name := "Anna"; profile.age := 30; profile.news := TRUE;
		jbody := WebReply.NewBody(1024);
		nextWin := 0;
		Windows.SubscribeClosed(Closed, ok); ASSERT(ok, 100)
	END Init;

BEGIN
	Init
CLOSE
	Windows.UnsubscribeClosed(Closed)
END ObxWebFormWin.

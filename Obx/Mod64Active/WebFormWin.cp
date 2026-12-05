MODULE ObxWebFormWin;
(** Окно BlackBox из описания формы WebForm.Form (ADR 0108): то же описание, что рисует страница WebElm, здесь рисует
	форму диалога BlackBox — подписи, поля ввода, флажки, переключатели вариантов списка, поле ошибки справа от
	каждого поля, кнопка отправки и итог. Проверки, зависимости, условные группы и отправка — те же методы WebForm.State:
	окно только переносит значения между элементами управления и состоянием.

	Элементы управления связаны с переменными этого модуля по именам (txt[i], chk[i], sel[i], msg[i]), потому окно одно
	на модуль: Build/Open заново — прежнее окно устаревает. Уведомитель Changed(i) читает значение поля i, зовёт
	State.Set, обновляет тексты ошибок и показывает или убирает строки полей, чья видимость изменилась (строка — на
	своём месте, свободное место остаётся пустым: строку, на которой стоит курсор, убирать нельзя, а условие поля
	ссылается только на поле с меньшим номером, поэтому убираются лишь строки ниже изменённой).

	Команды: ObxWebFormWin.OpenRegistration — окно формы регистрации ObxWebForm; Send — отправка (кнопка окна).
	Итог отправки: status, при приёме — json (значения видимых полей, как у WriteJson) и StdLog. *)

	IMPORT Strings, Utf, Dialog, Ports, Views, Documents, Containers, Controls, FormModels, FormViews, FormControllers,
		StdLog, WebReply, WebForm, ObxWebForm;

	CONST
		maxField = WebForm.maxField; maxOpt = WebForm.maxOpt;
		valChars = 64;
		rowH = 8 * Ports.mm; top = 2 * Ports.mm;
		labX = 2 * Ports.mm; labW = 38 * Ports.mm;
		ctlX = 42 * Ports.mm; ctlW = 70 * Ports.mm;
		errX = 114 * Ports.mm; errW = 60 * Ports.mm;
		width = 178 * Ports.mm;
		me = "ObxWebFormWin";

	TYPE
		Row = RECORD
			n: INTEGER;
			v: ARRAY maxOpt + 2 OF Views.View
		END;

	VAR
		form: WebForm.Form;
		st: WebForm.State;
		txt*: ARRAY maxField OF ARRAY valChars OF CHAR;	(* экспорт нужен Meta: элемент находит переменную по имени; текст, пароль, целое *)
		chk*: ARRAY maxField OF BOOLEAN;
		sel*: ARRAY maxField OF INTEGER;
		msg*: ARRAY maxField OF ARRAY 64 OF CHAR;		(* ошибка поля, пока она видна *)
		status-: ARRAY 64 OF CHAR;
		json-: ARRAY 1024 OF CHAR;
		accepted-: BOOLEAN;
		model: FormModels.Model;
		fview: FormViews.View;
		row: ARRAY maxField OF Row;
		on: ARRAY maxField OF BOOLEAN;	(* строка поля сейчас в окне *)
		jbody: WebReply.Body;

	(* --- строки и ссылки ---------------------------------------------------------------------------- *)

	PROCEDURE Ws (IN s: ARRAY OF SHORTCHAR; OUT w: ARRAY OF CHAR);
		VAR res: INTEGER;
	BEGIN
		Utf.Utf8ToString(s, w, res)
	END Ws;

	PROCEDURE Link (IN var: ARRAY OF CHAR; i: INTEGER; OUT l: Dialog.String);
		VAR n: ARRAY 12 OF CHAR;
	BEGIN
		Strings.IntToString(i, n); l := me + "." + var + "[" + n + "]"
	END Link;

	PROCEDURE Prop (): Controls.Prop;
		VAR p: Controls.Prop; k: INTEGER;
	BEGIN
		NEW(p); p.guard := ""; p.notifier := ""; p.label := ""; p.link := ""; p.level := 0;
		FOR k := 0 TO 4 DO p.opt[k] := FALSE END;
		RETURN p
	END Prop;

	(* --- строка поля ------------------------------------------------------------------------------- *)

	PROCEDURE Put (i: INTEGER; v: Views.View; l, w: INTEGER);
		(* элемент в строку поля i: левый край l, ширина w *)
		VAR t: INTEGER;
	BEGIN
		t := top + i * rowH;
		model.Insert(v, l, t, l + w, t + rowH - 2 * Ports.mm);
		row[i].v[row[i].n] := v; INC(row[i].n)
	END Put;

	PROCEDURE Note (i: INTEGER; VAR p: Controls.Prop);
		(* уведомитель Changed(i) *)
		VAR n: ARRAY 12 OF CHAR;
	BEGIN
		Strings.IntToString(i, n); p.notifier := me + ".Changed(" + n + ")"
	END Note;

	PROCEDURE AddRow (i: INTEGER);
		VAR p: Controls.Prop; s: ARRAY 64 OF SHORTCHAR; k, nopt, w: INTEGER; kind: INTEGER;
	BEGIN
		row[i].n := 0; kind := form.Kind(i);
		IF kind # WebForm.check THEN
			p := Prop(); form.Label(i, s); Ws(s, p.label); Put(i, Controls.dir.NewCaption(p), labX, labW)
		END;
		CASE kind OF
		| WebForm.check:
			p := Prop(); form.Label(i, s); Ws(s, p.label); Link("chk", i, p.link); Note(i, p);
			Put(i, Controls.dir.NewCheckBox(p), ctlX, ctlW)
		| WebForm.select:
			nopt := form.Options(i); w := ctlW;
			IF nopt > 0 THEN w := ctlW DIV nopt END;
			IF w > 24 * Ports.mm THEN w := 24 * Ports.mm END;
			FOR k := 0 TO nopt - 1 DO
				p := Prop(); form.OptionLabel(i, k, s); Ws(s, p.label); Link("sel", i, p.link); Note(i, p); p.level := k;
				Put(i, Controls.dir.NewRadioButton(p), ctlX + k * w, w)
			END
		ELSE
			p := Prop(); Link("txt", i, p.link); Note(i, p); p.opt[Controls.left] := TRUE;
			IF kind = WebForm.password THEN p.opt[Controls.password] := TRUE END;
			Put(i, Controls.dir.NewField(p), ctlX, ctlW)
		END;
		p := Prop(); Link("msg", i, p.link); p.guard := me + ".ReadOnly(0)"; p.opt[Controls.left] := TRUE;
		Put(i, Controls.dir.NewField(p), errX, errW);
		on[i] := TRUE
	END AddRow;

	PROCEDURE DelRow (i: INTEGER);
		VAR k: INTEGER;
	BEGIN
		FOR k := 0 TO row[i].n - 1 DO model.Delete(row[i].v[k]); row[i].v[k] := NIL END;
		row[i].n := 0; on[i] := FALSE
	END DelRow;

	PROCEDURE ReadOnly* (n: INTEGER; VAR par: Dialog.Par);
		(** Защита поля ошибки: только для чтения. *)
	BEGIN
		par.readOnly := TRUE
	END ReadOnly;

	(* --- значения между окном и состоянием ------------------------------------------------------------ *)

	PROCEDURE Take (i: INTEGER);
		(* значение элемента поля i — в состояние *)
		VAR u: ARRAY 4 * valChars OF SHORTCHAR; res: INTEGER; n: ARRAY 12 OF SHORTCHAR; d: ARRAY 12 OF CHAR;
	BEGIN
		CASE form.Kind(i) OF
		| WebForm.check:
			IF chk[i] THEN st.Set(form, i, "1") ELSE st.Set(form, i, "0") END
		| WebForm.select:
			Strings.IntToString(sel[i], d); Utf.StringToUtf8(d, n, res); st.Set(form, i, n)
		ELSE
			Utf.StringToUtf8(txt[i], u, res); st.Set(form, i, u)
		END
	END Take;

	PROCEDURE Refresh;
		(* тексты ошибок; строки, чья видимость изменилась; итог *)
		VAR i: INTEGER; t: ARRAY 48 OF SHORTCHAR; w: ARRAY 64 OF CHAR;
	BEGIN
		FOR i := 0 TO form.n - 1 DO
			IF st.Shown(i) & st.Visible(i) THEN WebForm.ErrorText(form, i, st.err[i], t); Ws(t, w) ELSE w := "" END;
			IF w # msg[i] THEN msg[i] := w$; Dialog.UpdateString(msg[i]) END;
			IF st.Visible(i) & ~on[i] THEN AddRow(i)
			ELSIF ~st.Visible(i) & on[i] THEN DelRow(i) END
		END
	END Refresh;

	PROCEDURE Changed* (n, op, from, to: INTEGER);
		(** Уведомитель элементов поля n: значение — в состояние, ошибки и видимость — в окно. *)
	BEGIN
		IF (n >= 0) & (n < form.n) THEN
			IF st.accepted THEN status := ""; Dialog.UpdateString(status) END;
			Take(n); Refresh
		END
	END Changed;

	(* --- окно -------------------------------------------------------------------------------------------- *)

	PROCEDURE Build* (IN f: WebForm.Form; OUT v: Views.View);
		(** Окно формы f: форма диалога с элементами для видимых полей. Состояние — новое (WebForm.State.Init). *)
		VAR i, h: INTEGER; c: Containers.Controller; p: Controls.Prop; s: ARRAY 48 OF SHORTCHAR; d: Views.View;
	BEGIN
		ASSERT(f.n > 0, 20);
		form := f; st.Init(form); status := ""; json := ""; accepted := FALSE;
		FOR i := 0 TO maxField - 1 DO
			txt[i] := ""; chk[i] := FALSE; sel[i] := -1; msg[i] := ""; on[i] := FALSE; row[i].n := 0
		END;
		model := FormModels.dir.New();
		fview := FormViews.dir.New(model); c := fview.ThisController();
		IF c # NIL THEN c.SetOpts(Containers.mask) ELSE fview.SetController(FormControllers.dir.NewController(Containers.mask)) END;
		Refresh;
		(* кнопка отправки и итог — под последней строкой *)
		h := top + form.n * rowH;
		p := Prop(); form.SubmitLabel(s); Ws(s, p.label); p.link := me + ".Send"; p.opt[Controls.default] := TRUE;
		d := Controls.dir.NewPushButton(p); model.Insert(d, ctlX, h, ctlX + 30 * Ports.mm, h + 6 * Ports.mm);
		p := Prop(); p.link := me + ".status"; p.opt[Controls.left] := TRUE; p.guard := me + ".ReadOnly(0)";
		d := Controls.dir.NewField(p); model.Insert(d, errX - 30 * Ports.mm, h, width, h + 6 * Ports.mm);
		v := Documents.dir.New(fview, width, h + 10 * Ports.mm)
	END Build;

	PROCEDURE Open* (IN f: WebForm.Form; IN title: ARRAY OF CHAR);
		VAR v: Views.View; t: Views.Title;
	BEGIN
		t := title$; Build(f, v); Views.OpenAux(v, t)
	END Open;

	PROCEDURE Rows* (): INTEGER;
		(** Строк полей сейчас в окне (видимых полей). *)
		VAR i, n: INTEGER;
	BEGIN
		n := 0; FOR i := 0 TO form.n - 1 DO IF on[i] THEN INC(n) END END;
		RETURN n
	END Rows;

	PROCEDURE Model* (): FormModels.Model;
		(** Модель формы окна (для проверки элементов). *)
	BEGIN
		RETURN model
	END Model;

	PROCEDURE SetText* (i: INTEGER; IN s: ARRAY OF CHAR);
		(** Ввод в текстовое, парольное или целое поле i — как правка в окне. *)
	BEGIN
		txt[i] := s$; Dialog.UpdateString(txt[i]); Changed(i, 0, 0, 0)
	END SetText;

	PROCEDURE SetCheck* (i: INTEGER; on: BOOLEAN);
		(** Флажок i. *)
	BEGIN
		chk[i] := on; Dialog.UpdateBool(chk[i]); Changed(i, 0, 0, 0)
	END SetCheck;

	PROCEDURE SetOption* (i, k: INTEGER);
		(** Вариант k списка i. *)
	BEGIN
		sel[i] := k; Dialog.UpdateInt(sel[i]); Changed(i, 0, 0, 0)
	END SetOption;

	PROCEDURE Error* (i: INTEGER; OUT s: ARRAY OF CHAR);
		(** Текст ошибки поля i, показанный в окне («» — нет). *)
	BEGIN
		s := msg[i]$
	END Error;

	PROCEDURE Send*;
		(** Отправка: проверка всех полей; при приёме — json и StdLog. *)
		VAR i: INTEGER; j: WebReply.Json; u: ARRAY 1024 OF SHORTCHAR;
	BEGIN
		accepted := st.Submit(form);
		Refresh;
		IF accepted THEN
			status := "accepted";
			jbody.Reset(); j.Init(jbody); st.WriteJson(form, j);
			FOR i := 0 TO MIN(jbody.n, LEN(u) - 1) - 1 DO u[i] := SHORT(CHR(jbody.Byte(i))) END;
			u[MIN(jbody.n, LEN(u) - 1)] := 0X;
			Ws(u, json); StdLog.String(json); StdLog.Ln
		ELSE status := "fix the errors"; json := "" END;
		Dialog.UpdateString(status)
	END Send;

	PROCEDURE OpenRegistration*;
		(** Окно формы регистрации ObxWebForm: то же описание, что у страницы /reg/. *)
	BEGIN
		Open(ObxWebForm.form, "Registration")
	END OpenRegistration;

BEGIN
	jbody := WebReply.NewBody(1024)
END ObxWebFormWin.

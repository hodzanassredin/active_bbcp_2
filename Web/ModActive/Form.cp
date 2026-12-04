MODULE WebForm;
(** Формы поверх WebElm (ADR 0101): описание формы — поля, виды, проверки, зависимости по индексам, условные группы —
	отдельно от вида; вид рисует форму разметкой WebReply.Html в буфер WebElm; ввод приходит событиями WebElm;
	ошибки — по полям; отправка — целиком. Слой 3 мини-фреймворка Web (после WebChain/WebReply и WebElm).

	Две части.
	- Form — описание, строится один раз при старте (методы Add, Required, MinLen, MaxLen, Range, Email, Same,
	  MustCheck, Option, ShowWhen, Group) и дальше только читается: одно на все сессии приложения. Поле — номер
	  (результат Add). Проверки — данные (вид правила и числа), не замыкания; зависимость «проверка поля i читает
	  поле j» (Same) записывается как обратная связь rdep у j: изменили j — перепроверили i. Условная группа —
	  условие видимости «поле ref (меньший номер) равно/не равно значению»; скрытое поле не рисуется, не
	  проверяется и не попадает в JSON.
	- State — состояние формы одной сессии, запись без указателей: поле записи модели WebElm.Model рядом с остальным
	  состоянием. Значения (строка и число на поле), ошибки, множества «трогали / виден / с ошибкой», итог отправки.
	  Init, Handle (событие WebElm: ввод в поле или отправка), Set (значение поля), SetError (ошибка, которую знает
	  только актор: «имя занято»), Submit, Render (вид), WriteJson (значения видимых полей).

	События. Форма занимает коды base .. base + maxField: base + i — ввод в поле i (аргумент — значение: текст,
	целое, 0 или 1 у флажка, номер варианта у списка, -1 — не выбрано), base + maxField — отправка. Элемент формы
	несёт data-submit с data-arg="" (пустой аргумент: сценарий страницы не берёт значение первого поля).

	Ошибка поля показывается, если поле трогали (пришёл ввод) или форму отправляли. Правки после отправки снимают
	признак «принято». Поля видимых групп проверяются при каждом изменении своих данных и при отправке.

	Ноль выделений на событие: Set, Handle, Submit, Render и WriteJson работают на стеке и в буфере вызывающего.
	Выделения — только при построении описания (Form — запись без указателей, NEW не нужен). *)

	IMPORT WebReply, WebElm;

	CONST
		maxField* = 32;		(** полей в форме (SET — 32 члена) *)
		valLen* = 64;			(** байт значения поля вместе с 0X *)
		maxOpt* = 8;			(** вариантов списка *)
		maxRule* = 4;			(** правил на поле *)

		(** вид поля *)
		text* = 0; int* = 1; check* = 2; select* = 3; password* = 4;

		(** правила *)
		rRequired* = 1; rMinLen* = 2; rMaxLen* = 3; rRange* = 4; rEmail* = 5; rSame* = 6; rMustCheck* = 7;

		(** коды ошибок поля; 0 — нет *)
		ok* = 0; errRequired* = 1; errShort* = 2; errLong* = 3; errRange* = 4; errEmail* = 5; errSame* = 6;
		errNotInt* = 7; errMust* = 8; errExternal* = 9;

		(** условия видимости *)
		eq* = 1; ne* = 2;

		(** результат Handle *)
		hNone* = 0; hEdit* = 1; hSubmit* = 2;

		(** порчи — только для тестов (mutations) *)
		mutNoCheck* = 0;		(** ввод не запускает проверку: ошибки устаревают *)
		mutNoDep* = 1;			(** зависимые поля не перепроверяются *)
		mutWrongDep* = 2;		(** перепроверяются поля, от которых зависит изменённое, а не зависящие от него *)
		mutNoGate* = 3;			(** отправка принимается без проверки ошибок *)
		mutHiddenChecked* = 4;	(** скрытые поля проверяются как видимые *)

	TYPE
		Rule = RECORD kind, a, b, ref: INTEGER END;

		Field = RECORD
			name: ARRAY 24 OF SHORTCHAR;
			label: ARRAY 48 OF SHORTCHAR;
			kind: INTEGER;
			nr: INTEGER;
			rule: ARRAY maxRule OF Rule;
			dep, rdep: SET;			(* dep — поля, которые читают правила этого; rdep — поля, чьи правила читают это *)
			condRef, condOp, condVal: INTEGER;	(* условие видимости; condRef < 0 — всегда видно *)
			nopt: INTEGER;
			opt: ARRAY maxOpt OF ARRAY 32 OF SHORTCHAR
		END;

		Form* = RECORD
			n-: INTEGER;
			base-: INTEGER;
			submit: ARRAY 24 OF SHORTCHAR;
			field: ARRAY maxField OF Field
		END;

		State* = RECORD
			txt: ARRAY maxField OF ARRAY valLen OF SHORTCHAR;
			num: ARRAY maxField OF INTEGER;	(* целое / 0,1 / номер варианта (-1 — нет) / длина текста *)
			err-: ARRAY maxField OF INTEGER;	(** ошибка поля (коды err...) *)
			ext: ARRAY maxField OF INTEGER;	(* внешняя ошибка актора *)
			vis-, touched-, bad-, badNum: SET;	(** виден; трогали; с ошибкой *)
			submitted-: BOOLEAN;			(** форму отправляли *)
			valid-: BOOLEAN;				(** нет ошибок в видимых полях *)
			accepted-: BOOLEAN;			(** последняя отправка принята (и после неё нет правок) *)
			submits-, rejects-, changes-: INTEGER
		END;

	VAR
		mutations*: SET;	(** порчи для тестов *)

	(* --- вспомогательное ------------------------------------------------------------------------------ *)

	PROCEDURE Put (IN src: ARRAY OF SHORTCHAR; VAR dst: ARRAY OF SHORTCHAR);
		(* копия с обрезкой по границе знака UTF-8 *)
		VAR n, i: INTEGER;
	BEGIN
		n := 0; WHILE src[n] # 0X DO INC(n) END;
		IF n > LEN(dst) - 1 THEN
			n := LEN(dst) - 1;
			WHILE (n > 0) & (ORD(src[n]) DIV 64 = 2) DO DEC(n) END	(* src[n] — продолжение 10xxxxxx *)
		END;
		FOR i := 0 TO n - 1 DO dst[i] := src[i] END;
		dst[n] := 0X
	END Put;

	PROCEDURE Chars (IN s: ARRAY OF SHORTCHAR): INTEGER;
		(* знаков UTF-8 *)
		VAR i, n: INTEGER;
	BEGIN
		i := 0; n := 0;
		WHILE s[i] # 0X DO IF ORD(s[i]) DIV 64 # 2 THEN INC(n) END; INC(i) END;
		RETURN n
	END Chars;

	PROCEDURE ParseInt (IN s: ARRAY OF SHORTCHAR; OUT v: INTEGER): BOOLEAN;
		(* знак и 1..9 цифр *)
		VAR i, d: INTEGER; neg: BOOLEAN;
	BEGIN
		v := 0; i := 0; neg := FALSE;
		IF s[0] = "-" THEN neg := TRUE; i := 1 END;
		IF (s[i] = 0X) OR (LEN(s$) - i > 9) THEN RETURN FALSE END;
		WHILE s[i] # 0X DO
			d := ORD(s[i]) - ORD("0");
			IF (d < 0) OR (d > 9) THEN v := 0; RETURN FALSE END;
			v := v * 10 + d; INC(i)
		END;
		IF neg THEN v := -v END;
		RETURN TRUE
	END ParseInt;

	PROCEDURE IsEmail (IN s: ARRAY OF SHORTCHAR): BOOLEAN;
		(* локальная часть, одна «@», в домене точка не первой и не последней *)
		VAR i, at, dot, n: INTEGER;
	BEGIN
		at := -1; dot := -1; n := 0;
		WHILE s[n] # 0X DO
			IF s[n] = " " THEN RETURN FALSE END;
			IF s[n] = "@" THEN IF at >= 0 THEN RETURN FALSE END; at := n END;
			IF (s[n] = ".") & (at >= 0) THEN dot := n END;
			INC(n)
		END;
		RETURN (at > 0) & (dot > at + 1) & (dot < n - 1)
	END IsEmail;

	(* --- описание формы ------------------------------------------------------------------------------- *)

	PROCEDURE (VAR f: Form) Init* (base: INTEGER; IN submitLabel: ARRAY OF SHORTCHAR), NEW;
		(** Пустая форма; события — коды base .. base + maxField. *)
	BEGIN
		ASSERT(base >= 0, 20);
		f.n := 0; f.base := base; Put(submitLabel, f.submit)
	END Init;

	PROCEDURE (VAR f: Form) Add* (IN name, label: ARRAY OF SHORTCHAR; kind: INTEGER; OUT i: INTEGER), NEW;
		(** Поле: name — id и ключ JSON, label — подпись. Пред: места нет — 20; вид — 21. *)
	BEGIN
		ASSERT(f.n < maxField, 20); ASSERT((kind >= text) & (kind <= password), 21);
		i := f.n; INC(f.n);
		Put(name, f.field[i].name); Put(label, f.field[i].label);
		f.field[i].kind := kind; f.field[i].nr := 0; f.field[i].dep := {}; f.field[i].rdep := {};
		f.field[i].condRef := -1; f.field[i].condOp := 0; f.field[i].condVal := 0; f.field[i].nopt := 0
	END Add;

	PROCEDURE (VAR f: Form) Rule (i, kind, a, b, ref: INTEGER), NEW;
		VAR r: INTEGER;
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20); ASSERT(f.field[i].nr < maxRule, 22);
		r := f.field[i].nr; INC(f.field[i].nr);
		f.field[i].rule[r].kind := kind; f.field[i].rule[r].a := a; f.field[i].rule[r].b := b; f.field[i].rule[r].ref := ref
	END Rule;

	PROCEDURE (VAR f: Form) Required* (i: INTEGER), NEW;
		(** Не пусто (список — выбран вариант). *)
	BEGIN f.Rule(i, rRequired, 0, 0, -1)
	END Required;

	PROCEDURE (VAR f: Form) MinLen* (i, n: INTEGER), NEW;
		(** Непустое значение — не короче n знаков. *)
	BEGIN f.Rule(i, rMinLen, n, 0, -1)
	END MinLen;

	PROCEDURE (VAR f: Form) MaxLen* (i, n: INTEGER), NEW;
	BEGIN f.Rule(i, rMaxLen, n, 0, -1)
	END MaxLen;

	PROCEDURE (VAR f: Form) Range* (i, lo, hi: INTEGER), NEW;
		(** Целое поля — в lo .. hi. *)
	BEGIN f.Rule(i, rRange, lo, hi, -1)
	END Range;

	PROCEDURE (VAR f: Form) Email* (i: INTEGER), NEW;
	BEGIN f.Rule(i, rEmail, 0, 0, -1)
	END Email;

	PROCEDURE (VAR f: Form) Same* (i, ref: INTEGER), NEW;
		(** Значение поля i равно значению поля ref (повтор пароля). Зависимость: изменили ref — перепроверить i. *)
	BEGIN
		ASSERT((ref >= 0) & (ref < f.n) & (ref # i), 21);
		f.Rule(i, rSame, 0, 0, ref);
		INCL(f.field[i].dep, ref); INCL(f.field[ref].rdep, i)
	END Same;

	PROCEDURE (VAR f: Form) MustCheck* (i: INTEGER), NEW;
		(** Флажок должен быть отмечен (согласие). *)
	BEGIN f.Rule(i, rMustCheck, 0, 0, -1)
	END MustCheck;

	PROCEDURE (VAR f: Form) Option* (i: INTEGER; IN label: ARRAY OF SHORTCHAR), NEW;
		(** Вариант списка; номера — по порядку добавления с 0. *)
		VAR k: INTEGER;
	BEGIN
		ASSERT((i >= 0) & (i < f.n) & (f.field[i].kind = select), 20); ASSERT(f.field[i].nopt < maxOpt, 22);
		k := f.field[i].nopt; INC(f.field[i].nopt); Put(label, f.field[i].opt[k])
	END Option;

	PROCEDURE (VAR f: Form) ShowWhen* (i, ref, op, val: INTEGER), NEW;
		(** Поле i видно, когда число поля ref равно (op = eq) или не равно (ne) val. Число: целое, 0/1 флажка, номер
			варианта (-1 — не выбран), длина текста. Пред: ref < i (порядок — как порядок вычисления) — 21. *)
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20); ASSERT((ref >= 0) & (ref < i), 21); ASSERT((op = eq) OR (op = ne), 23);
		f.field[i].condRef := ref; f.field[i].condOp := op; f.field[i].condVal := val
	END ShowWhen;

	PROCEDURE (VAR f: Form) Group* (from, to, ref, op, val: INTEGER), NEW;
		(** Условная группа: поля from .. to видны при условии ShowWhen(…, ref, op, val). *)
		VAR i: INTEGER;
	BEGIN
		FOR i := from TO to DO f.ShowWhen(i, ref, op, val) END
	END Group;

	(* --- проверка ---------------------------------------------------------------------------------------- *)

	PROCEDURE (VAR s: State) Empty (IN f: Form; i: INTEGER): BOOLEAN, NEW;
	BEGIN
		CASE f.field[i].kind OF
		| select: RETURN s.num[i] < 0
		| check: RETURN FALSE
		ELSE RETURN s.txt[i, 0] = 0X
		END
	END Empty;

	PROCEDURE (VAR s: State) Eval (IN f: Form; i: INTEGER): INTEGER, NEW;
		(* ошибка поля i по текущим значениям: первое сработавшее правило, затем внешняя ошибка *)
		VAR r, len: INTEGER; empty: BOOLEAN;
	BEGIN
		IF ~(i IN s.vis) & ~(mutHiddenChecked IN mutations) THEN RETURN ok END;
		empty := s.Empty(f, i);
		IF (f.field[i].kind = int) & (i IN s.badNum) THEN RETURN errNotInt END;
		len := Chars(s.txt[i]);
		FOR r := 0 TO f.field[i].nr - 1 DO
			CASE f.field[i].rule[r].kind OF
			| rRequired: IF empty THEN RETURN errRequired END
			| rMinLen: IF ~empty & (len < f.field[i].rule[r].a) THEN RETURN errShort END
			| rMaxLen: IF ~empty & (len > f.field[i].rule[r].a) THEN RETURN errLong END
			| rRange:
				IF ~empty & ((s.num[i] < f.field[i].rule[r].a) OR (s.num[i] > f.field[i].rule[r].b)) THEN RETURN errRange END
			| rEmail: IF ~empty & ~IsEmail(s.txt[i]) THEN RETURN errEmail END
			| rSame: IF s.txt[i] # s.txt[f.field[i].rule[r].ref] THEN RETURN errSame END
			| rMustCheck: IF s.num[i] # 1 THEN RETURN errMust END
			ELSE
			END
		END;
		RETURN s.ext[i]
	END Eval;

	PROCEDURE (VAR s: State) CheckSet (IN f: Form; todo: SET), NEW;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO f.n - 1 DO
			IF i IN todo THEN
				s.err[i] := s.Eval(f, i);
				IF s.err[i] # ok THEN INCL(s.bad, i) ELSE EXCL(s.bad, i) END
			END
		END;
		s.valid := s.bad = {}
	END CheckSet;

	PROCEDURE (VAR s: State) Recalc (IN f: Form): SET, NEW;
		(* видимость по условиям в порядке номеров; результат — поля, у которых она изменилась *)
		VAR i, c, v: INTEGER; old: SET; hold: BOOLEAN;
	BEGIN
		old := s.vis; s.vis := {};
		FOR i := 0 TO f.n - 1 DO
			c := f.field[i].condRef;
			IF c < 0 THEN INCL(s.vis, i)
			ELSIF c IN s.vis THEN
				v := s.num[c];
				IF f.field[i].condOp = eq THEN hold := v = f.field[i].condVal ELSE hold := v # f.field[i].condVal END;
				IF hold THEN INCL(s.vis, i) END
			END
		END;
		RETURN old / s.vis
	END Recalc;

	(* --- состояние формы ---------------------------------------------------------------------------------- *)

	PROCEDURE (VAR s: State) Init* (IN f: Form), NEW;
		(** Пустые значения (список — не выбран), проверка всех полей. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO maxField - 1 DO
			s.txt[i, 0] := 0X; s.num[i] := 0; s.err[i] := ok; s.ext[i] := ok;
			IF (i < f.n) & (f.field[i].kind = select) THEN s.num[i] := -1 END
		END;
		s.vis := {}; s.touched := {}; s.bad := {}; s.badNum := {};
		s.submitted := FALSE; s.accepted := FALSE; s.submits := 0; s.rejects := 0; s.changes := 0;
		IF f.n > 0 THEN
			IF s.Recalc(f) = {} THEN END;
			s.CheckSet(f, {0 .. f.n - 1})
		ELSE s.valid := TRUE END
	END Init;

	PROCEDURE (VAR s: State) Str* (i: INTEGER; OUT v: ARRAY OF SHORTCHAR), NEW;
		(** Значение поля строкой (флажок и список — их число цифрами). *)
	BEGIN
		Put(s.txt[i], v)
	END Str;

	PROCEDURE (VAR s: State) Int* (i: INTEGER): INTEGER, NEW;
		(** Число поля: целое, 0/1 флажка, номер варианта (-1 — не выбран), длина текста. *)
	BEGIN
		RETURN s.num[i]
	END Int;

	PROCEDURE (VAR s: State) Checked* (i: INTEGER): BOOLEAN, NEW;
	BEGIN
		RETURN s.num[i] = 1
	END Checked;

	PROCEDURE (VAR s: State) Shown* (i: INTEGER): BOOLEAN, NEW;
		(** Ошибка поля видна пользователю: поле трогали или форму отправляли. *)
	BEGIN
		RETURN (s.err[i] # ok) & ((i IN s.touched) OR s.submitted)
	END Shown;

	PROCEDURE (VAR s: State) Set* (IN f: Form; i: INTEGER; IN val: ARRAY OF SHORTCHAR), NEW;
		(** Значение поля i из текста (так оно приходит в событии); пересчёт видимости и проверка поля, зависимых и
			полей, у которых видимость изменилась. Пред: i — поле формы — 20. *)
		VAR todo: SET; v: INTEGER;
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20);
		EXCL(s.badNum, i);
		CASE f.field[i].kind OF
		| check: IF val[0] = "1" THEN s.num[i] := 1 ELSE s.num[i] := 0 END; s.txt[i, 0] := 0X
		| select:
			IF ParseInt(val, v) & (v >= 0) & (v < f.field[i].nopt) THEN s.num[i] := v ELSE s.num[i] := -1 END;
			s.txt[i, 0] := 0X
		| int:
			Put(val, s.txt[i]);
			IF s.txt[i, 0] = 0X THEN s.num[i] := 0
			ELSIF ParseInt(s.txt[i], v) THEN s.num[i] := v
			ELSE s.num[i] := 0; INCL(s.badNum, i) END
		ELSE
			Put(val, s.txt[i]); s.num[i] := Chars(s.txt[i])
		END;
		s.ext[i] := ok; INCL(s.touched, i); INC(s.changes); s.accepted := FALSE;
		todo := {i} + s.Recalc(f);
		IF mutWrongDep IN mutations THEN todo := todo + f.field[i].dep
		ELSIF ~(mutNoDep IN mutations) THEN todo := todo + f.field[i].rdep END;
		IF ~(mutNoCheck IN mutations) THEN s.CheckSet(f, todo) END
	END Set;

	PROCEDURE (VAR s: State) SetError* (IN f: Form; i, code: INTEGER), NEW;
		(** Ошибка, которую знает только актор (внешняя: «имя занято»): снимается следующим вводом в поле. *)
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20);
		s.ext[i] := code; INCL(s.touched, i); s.accepted := FALSE;
		s.CheckSet(f, {i})
	END SetError;

	PROCEDURE (VAR s: State) Submit* (IN f: Form): BOOLEAN, NEW;
		(** Отправка: проверка всех полей, ошибки становятся видимы. TRUE — форма принята (нет ошибок). *)
	BEGIN
		s.submitted := TRUE;
		IF s.Recalc(f) = {} THEN END;
		s.CheckSet(f, {0 .. f.n - 1});
		s.accepted := s.valid OR (mutNoGate IN mutations);
		IF s.accepted THEN INC(s.submits) ELSE INC(s.rejects) END;
		RETURN s.accepted
	END Submit;

	PROCEDURE (VAR s: State) Handle* (IN f: Form; IN e: WebElm.Event): INTEGER, NEW;
		(** Событие WebElm: hNone — не этой формы; hEdit — ввод принят; hSubmit — отправка (смотри s.accepted). *)
		VAR k: INTEGER; v: ARRAY valLen OF SHORTCHAR;
	BEGIN
		k := e.code - f.base;
		IF (k < 0) OR (k > maxField) THEN RETURN hNone END;
		IF k = maxField THEN IF s.Submit(f) THEN END; RETURN hSubmit END;
		IF k >= f.n THEN RETURN hNone END;
		e.Str(v); s.Set(f, k, v);
		RETURN hEdit
	END Handle;

	(* --- вид ----------------------------------------------------------------------------------------------- *)

	PROCEDURE RuleArg (IN f: Form; i, kind: INTEGER): INTEGER;
		(* первый параметр первого правила вида kind поля i *)
		VAR r: INTEGER;
	BEGIN
		FOR r := 0 TO f.field[i].nr - 1 DO
			IF f.field[i].rule[r].kind = kind THEN RETURN f.field[i].rule[r].a END
		END;
		RETURN 0
	END RuleArg;

	PROCEDURE PutError (VAR h: WebReply.Html; IN f: Form; i, code: INTEGER);
	BEGIN
		CASE code OF
		| errRequired: h.Text("required")
		| errShort: h.Text("at least "); h.Int(RuleArg(f, i, rMinLen)); h.Text(" characters")
		| errLong: h.Text("too long")
		| errRange: h.Text("not in range")
		| errEmail: h.Text("not an email address")
		| errSame: h.Text("does not match")
		| errNotInt: h.Text("not a number")
		| errMust: h.Text("must be accepted")
		| errExternal: h.Text("already taken")
		ELSE h.Text("invalid")
		END
	END PutError;

	PROCEDURE (VAR s: State) DrawField (IN f: Form; i: INTEGER; VAR h: WebReply.Html), NEW;
		VAR id: ARRAY 40 OF SHORTCHAR; k, r, code: INTEGER;
	BEGIN
		id := "f-" + f.field[i].name;
		h.Open("p"); h.Attr("class", "field");
		IF f.field[i].kind # check THEN
			h.Open("label"); h.Attr("for", id); h.Text(f.field[i].label); h.Close; h.Raw(" ")
		END;
		code := f.base + i;
		CASE f.field[i].kind OF
		| check:
			h.Leaf("input"); h.Attr("id", id); h.Attr("type", "checkbox"); h.AttrInt("data-change", code);
			h.AttrInt("data-arg", 1 - s.num[i]);
			IF s.num[i] = 1 THEN h.Attr("checked", "") END;
			h.Raw(" "); h.Open("label"); h.Attr("for", id); h.Text(f.field[i].label); h.Close
		| select:
			h.Open("select"); h.Attr("id", id); h.AttrInt("data-change", code);
			h.Open("option"); h.AttrInt("value", -1); h.Text("-"); h.Close;
			FOR k := 0 TO f.field[i].nopt - 1 DO
				h.Open("option"); h.AttrInt("value", k);
				IF s.num[i] = k THEN h.Attr("selected", "") END;
				h.Text(f.field[i].opt[k]); h.Close
			END;
			h.Close
		ELSE
			h.Leaf("input"); h.Attr("id", id);
			IF f.field[i].kind = password THEN h.Attr("type", "password") ELSE h.Attr("type", "text") END;
			h.AttrInt("data-input", code); h.Attr("value", s.txt[i]); h.Attr("autocomplete", "off");
			IF s.Shown(i) THEN h.Attr("aria-invalid", "true") END
		END;
		IF s.Shown(i) THEN
			h.Raw(" "); h.Open("span"); h.Attr("class", "err"); h.Attr("id", "e-" + f.field[i].name);
			PutError(h, f, i, s.err[i]); h.Close
		END;
		h.Close
	END DrawField;

	PROCEDURE (VAR s: State) Render* (IN f: Form; VAR h: WebReply.Html), NEW;
		(** Форма разметкой в h: видимые поля, ошибки показанных полей, кнопка отправки и итог отправки. *)
		VAR i: INTEGER;
	BEGIN
		h.Open("form"); h.AttrInt("data-submit", f.base + maxField); h.Attr("data-arg", "");
		FOR i := 0 TO f.n - 1 DO IF i IN s.vis THEN s.DrawField(f, i, h) END END;
		h.Open("p"); h.Open("button"); h.Attr("type", "submit"); h.Text(f.submit); h.Close; h.Close;
		IF s.accepted THEN h.Open("p"); h.Attr("id", "form-ok"); h.Text("accepted"); h.Close
		ELSIF s.submitted & ~s.valid THEN h.Open("p"); h.Attr("id", "form-bad"); h.Text("fix the errors"); h.Close END;
		h.Close
	END Render;

	PROCEDURE (VAR s: State) WriteJson* (IN f: Form; VAR j: WebReply.Json), NEW;
		(** Значения видимых полей объектом JSON: строка, целое (пусто — null), булево, текст варианта списка. *)
		VAR i: INTEGER;
	BEGIN
		j.BeginObj;
		FOR i := 0 TO f.n - 1 DO
			IF i IN s.vis THEN
				j.Key(f.field[i].name);
				CASE f.field[i].kind OF
				| int: IF s.txt[i, 0] = 0X THEN j.Null ELSE j.Int(s.num[i]) END
				| check: j.Bool(s.num[i] = 1)
				| select: IF s.num[i] < 0 THEN j.Null ELSE j.Str(f.field[i].opt[s.num[i]]) END
				ELSE j.Str(s.txt[i])
				END
			END
		END;
		j.EndObj
	END WriteJson;

BEGIN
	mutations := {}
END WebForm.

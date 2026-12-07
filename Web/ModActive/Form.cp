MODULE WebForm;
(** Формы поверх WebElm (ADR 0101): описание формы — поля, виды, проверки, зависимости по индексам, условные группы —
	отдельно от вида; вид рисует форму разметкой WebReply.Html в буфер WebElm; ввод приходит событиями WebElm;
	ошибки — по полям; отправка — целиком. Слой 3 мини-фреймворка Web (после WebChain/WebReply и WebElm).

	Две части.
	- Form — описание, строится один раз при старте (методы Add, Required, MinLen, MaxLen, Range, Email, Same,
	  MustCheck, Option, ShowWhen, Group) и дальше только читается: одно на все сессии приложения. Поле — номер
	  (результат Add). Проверки — данные (вид правила и числа), не замыкания; зависимость «проверка поля i читает
	  поле j» (Same) записывается как обратная связь rdep у j: изменили j — перепроверили i. Условная группа —
	  условие видимости — до maxTerm членов «поле ref (меньший номер) равно/не равно значению», связанных И (AndWhen)
	  или ИЛИ (OrWhen); скрытое поле не рисуется, не проверяется и не попадает в JSON; вложенная группа — условие
	  внешней, добавленное через AndGroup к полям внутренней.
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

	IMPORT S := SYSTEM, Kernel, Meta, Utf, WebReply, WebElm;

	CONST
		maxField* = 128;		(** полей в форме (множества — Bits, по 32 поля в слове) *)
		words = maxField DIV 32;
		maxTerm* = 4;			(** членов условия видимости *)
		valLen* = 64;			(** байт значения поля вместе с 0X *)
		maxOpt* = 8;			(** вариантов списка *)
		maxRule* = 4;			(** правил на поле *)

		(** вид поля *)
		text* = 0; int* = 1; check* = 2; select* = 3; password* = 4; file* = 5;

		(** правила *)
		rRequired* = 1; rMinLen* = 2; rMaxLen* = 3; rRange* = 4; rEmail* = 5; rSame* = 6; rMustCheck* = 7; rLess* = 8; rMaxSize* = 9;

		(** коды ошибок поля; 0 — нет *)
		ok* = 0; errRequired* = 1; errShort* = 2; errLong* = 3; errRange* = 4; errEmail* = 5; errSame* = 6;
		errNotInt* = 7; errMust* = 8; errExternal* = 9; errLess* = 10; errTooBig* = 11;

		(** условия видимости *)
		eq* = 1; ne* = 2;

		(** хранение поля в записи, к которой форма привязана через Meta (FromRecord) *)
		stNone = 0; stInt = 1; stShort = 2; stBool = 3; stChar = 4; stByte = 5;

		(** результат Handle *)
		hNone* = 0; hEdit* = 1; hSubmit* = 2;

		(** порчи — только для тестов (mutations) *)
		mutNoCheck* = 0;		(** ввод не запускает проверку: ошибки устаревают *)
		mutNoDep* = 1;			(** зависимые поля не перепроверяются *)
		mutWrongDep* = 2;		(** перепроверяются поля, от которых зависит изменённое, а не зависящие от него *)
		mutNoGate* = 3;			(** отправка принимается без проверки ошибок *)
		mutHiddenChecked* = 4;	(** скрытые поля проверяются как видимые *)
		mutOrAsAnd* = 5;		(** условие ИЛИ считается как И *)
		mutHighFields* = 6;		(** поля с номером от 32 не проверяются (прежний предел формы) *)
		mutLoadTouched* = 7;	(** Load помечает поля тронутыми: ошибки пока не введённых значений видны сразу *)
		mutStoreHidden* = 8;	(** Store пишет и скрытые поля *)
		mutStoreAlways* = 9;	(** Store пишет запись и непринятой формы *)
		mutFileNoSize* = 10;	(** SetFile не запоминает размер: предел размера файла не действует *)
		mutNoPrefix* = 11;		(** приставка id разметки не применяется: у двух форм на странице одинаковые id *)
		mutNestOffset* = 12;	(** смещение поля вложенной записи берётся без смещения самой записи *)

		nameLen = 32;			(* байт имени поля вместе с 0X *)

	TYPE
		Bits = ARRAY words OF SET;	(* множество полей формы *)

		Rule = RECORD kind, a, b, ref: INTEGER END;

		Term = RECORD ref, op, val: INTEGER END;

		Field = RECORD
			name: ARRAY nameLen OF SHORTCHAR;
			label: ARRAY 48 OF SHORTCHAR;
			kind: INTEGER;
			nr: INTEGER;
			rule: ARRAY maxRule OF Rule;
			dep, rdep: Bits;			(* dep — поля, которые читают правила этого; rdep — поля, чьи правила читают это *)
			nc: INTEGER;				(* членов условия видимости; 0 — всегда видно *)
			condAny: BOOLEAN;			(* члены связаны ИЛИ; иначе И *)
			cond: ARRAY maxTerm OF Term;
			nopt: INTEGER;
			opt: ARRAY maxOpt OF ARRAY 32 OF SHORTCHAR;
			st, cap: INTEGER; off: S.ADDRESS		(* привязка к записи: вид хранения, смещение, длина массива знаков *)
		END;

		Form* = RECORD
			n-: INTEGER;
			base-: INTEGER;
			submit: ARRAY 24 OF SHORTCHAR;
			pfx: ARRAY 16 OF SHORTCHAR;		(* приставка id разметки: несколько форм на одной странице *)
			tag: S.ADDRESS;				(* тип записи, к которой форма привязана (0 — не привязана) *)
			field: ARRAY maxField OF Field
		END;

		Found = RECORD		(* поля записи, собранные FromRecord, до сортировки по смещению *)
			n: INTEGER;
			off: ARRAY maxField OF S.ADDRESS;
			cap, st: ARRAY maxField OF INTEGER;
			name: ARRAY maxField OF ARRAY nameLen OF SHORTCHAR
		END;

		State* = RECORD
			txt: ARRAY maxField OF ARRAY valLen OF SHORTCHAR;
			num: ARRAY maxField OF INTEGER;	(* целое / 0,1 / номер варианта (-1 — нет) / длина текста *)
			err-: ARRAY maxField OF INTEGER;	(** ошибка поля (коды err...) *)
			ext: ARRAY maxField OF INTEGER;	(* внешняя ошибка актора *)
			vis, touched, bad, badNum: Bits;	(* виден; трогали; с ошибкой; целое не разобрано *)
			submitted-: BOOLEAN;			(** форму отправляли *)
			valid-: BOOLEAN;				(** нет ошибок в видимых полях *)
			accepted-: BOOLEAN;			(** последняя отправка принята (и после неё нет правок) *)
			submits-, rejects-, changes-: INTEGER
		END;

	VAR
		mutations*: SET;	(** порчи для тестов *)

	(* --- вспомогательное ------------------------------------------------------------------------------ *)

	PROCEDURE BIn (IN b: Bits; i: INTEGER): BOOLEAN;
	BEGIN
		RETURN (i MOD 32) IN b[i DIV 32]
	END BIn;

	PROCEDURE BIncl (VAR b: Bits; i: INTEGER);
	BEGIN
		INCL(b[i DIV 32], i MOD 32)
	END BIncl;

	PROCEDURE BExcl (VAR b: Bits; i: INTEGER);
	BEGIN
		EXCL(b[i DIV 32], i MOD 32)
	END BExcl;

	PROCEDURE BClear (VAR b: Bits);
		VAR w: INTEGER;
	BEGIN
		FOR w := 0 TO words - 1 DO b[w] := {} END
	END BClear;

	PROCEDURE BEmpty (IN b: Bits): BOOLEAN;
		VAR w: INTEGER;
	BEGIN
		FOR w := 0 TO words - 1 DO IF b[w] # {} THEN RETURN FALSE END END;
		RETURN TRUE
	END BEmpty;

	PROCEDURE BAdd (VAR a: Bits; IN b: Bits);
		VAR w: INTEGER;
	BEGIN
		FOR w := 0 TO words - 1 DO a[w] := a[w] + b[w] END
	END BAdd;

	PROCEDURE BFirst (VAR b: Bits; n: INTEGER);
		(* поля 0 .. n - 1 *)
		VAR i: INTEGER;
	BEGIN
		BClear(b); FOR i := 0 TO n - 1 DO BIncl(b, i) END
	END BFirst;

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

	PROCEDURE PutName (IN src: ARRAY OF SHORTCHAR; VAR dst: ARRAY OF SHORTCHAR);
		(* имя файла без пути (после последнего «/» или «\»), с обрезкой по границе знака UTF-8 *)
		VAR a, k, n: INTEGER;
	BEGIN
		a := 0; k := 0;
		WHILE src[k] # 0X DO IF (src[k] = "/") OR (src[k] = "\") THEN a := k + 1 END; INC(k) END;
		n := 0;
		WHILE (src[a + n] # 0X) & (n < LEN(dst) - 1) DO dst[n] := src[a + n]; INC(n) END;
		IF src[a + n] # 0X THEN WHILE (n > 0) & (ORD(src[a + n]) DIV 64 = 2) DO DEC(n) END END;
		dst[n] := 0X
	END PutName;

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
		f.n := 0; f.base := base; Put(submitLabel, f.submit); f.pfx[0] := 0X; f.tag := 0
	END Init;

	PROCEDURE (VAR f: Form) Add* (IN name, label: ARRAY OF SHORTCHAR; kind: INTEGER; OUT i: INTEGER), NEW;
		(** Поле: name — id и ключ JSON, label — подпись. Пред: места нет — 20; вид — 21. *)
	BEGIN
		ASSERT(f.n < maxField, 20); ASSERT((kind >= text) & (kind <= file), 21);
		i := f.n; INC(f.n);
		Put(name, f.field[i].name); Put(label, f.field[i].label);
		f.field[i].kind := kind; f.field[i].nr := 0; BClear(f.field[i].dep); BClear(f.field[i].rdep);
		f.field[i].nc := 0; f.field[i].condAny := FALSE; f.field[i].nopt := 0;
		f.field[i].st := stNone; f.field[i].off := 0; f.field[i].cap := 0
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
		BIncl(f.field[i].dep, ref); BIncl(f.field[ref].rdep, i)
	END Same;

	PROCEDURE (VAR f: Form) Less* (i, ref: INTEGER), NEW;
		(** Число поля i меньше числа поля ref («с» раньше «по»); пустое поле не проверяется. Зависимость, как у Same:
			изменили ref — перепроверить i. *)
	BEGIN
		ASSERT((ref >= 0) & (ref < f.n) & (ref # i), 21);
		f.Rule(i, rLess, 0, 0, ref);
		BIncl(f.field[i].dep, ref); BIncl(f.field[ref].rdep, i)
	END Less;

	PROCEDURE (VAR f: Form) MustCheck* (i: INTEGER), NEW;
		(** Флажок должен быть отмечен (согласие). *)
	BEGIN f.Rule(i, rMustCheck, 0, 0, -1)
	END MustCheck;

	PROCEDURE (VAR f: Form) MaxSize* (i, bytes: INTEGER), NEW;
		(** Файл поля i (вид file) не больше bytes байт; размер сообщает приложение: State.SetFile. *)
	BEGIN f.Rule(i, rMaxSize, bytes, 0, -1)
	END MaxSize;

	PROCEDURE (VAR f: Form) Option* (i: INTEGER; IN label: ARRAY OF SHORTCHAR), NEW;
		(** Вариант списка; номера — по порядку добавления с 0. *)
		VAR k: INTEGER;
	BEGIN
		ASSERT((i >= 0) & (i < f.n) & (f.field[i].kind = select), 20); ASSERT(f.field[i].nopt < maxOpt, 22);
		k := f.field[i].nopt; INC(f.field[i].nopt); Put(label, f.field[i].opt[k])
	END Option;

	PROCEDURE (VAR f: Form) Term (i, ref, op, val: INTEGER), NEW;
		VAR k: INTEGER;
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20); ASSERT((ref >= 0) & (ref < i), 21); ASSERT((op = eq) OR (op = ne), 23);
		ASSERT(f.field[i].nc < maxTerm, 22);
		k := f.field[i].nc; INC(f.field[i].nc);
		f.field[i].cond[k].ref := ref; f.field[i].cond[k].op := op; f.field[i].cond[k].val := val
	END Term;

	PROCEDURE (VAR f: Form) ShowWhen* (i, ref, op, val: INTEGER), NEW;
		(** Поле i видно, когда число поля ref равно (op = eq) или не равно (ne) val; заменяет прежнее условие. Число:
			целое, 0/1 флажка, номер варианта (-1 — не выбран), длина текста. Пред: ref < i (порядок — как порядок
			вычисления) — 21. *)
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20);
		f.field[i].nc := 0; f.field[i].condAny := FALSE;
		f.Term(i, ref, op, val)
	END ShowWhen;

	PROCEDURE (VAR f: Form) AndWhen* (i, ref, op, val: INTEGER), NEW;
		(** И ещё одно условие: поле i видно, когда верны все члены. Пред: до maxTerm членов — 22; И и ИЛИ в одном
			условии не смешиваются — 24. *)
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20); ASSERT(~f.field[i].condAny, 24);
		f.Term(i, ref, op, val)
	END AndWhen;

	PROCEDURE (VAR f: Form) OrWhen* (i, ref, op, val: INTEGER), NEW;
		(** ИЛИ ещё одно условие: поле i видно, когда верен хотя бы один член. Пред: те же, что у AndWhen. *)
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20); ASSERT(f.field[i].condAny OR (f.field[i].nc < 2), 24);
		f.Term(i, ref, op, val);
		IF f.field[i].nc >= 2 THEN f.field[i].condAny := TRUE END
	END OrWhen;

	PROCEDURE (VAR f: Form) Group* (from, to, ref, op, val: INTEGER), NEW;
		(** Условная группа: поля from .. to видны при условии ShowWhen(…, ref, op, val). *)
		VAR i: INTEGER;
	BEGIN
		FOR i := from TO to DO f.ShowWhen(i, ref, op, val) END
	END Group;

	PROCEDURE (VAR f: Form) AndGroup* (from, to, ref, op, val: INTEGER), NEW;
		(** К условию каждого поля from .. to добавлено И «поле ref …»: так задаётся вложенная группа (внутренняя
			группа получает условие внешней). *)
		VAR i: INTEGER;
	BEGIN
		FOR i := from TO to DO f.AndWhen(i, ref, op, val) END
	END AndGroup;

	PROCEDURE (VAR f: Form) OrGroup* (from, to, ref, op, val: INTEGER), NEW;
		VAR i: INTEGER;
	BEGIN
		FOR i := from TO to DO f.OrWhen(i, ref, op, val) END
	END OrGroup;

	PROCEDURE (VAR f: Form) SetLabel* (i: INTEGER; IN label: ARRAY OF SHORTCHAR), NEW;
		(** Подпись поля (у поля из записи по умолчанию — его имя). *)
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20);
		Put(label, f.field[i].label)
	END SetLabel;

	PROCEDURE (VAR f: Form) AsKind* (i, kind: INTEGER), NEW;
		(** Другой вид поля: поле записи берётся по типу (целое — int, булево — check, текст — text); так оно становится
			паролем (text -> password), списком (целое int -> select, затем Option) или файлом. Пред: kind — вид поля; вид
			хранения и новый вид совместимы (текст — text, password, file; целое — int, select; булево — check) — 23. *)
		VAR old: INTEGER;
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20); ASSERT((kind >= text) & (kind <= file), 21);
		old := f.field[i].kind;
		ASSERT((old = kind) OR ((old = text) & ((kind = password) OR (kind = file))) OR ((old = int) & (kind = select))
			OR ((old = password) & (kind = text)), 23);
		f.field[i].kind := kind
	END AsKind;

	PROCEDURE (IN f: Form) Index* (IN name: ARRAY OF SHORTCHAR): INTEGER, NEW;
		(** Номер поля по имени; -1 — такого нет. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO f.n - 1 DO IF f.field[i].name = name THEN RETURN i END END;
		RETURN -1
	END Index;

	PROCEDURE (VAR f: Form) SetId* (IN prefix: ARRAY OF SHORTCHAR), NEW;
		(** Приставка id разметки: форма «prefix-f-имя», ошибка «prefix-e-имя», итог «prefix-form-ok». Нужна, когда на
			странице несколько форм (id в документе уникальны). Без приставки — «f-имя», «e-имя», «form-ok». *)
	BEGIN
		Put(prefix, f.pfx)
	END SetId;

	PROCEDURE (IN f: Form) Owns* (IN e: WebElm.Event): BOOLEAN, NEW;
		(** Код события — из диапазона кодов этой формы (base .. base + maxField). *)
	BEGIN
		RETURN (e.code >= f.base) & (e.code <= f.base + maxField)
	END Owns;

	PROCEDURE Disjoint* (IN a, b: Form): BOOLEAN;
		(** Диапазоны кодов событий двух форм не пересекаются: обе можно держать в одной сессии. *)
	BEGIN
		RETURN (a.base + maxField < b.base) OR (b.base + maxField < a.base)
	END Disjoint;

	(* --- привязка к записи через Meta ---------------------------------------------------------------------- *)

	PROCEDURE CharsToUtf8 (adr: S.ADDRESS; cap: INTEGER; OUT v: ARRAY OF SHORTCHAR);
		(* массив знаков записи (UTF-16, до 0X) — в UTF-8; длиннее valLen — обрезано *)
		VAR u: ARRAY valLen OF CHAR; k, res: INTEGER; c: CHAR;
	BEGIN
		k := 0;
		LOOP
			IF (k >= cap) OR (k >= LEN(u) - 1) THEN EXIT END;
			S.GET(adr + 2 * k, c);
			IF c = 0X THEN EXIT END;
			u[k] := c; INC(k)
		END;
		u[k] := 0X;
		Utf.StringToUtf8(u, v, res);
		IF res # 0 THEN v[0] := 0X END
	END CharsToUtf8;

	PROCEDURE Utf8ToChars (IN v: ARRAY OF SHORTCHAR; adr: S.ADDRESS; cap: INTEGER);
		(* UTF-8 — в массив знаков записи; не поместившееся обрезано, в конце 0X *)
		VAR u: ARRAY valLen OF CHAR; k, res: INTEGER; z: CHAR;
	BEGIN
		Utf.Utf8ToString(v, u, res);
		IF res # 0 THEN u[0] := 0X END;
		k := 0;
		WHILE (u[k] # 0X) & (k < cap - 1) DO S.PUT(adr + 2 * k, u[k]); INC(k) END;
		z := 0X; S.PUT(adr + 2 * k, z)	(* переменная: константа 0X — один байт *)
	END Utf8ToChars;

	PROCEDURE IntToText (v: INTEGER; OUT s: ARRAY OF SHORTCHAR);
		VAR t: ARRAY 12 OF SHORTCHAR; n, k: INTEGER; neg: BOOLEAN;
	BEGIN
		neg := v < 0; n := 0;
		IF neg THEN v := -v END;
		REPEAT t[n] := SHORT(CHR(48 + v MOD 10)); INC(n); v := v DIV 10 UNTIL v = 0;
		k := 0;
		IF neg THEN s[0] := "-"; k := 1 END;
		WHILE n > 0 DO DEC(n); s[k] := t[n]; INC(k) END;
		s[k] := 0X
	END IntToText;

	PROCEDURE AppendName (IN prefix: ARRAY OF SHORTCHAR; IN nm: Meta.Name; sep: SHORTCHAR; OUT s: ARRAY OF SHORTCHAR);
		(* prefix + nm (+ sep, если не 0X); не помещается — трап 27 (обрезанные имена совпали бы) *)
		VAR i, k: INTEGER;
	BEGIN
		i := 0; WHILE prefix[i] # 0X DO s[i] := prefix[i]; INC(i) END;
		k := 0;
		WHILE nm[k] # 0X DO ASSERT(i < LEN(s) - 1, 27); s[i] := SHORT(nm[k]); INC(i); INC(k) END;
		IF sep # 0X THEN ASSERT(i < LEN(s) - 1, 27); s[i] := sep; INC(i) END;
		s[i] := 0X
	END AppendName;

	PROCEDURE AppendIndex (IN prefix: ARRAY OF SHORTCHAR; x: INTEGER; OUT s: ARRAY OF SHORTCHAR);
		(* prefix + десятичное x + "." *)
		VAR t: ARRAY 12 OF SHORTCHAR; i, k: INTEGER;
	BEGIN
		IntToText(x, t);
		i := 0; WHILE prefix[i] # 0X DO s[i] := prefix[i]; INC(i) END;
		k := 0; WHILE t[k] # 0X DO ASSERT(i < LEN(s) - 2, 27); s[i] := t[k]; INC(i); INC(k) END;
		s[i] := "."; s[i + 1] := 0X
	END AppendIndex;

	PROCEDURE Collect (IN rec: Meta.Item; base: S.ADDRESS; IN prefix: ARRAY OF SHORTCHAR; VAR fd: Found);
		(* экспортированные поля записи rec (тип) со смещением base; вложенные записи и массивы записей — рекурсией,
			имена «внешнее.внутреннее» и «массив.номер.поле» *)
		VAR sc: Meta.Scanner; el, it: Meta.Item; nm: Meta.Name; sn, pn: ARRAY nameLen OF SHORTCHAR;
			st, cap, k, len, size: INTEGER; off: S.ADDRESS;
	BEGIN
		sc.ConnectTo(rec);
		LOOP
			sc.Scan;
			IF sc.eos THEN EXIT END;
			IF (sc.this.obj = Meta.fieldObj) & ((sc.this.vis = Meta.readOnly) OR (sc.this.vis = Meta.exported)) THEN
				st := stNone; cap := 0; it := sc.this;
				IF mutNestOffset IN mutations THEN off := it.adr ELSE off := base + it.adr END;
				sc.GetObjName(nm);
				CASE it.typ OF
				| Meta.intTyp: st := stInt
				| Meta.sIntTyp: st := stShort
				| Meta.byteTyp: st := stByte
				| Meta.boolTyp: st := stBool
				| Meta.recTyp:
					AppendName(prefix, nm, ".", pn);
					Collect(it, off, pn, fd)
				| Meta.arrTyp:
					it.GetBaseType(el);
					IF el.typ = Meta.charTyp THEN st := stChar; cap := it.Len()
					ELSIF el.typ = Meta.recTyp THEN
						len := it.Len(); size := el.Size();
						AppendName(prefix, nm, ".", sn);
						FOR k := 0 TO len - 1 DO
							AppendIndex(sn, k, pn);
							Collect(el, off + k * size, pn, fd)
						END
					END
				ELSE
				END;
				IF (st # stNone) & (cap # 1) THEN
					ASSERT(fd.n < maxField, 20);
					AppendName(prefix, nm, 0X, fd.name[fd.n]);
					fd.off[fd.n] := off; fd.st[fd.n] := st; fd.cap[fd.n] := cap; INC(fd.n)
				END
			END
		END
	END Collect;

	PROCEDURE (VAR f: Form) FromRecord* (IN sample: ANYREC): INTEGER, NEW;
		(** Поля формы — из полей записи, без ручного описания (ADR 0126, 0143): тип записи sample (экспортированный,
			именованный) читается через Meta один раз; по полю на каждое экспортированное поле вида INTEGER, SHORTINT, BYTE
			(int), BOOLEAN (check), ARRAY OF CHAR (text). Вложенная запись и массив записей разворачиваются: поле «home.city»,
			элемент «lines.1.qty» (имя — до 31 байта, иначе трап 27). Остальные (указатели, массивы другого вида, LONGINT,
			REAL, неэкспортированное) пропускаются. Порядок — по смещению в записи; имя и подпись — имя поля. Правила,
			пароль, список — обычными методами и AsKind. Дальше State.Load/Store переносят значения между записью и
			состоянием по смещениям, без Meta и без выделений. Возвращает число полей, добавленных из записи. Пред: тип
			записи именованный и экспортированный — 26; полей не больше, чем места в форме — 20. *)
		VAR t: Kernel.Type; mn, tn: Kernel.Name; mod, ti: Meta.Item; fd: Found;
			k, j, i, best, lastj, kind: INTEGER; last: S.ADDRESS;
	BEGIN
		t := Kernel.TypeOf(sample);
		Kernel.GetModName(t.mod, mn); Kernel.GetTypeName(t, tn);
		Meta.Lookup(mn, mod); ASSERT(mod.obj = Meta.modObj, 26);
		mod.Lookup(tn, ti); ASSERT((ti.obj = Meta.typObj) & (ti.typ = Meta.recTyp), 26);
		fd.n := 0;
		Collect(ti, 0, "", fd);
		(* по возрастанию смещения; равные смещения (порча mutNestOffset) — по порядку сбора *)
		last := -1; lastj := -1;
		FOR k := 0 TO fd.n - 1 DO
			best := -1;
			FOR j := 0 TO fd.n - 1 DO
				IF ((fd.off[j] > last) OR (fd.off[j] = last) & (j > lastj))
				& ((best < 0) OR (fd.off[j] < fd.off[best])) THEN best := j END
			END;
			last := fd.off[best]; lastj := best;
			CASE fd.st[best] OF
			| stInt, stShort, stByte: kind := int
			| stBool: kind := check
			ELSE kind := text
			END;
			f.Add(fd.name[best], fd.name[best], kind, i);
			f.field[i].st := fd.st[best]; f.field[i].off := fd.off[best]; f.field[i].cap := fd.cap[best]
		END;
		f.tag := S.VAL(S.ADDRESS, t);
		RETURN fd.n
	END FromRecord;

	PROCEDURE (IN f: Form) Bound* (): BOOLEAN, NEW;
		(** Форма привязана к записи (FromRecord). *)
	BEGIN
		RETURN f.tag # 0
	END Bound;

	(* --- чтение описания (для других видов: окно BlackBox) ----------------------------------------------- *)

	PROCEDURE (IN f: Form) Kind* (i: INTEGER): INTEGER, NEW;
		(** Вид поля (text, int, check, select, password). *)
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20);
		RETURN f.field[i].kind
	END Kind;

	PROCEDURE (IN f: Form) Name* (i: INTEGER; OUT s: ARRAY OF SHORTCHAR), NEW;
		(** id и ключ JSON поля. *)
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20);
		Put(f.field[i].name, s)
	END Name;

	PROCEDURE (IN f: Form) Label* (i: INTEGER; OUT s: ARRAY OF SHORTCHAR), NEW;
		(** Подпись поля. *)
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20);
		Put(f.field[i].label, s)
	END Label;

	PROCEDURE (IN f: Form) Options* (i: INTEGER): INTEGER, NEW;
		(** Вариантов списка. *)
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20);
		RETURN f.field[i].nopt
	END Options;

	PROCEDURE (IN f: Form) OptionLabel* (i, k: INTEGER; OUT s: ARRAY OF SHORTCHAR), NEW;
		(** Подпись варианта k списка i. *)
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20); ASSERT((k >= 0) & (k < f.field[i].nopt), 21);
		Put(f.field[i].opt[k], s)
	END OptionLabel;

	PROCEDURE (IN f: Form) SubmitLabel* (OUT s: ARRAY OF SHORTCHAR), NEW;
		(** Подпись кнопки отправки. *)
	BEGIN
		Put(f.submit, s)
	END SubmitLabel;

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
		IF ~BIn(s.vis, i) & ~(mutHiddenChecked IN mutations) THEN RETURN ok END;
		empty := s.Empty(f, i);
		IF (f.field[i].kind = int) & BIn(s.badNum, i) THEN RETURN errNotInt END;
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
			| rMaxSize: IF ~empty & (s.num[i] > f.field[i].rule[r].a) THEN RETURN errTooBig END
			| rLess:
				IF ~empty & ~s.Empty(f, f.field[i].rule[r].ref) & (s.num[i] >= s.num[f.field[i].rule[r].ref]) THEN
					RETURN errLess
				END
			ELSE
			END
		END;
		RETURN s.ext[i]
	END Eval;

	PROCEDURE (VAR s: State) CheckSet (IN f: Form; IN todo: Bits), NEW;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO f.n - 1 DO
			IF BIn(todo, i) & ((i < 32) OR ~(mutHighFields IN mutations)) THEN
				s.err[i] := s.Eval(f, i);
				IF s.err[i] # ok THEN BIncl(s.bad, i) ELSE BExcl(s.bad, i) END
			END
		END;
		s.valid := BEmpty(s.bad)
	END CheckSet;

	PROCEDURE (VAR s: State) Holds (IN f: Form; i: INTEGER): BOOLEAN, NEW;
		(* условие видимости поля i по уже вычисленным (меньшие номера) видимости и числам *)
		VAR k, c, v: INTEGER; hold, t, any: BOOLEAN;
	BEGIN
		IF f.field[i].nc = 0 THEN RETURN TRUE END;
		any := f.field[i].condAny & ~(mutOrAsAnd IN mutations);
		hold := ~any;
		FOR k := 0 TO f.field[i].nc - 1 DO
			c := f.field[i].cond[k].ref;
			IF ~BIn(s.vis, c) THEN t := FALSE
			ELSE
				v := s.num[c];
				IF f.field[i].cond[k].op = eq THEN t := v = f.field[i].cond[k].val ELSE t := v # f.field[i].cond[k].val END
			END;
			IF any THEN hold := hold OR t ELSE hold := hold & t END
		END;
		RETURN hold
	END Holds;

	PROCEDURE (VAR s: State) Recalc (IN f: Form; OUT changed: Bits), NEW;
		(* видимость по условиям в порядке номеров; changed — поля, у которых она изменилась *)
		VAR i, w: INTEGER; old: Bits;
	BEGIN
		old := s.vis; BClear(s.vis);
		FOR i := 0 TO f.n - 1 DO IF s.Holds(f, i) THEN BIncl(s.vis, i) END END;
		FOR w := 0 TO words - 1 DO changed[w] := old[w] / s.vis[w] END
	END Recalc;

	(* --- состояние формы ---------------------------------------------------------------------------------- *)

	PROCEDURE (VAR s: State) Init* (IN f: Form), NEW;
		(** Пустые значения (список — не выбран), проверка всех полей. *)
		VAR i: INTEGER; ch, all: Bits;
	BEGIN
		FOR i := 0 TO maxField - 1 DO
			s.txt[i, 0] := 0X; s.num[i] := 0; s.err[i] := ok; s.ext[i] := ok;
			IF (i < f.n) & (f.field[i].kind = select) THEN s.num[i] := -1 END
		END;
		BClear(s.vis); BClear(s.touched); BClear(s.bad); BClear(s.badNum);
		s.submitted := FALSE; s.accepted := FALSE; s.submits := 0; s.rejects := 0; s.changes := 0;
		IF f.n > 0 THEN
			s.Recalc(f, ch); BFirst(all, f.n);
			s.CheckSet(f, all)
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
		RETURN (s.err[i] # ok) & (BIn(s.touched, i) OR s.submitted)
	END Shown;

	PROCEDURE (VAR s: State) Visible* (i: INTEGER): BOOLEAN, NEW;
		(** Поле видно: условие его группы верно. *)
	BEGIN
		RETURN BIn(s.vis, i)
	END Visible;

	PROCEDURE (VAR s: State) Bad* (i: INTEGER): BOOLEAN, NEW;
		(** У поля есть ошибка (видна она пользователю или ещё нет). *)
	BEGIN
		RETURN BIn(s.bad, i)
	END Bad;

	PROCEDURE (VAR s: State) Set* (IN f: Form; i: INTEGER; IN val: ARRAY OF SHORTCHAR), NEW;
		(** Значение поля i из текста (так оно приходит в событии); пересчёт видимости и проверка поля, зависимых и
			полей, у которых видимость изменилась. Пред: i — поле формы — 20. *)
		VAR todo, ch: Bits; v: INTEGER;
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20);
		BExcl(s.badNum, i);
		CASE f.field[i].kind OF
		| check: IF val[0] = "1" THEN s.num[i] := 1 ELSE s.num[i] := 0 END; s.txt[i, 0] := 0X
		| select:
			IF ParseInt(val, v) & (v >= 0) & (v < f.field[i].nopt) THEN s.num[i] := v ELSE s.num[i] := -1 END;
			s.txt[i, 0] := 0X
		| int:
			Put(val, s.txt[i]);
			IF s.txt[i, 0] = 0X THEN s.num[i] := 0
			ELSIF ParseInt(s.txt[i], v) THEN s.num[i] := v
			ELSE s.num[i] := 0; BIncl(s.badNum, i) END
		| file: PutName(val, s.txt[i]); s.num[i] := 0	(* значение input type=file — «C:\fakepath\имя»; размер — SetFile *)
		ELSE
			Put(val, s.txt[i]); s.num[i] := Chars(s.txt[i])
		END;
		s.ext[i] := ok; BIncl(s.touched, i); INC(s.changes); s.accepted := FALSE;
		s.Recalc(f, todo); BIncl(todo, i);
		IF mutWrongDep IN mutations THEN BAdd(todo, f.field[i].dep)
		ELSIF ~(mutNoDep IN mutations) THEN BAdd(todo, f.field[i].rdep) END;
		IF ~(mutNoCheck IN mutations) THEN s.CheckSet(f, todo) END
	END Set;

	PROCEDURE (VAR s: State) SetError* (IN f: Form; i, code: INTEGER), NEW;
		(** Ошибка, которую знает только актор (внешняя: «имя занято»): снимается следующим вводом в поле. *)
		VAR one: Bits;
	BEGIN
		ASSERT((i >= 0) & (i < f.n), 20);
		s.ext[i] := code; BIncl(s.touched, i); s.accepted := FALSE;
		BClear(one); BIncl(one, i);
		s.CheckSet(f, one)
	END SetError;

	PROCEDURE (VAR s: State) SetFile* (IN f: Form; i: INTEGER; IN name: ARRAY OF SHORTCHAR; size: INTEGER), NEW;
		(** Файл поля i (вид file) получен: имя и размер в байтах (сообщает приложение по итогу WebUpload). Пустое имя —
			файл снят. Пред: i — поле вида file — 20. *)
		VAR todo, ch: Bits;
	BEGIN
		ASSERT((i >= 0) & (i < f.n) & (f.field[i].kind = file), 20);
		PutName(name, s.txt[i]);
		IF (s.txt[i, 0] = 0X) OR (mutFileNoSize IN mutations) THEN s.num[i] := 0 ELSE s.num[i] := size END;
		s.ext[i] := ok; BIncl(s.touched, i); INC(s.changes); s.accepted := FALSE;
		s.Recalc(f, todo); BIncl(todo, i); BAdd(todo, f.field[i].rdep);
		IF ~(mutNoCheck IN mutations) THEN s.CheckSet(f, todo) END
	END SetFile;

	PROCEDURE (VAR s: State) Load* (IN f: Form; IN rec: ANYREC), NEW;
		(** Значения полей, привязанных к записи (FromRecord), — из записи rec в состояние; ошибки проверены, но не
			показаны (поля не «тронуты»). Нулевые выделения. Пред: форма привязана; rec — запись того же типа — 25. *)
		VAR i, v: INTEGER; adr: S.ADDRESS; sh: SHORTINT; by: BYTE; b: BOOLEAN; t: ARRAY valLen OF SHORTCHAR;
			todo, ch: Bits;
	BEGIN
		ASSERT((f.tag # 0) & (S.VAL(S.ADDRESS, Kernel.TypeOf(rec)) = f.tag), 25);
		adr := S.ADR(rec);
		FOR i := 0 TO f.n - 1 DO
			IF f.field[i].st # stNone THEN
				BExcl(s.badNum, i);
				CASE f.field[i].st OF
				| stInt, stShort, stByte:
					IF f.field[i].st = stInt THEN S.GET(adr + f.field[i].off, v)
					ELSIF f.field[i].st = stShort THEN S.GET(adr + f.field[i].off, sh); v := sh
					ELSE S.GET(adr + f.field[i].off, by); v := by END;
					IntToText(v, t); Put(t, s.txt[i]); s.num[i] := v;
					IF f.field[i].kind = select THEN s.txt[i, 0] := 0X; IF (v < 0) OR (v >= f.field[i].nopt) THEN s.num[i] := -1 END END
				| stBool:
					S.GET(adr + f.field[i].off, b);
					IF b THEN s.num[i] := 1 ELSE s.num[i] := 0 END; s.txt[i, 0] := 0X
				| stChar:
					CharsToUtf8(adr + f.field[i].off, f.field[i].cap, t); Put(t, s.txt[i]); s.num[i] := Chars(s.txt[i])
				END;
				s.ext[i] := ok;
				IF mutLoadTouched IN mutations THEN BIncl(s.touched, i) ELSE BExcl(s.touched, i) END
			END
		END;
		s.submitted := FALSE; s.accepted := FALSE;
		s.Recalc(f, ch); BFirst(todo, f.n);
		s.CheckSet(f, todo)
	END Load;

	PROCEDURE (VAR s: State) Store* (IN f: Form; VAR rec: ANYREC): BOOLEAN, NEW;
		(** Значения видимых привязанных полей — из состояния в запись rec (скрытые поля записи не трогаются). Зовётся,
			когда форма принята (accepted): TRUE — форма принята, запись заполнена; FALSE — запись не тронута.
			Нулевые выделения. Пред: как у Load — 25. *)
		VAR i: INTEGER; adr: S.ADDRESS; sh: SHORTINT; by: BYTE; b: BOOLEAN;
	BEGIN
		ASSERT((f.tag # 0) & (S.VAL(S.ADDRESS, Kernel.TypeOf(rec)) = f.tag), 25);
		IF ~s.accepted & ~(mutStoreAlways IN mutations) THEN RETURN FALSE END;
		adr := S.ADR(rec);
		FOR i := 0 TO f.n - 1 DO
			IF (f.field[i].st # stNone) & (BIn(s.vis, i) OR (mutStoreHidden IN mutations)) THEN
				CASE f.field[i].st OF
				| stInt: S.PUT(adr + f.field[i].off, s.num[i])
				| stShort: sh := SHORT(MAX(MIN(s.num[i], MAX(SHORTINT)), MIN(SHORTINT))); S.PUT(adr + f.field[i].off, sh)
				| stByte: by := S.VAL(BYTE, MAX(MIN(s.num[i], 127), -128)); S.PUT(adr + f.field[i].off, by)
				| stBool: b := s.num[i] = 1; S.PUT(adr + f.field[i].off, b)
				| stChar: Utf8ToChars(s.txt[i], adr + f.field[i].off, f.field[i].cap)
				END
			END
		END;
		RETURN TRUE
	END Store;

	PROCEDURE (VAR s: State) Submit* (IN f: Form): BOOLEAN, NEW;
		(** Отправка: проверка всех полей, ошибки становятся видимы. TRUE — форма принята (нет ошибок). *)
		VAR ch, all: Bits;
	BEGIN
		s.submitted := TRUE;
		s.Recalc(f, ch); BFirst(all, f.n);
		s.CheckSet(f, all);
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

	PROCEDURE ErrorText* (IN f: Form; i, code: INTEGER; OUT s: ARRAY OF SHORTCHAR);
		(** Текст ошибки поля i с кодом code (английский, как в виде страницы). *)
		VAR n, k, m: INTEGER; d: ARRAY 12 OF SHORTCHAR;
	BEGIN
		CASE code OF
		| errRequired: s := "required"
		| errShort:
			n := RuleArg(f, i, rMinLen); k := 0; m := 1;
			WHILE (n DIV m >= 10) & (m < 100000000) DO m := m * 10 END;
			WHILE m > 0 DO d[k] := SHORT(CHR(48 + n DIV m MOD 10)); INC(k); m := m DIV 10 END;
			d[k] := 0X;
			s := "at least " + d + " characters"
		| errLong: s := "too long"
		| errRange: s := "not in range"
		| errEmail: s := "not an email address"
		| errSame: s := "does not match"
		| errLess: s := "must be less"
		| errTooBig: s := "file too big"
		| errNotInt: s := "not a number"
		| errMust: s := "must be accepted"
		| errExternal: s := "already taken"
		ELSE s := "invalid"
		END
	END ErrorText;

	PROCEDURE PutError (VAR h: WebReply.Html; IN f: Form; i, code: INTEGER);
		VAR t: ARRAY 48 OF SHORTCHAR;
	BEGIN
		ErrorText(f, i, code, t); h.Text(t)
	END PutError;

	PROCEDURE Id (IN f: Form; IN what: ARRAY OF SHORTCHAR; IN name: ARRAY OF SHORTCHAR; OUT id: ARRAY OF SHORTCHAR);
		(* id разметки: [приставка-] what [-name] *)
		VAR n: INTEGER;

		PROCEDURE Add (IN x: ARRAY OF SHORTCHAR);
			VAR j: INTEGER;
		BEGIN
			j := 0; WHILE (x[j] # 0X) & (n < LEN(id) - 1) DO id[n] := x[j]; INC(n); INC(j) END
		END Add;

	BEGIN
		n := 0;
		IF (f.pfx[0] # 0X) & ~(mutNoPrefix IN mutations) THEN Add(f.pfx); Add("-") END;
		Add(what);
		IF name[0] # 0X THEN Add("-"); Add(name) END;
		id[n] := 0X
	END Id;

	PROCEDURE (VAR s: State) DrawField (IN f: Form; i: INTEGER; VAR h: WebReply.Html), NEW;
		VAR id, eid, nid: ARRAY 64 OF SHORTCHAR; k, r, code: INTEGER;
	BEGIN
		Id(f, "f", f.field[i].name, id); Id(f, "e", f.field[i].name, eid);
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
		| file:
			h.Leaf("input"); h.Attr("id", id); h.Attr("type", "file"); h.Attr("name", f.field[i].name);
			IF s.txt[i, 0] # 0X THEN
				Id(f, "n", f.field[i].name, nid);
				h.Raw(" "); h.Open("span"); h.Attr("class", "file"); h.Attr("id", nid); h.Text(s.txt[i]); h.Close
			END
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
			h.Raw(" "); h.Open("span"); h.Attr("class", "err"); h.Attr("id", eid);
			PutError(h, f, i, s.err[i]); h.Close
		END;
		h.Close
	END DrawField;

	PROCEDURE (VAR s: State) Render* (IN f: Form; VAR h: WebReply.Html), NEW;
		(** Форма разметкой в h: видимые поля, ошибки показанных полей, кнопка отправки и итог отправки. *)
		VAR i: INTEGER; okId, badId, formId: ARRAY 40 OF SHORTCHAR;
	BEGIN
		Id(f, "form-ok", "", okId); Id(f, "form-bad", "", badId); Id(f, "form", "", formId);
		h.Open("form"); h.AttrInt("data-submit", f.base + maxField); h.Attr("data-arg", "");
		IF f.pfx[0] # 0X THEN h.Attr("id", formId) END;
		FOR i := 0 TO f.n - 1 DO IF BIn(s.vis, i) THEN s.DrawField(f, i, h) END END;
		h.Open("p"); h.Open("button"); h.Attr("type", "submit"); h.Text(f.submit); h.Close; h.Close;
		IF s.accepted THEN h.Open("p"); h.Attr("id", okId); h.Text("accepted"); h.Close
		ELSIF s.submitted & ~s.valid THEN h.Open("p"); h.Attr("id", badId); h.Text("fix the errors"); h.Close END;
		h.Close
	END Render;

	PROCEDURE (VAR s: State) WriteJson* (IN f: Form; VAR j: WebReply.Json), NEW;
		(** Значения видимых полей объектом JSON: строка, целое (пусто — null), булево, текст варианта списка. *)
		VAR i: INTEGER;
	BEGIN
		j.BeginObj;
		FOR i := 0 TO f.n - 1 DO
			IF BIn(s.vis, i) THEN
				j.Key(f.field[i].name);
				CASE f.field[i].kind OF
				| int: IF s.txt[i, 0] = 0X THEN j.Null ELSE j.Int(s.num[i]) END
				| check: j.Bool(s.num[i] = 1)
				| select: IF s.num[i] < 0 THEN j.Null ELSE j.Str(f.field[i].opt[s.num[i]]) END
				| file: IF s.txt[i, 0] = 0X THEN j.Null ELSE j.Str(s.txt[i]) END
				ELSE j.Str(s.txt[i])
				END
			END
		END;
		j.EndObj
	END WriteJson;

BEGIN
	mutations := {}
END WebForm.

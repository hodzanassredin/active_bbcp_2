MODULE WebReply;
(** Ответ веб-обработчика: запись-описатель Reply и потоковая запись тела в буфер (разметка и JSON).

	Reply — одна запись на запрос (живёт в Ctx цепочки WebChain, на стеке): статус, тип содержимого, до maxHdr
	заголовков и тело — буфер Body. Send — единственное место, где ответ пишется в соединение WebServer.Conn
	(ReplyAt копирует тело в буфер вывода соединения, поэтому буфер Body можно сразу использовать снова).
	Body живёт долго (его заводит таблица маршрутов один раз) и растёт только пока не прогрет: на установившемся
	режиме выделений кучи нет.

	Разметка — нижний слой без дерева: Html пишет события Open/Attr/Text/Close прямо в Body; имя открытого
	элемента хранится смещением в самом теле, закрывающий тег берёт его оттуда. Text и значения атрибутов
	экранируются (& < > " '). Шаблоны с дырами — следующий слой, его здесь нет.
	Json — такой же поток для JSON (запятые и экранирование ставит сам). Оба писателя — записи, без выделений.

	Тексты — SHORTCHAR (UTF-8 побайтно). Модуль не знает ни платформы, ни сокетов, кроме WebServer.Conn. *)

	IMPORT S := SYSTEM, WebServer;

	CONST
		maxHdr* = 4;			(** заголовков в ответе *)
		maxDepth* = 32;			(** вложенность разметки и JSON *)
		maxBody = 64 * 1024 * 1024;

		(** порчи — только для тестов (mutations) *)
		mutTextRaw* = 0;		(** Text не экранирует *)
		mutAttrRaw* = 1;		(** значение атрибута не экранируется *)
		mutCloseNoName* = 2;	(** Close пишет «</>» без имени *)
		mutJsonNoSep* = 3;		(** JSON без запятых *)
		mutJsonRaw* = 4;		(** строка JSON не экранируется *)
		mutNoLocation* = 5;		(** Redirect не ставит Location *)
		mutNoStatus* = 6;		(** Redirect оставляет статус 200 *)

		(** типы содержимого *)
		typeText* = "text/plain; charset=utf-8";
		typeHtml* = "text/html; charset=utf-8";
		typeJson* = "application/json";

	TYPE
		Bytes = POINTER TO ARRAY OF BYTE;

		(** Растущий буфер тела. *)
		Body* = POINTER TO RECORD
			b: Bytes;
			n-: INTEGER;
			over-: BOOLEAN		(** тело не поместилось в предел: ответ — 500 *)
		END;

		(** Разметка: Open, Attr, Text, Close. *)
		Html* = RECORD
			out: Body;
			pend, leaf: BOOLEAN;		(* «<тег» записан, «>» ещё нет; leaf — элемент без закрывающего тега *)
			depth-: INTEGER;
			tb, tl: ARRAY maxDepth OF INTEGER;	(* имя открытого элемента: смещение и длина в теле *)
			bad-: BOOLEAN				(* глубже maxDepth или Attr вне тега *)
		END;

		(** JSON: BeginObj/EndObj, BeginArr/EndArr, Key, значения. *)
		Json* = RECORD
			out: Body;
			depth-: INTEGER;
			need: ARRAY maxDepth OF BOOLEAN;	(* перед следующим элементом нужна запятая *)
			afterKey: BOOLEAN;
			bad-: BOOLEAN
		END;

		Reply* = RECORD
			status*: INTEGER;
			ctype*: ARRAY 48 OF SHORTCHAR;
			nh-: INTEGER;
			hn: ARRAY maxHdr OF ARRAY 24 OF SHORTCHAR;
			hv: ARRAY maxHdr OF ARRAY 160 OF SHORTCHAR;
			body*: Body;
			src: WebServer.Source;
			srcLen: LONGINT;
			sent-: BOOLEAN		(** ответ уже отдан соединению (Send или Detach) *)
		END;

	VAR
		mutations*: SET;	(** порчи для тестов *)

	(* --- Body --------------------------------------------------------------------------------- *)

	PROCEDURE NewBody* (cap: INTEGER): Body;
		VAR b: Body;
	BEGIN
		IF cap < 64 THEN cap := 64 END;
		NEW(b); NEW(b.b, cap);
		RETURN b
	END NewBody;

	PROCEDURE (b: Body) Reset*, NEW;
	BEGIN b.n := 0; b.over := FALSE
	END Reset;

	PROCEDURE (b: Body) Room (k: INTEGER): BOOLEAN, NEW;
		(* место ещё для k байт; FALSE — предел *)
		VAR cap, i: INTEGER; nb: Bytes;
	BEGIN
		IF b.over THEN RETURN FALSE END;
		IF b.n + k <= LEN(b.b^) THEN RETURN TRUE END;
		cap := LEN(b.b^);
		WHILE cap < b.n + k DO cap := cap * 2 END;
		IF cap > maxBody THEN b.over := TRUE; RETURN FALSE END;
		NEW(nb, cap);
		FOR i := 0 TO b.n - 1 DO nb[i] := b.b[i] END;
		b.b := nb;
		RETURN TRUE
	END Room;

	PROCEDURE (b: Body) PutByte* (x: INTEGER), NEW;
	BEGIN
		IF b.Room(1) THEN b.b[b.n] := S.VAL(BYTE, x MOD 256); INC(b.n) END
	END PutByte;

	PROCEDURE (b: Body) Put* (IN s: ARRAY OF SHORTCHAR), NEW;
		VAR i, n: INTEGER;
	BEGIN
		n := 0; WHILE s[n] # 0X DO INC(n) END;
		IF b.Room(n) THEN
			FOR i := 0 TO n - 1 DO b.b[b.n + i] := S.VAL(BYTE, ORD(s[i])) END;
			INC(b.n, n)
		END
	END Put;

	PROCEDURE (b: Body) PutBytes* (IN x: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		VAR i: INTEGER;
	BEGIN
		IF (len > 0) & b.Room(len) THEN
			FOR i := 0 TO len - 1 DO b.b[b.n + i] := x[beg + i] END;
			INC(b.n, len)
		END
	END PutBytes;

	PROCEDURE (b: Body) PutInt* (v: LONGINT), NEW;
		VAR t: ARRAY 24 OF BYTE; n, i: INTEGER;
	BEGIN
		IF v < 0 THEN
			b.PutByte(ORD("-"));
			IF v = MIN(LONGINT) THEN b.Put("9223372036854775808"); RETURN END;
			v := -v
		END;
		n := 0;
		REPEAT t[n] := S.VAL(BYTE, 48 + SHORT(v MOD 10)); v := v DIV 10; INC(n) UNTIL v = 0;
		IF b.Room(n) THEN
			FOR i := 0 TO n - 1 DO b.b[b.n + i] := t[n - 1 - i] END;
			INC(b.n, n)
		END
	END PutInt;

	PROCEDURE (b: Body) Byte* (i: INTEGER): INTEGER, NEW;
		(** Байт тела 0..255; -1 вне тела. *)
	BEGIN
		IF (i < 0) OR (i >= b.n) THEN RETURN -1 END;
		RETURN b.b[i] MOD 256
	END Byte;

	PROCEDURE (b: Body) CopyTo* (VAR x: ARRAY OF BYTE; at: INTEGER), NEW;
		(** Тело целиком в x[at, at + n). Пред: at + n <= LEN(x) — 20. *)
		VAR i: INTEGER;
	BEGIN
		ASSERT(at + b.n <= LEN(x), 20);
		FOR i := 0 TO b.n - 1 DO x[at + i] := b.b[i] END
	END CopyTo;

	PROCEDURE (b: Body) Is* (IN s: ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		(** Тело равно строке s. *)
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (s[i] # 0X) & (i < b.n) & (b.b[i] MOD 256 = ORD(s[i])) DO INC(i) END;
		RETURN (s[i] = 0X) & (i = b.n)
	END Is;

	PROCEDURE (b: Body) Find* (IN s: ARRAY OF SHORTCHAR): INTEGER, NEW;
		(** Смещение первого вхождения s в теле; -1 — нет. *)
		VAR i, j: INTEGER;
	BEGIN
		i := 0;
		WHILE i < b.n DO
			j := 0;
			WHILE (s[j] # 0X) & (i + j < b.n) & (b.b[i + j] MOD 256 = ORD(s[j])) DO INC(j) END;
			IF s[j] = 0X THEN RETURN i END;
			INC(i)
		END;
		RETURN -1
	END Find;

	(* экранирование: text — & < >; attr — ещё " и ' *)
	PROCEDURE (b: Body) PutEsc (x: INTEGER; attr: BOOLEAN), NEW;
	BEGIN
		IF x = 38 THEN b.Put("&amp;")
		ELSIF x = 60 THEN b.Put("&lt;")
		ELSIF x = 62 THEN b.Put("&gt;")
		ELSIF attr & (x = 34) THEN b.Put("&quot;")
		ELSIF attr & (x = 39) THEN b.Put("&#39;")
		ELSE b.PutByte(x) END
	END PutEsc;

	(* --- Html --------------------------------------------------------------------------------- *)

	PROCEDURE (VAR h: Html) Init* (out: Body), NEW;
	BEGIN
		h.out := out; h.pend := FALSE; h.leaf := FALSE; h.depth := 0; h.bad := FALSE
	END Init;

	PROCEDURE (VAR h: Html) Flush, NEW;
	BEGIN
		IF h.pend THEN h.out.PutByte(ORD(">")); h.pend := FALSE; h.leaf := FALSE END
	END Flush;

	PROCEDURE (VAR h: Html) Open* (IN tag: ARRAY OF SHORTCHAR), NEW;
		(** Начало элемента; атрибуты — Attr, до содержимого. *)
	BEGIN
		h.Flush;
		h.out.PutByte(ORD("<"));
		IF h.depth < maxDepth THEN
			h.tb[h.depth] := h.out.n; h.tl[h.depth] := LEN(tag$)
		ELSE h.bad := TRUE END;
		h.out.Put(tag);
		INC(h.depth);
		h.pend := TRUE
	END Open;

	PROCEDURE (VAR h: Html) Leaf* (IN tag: ARRAY OF SHORTCHAR), NEW;
		(** Элемент без содержимого и без закрывающего тега (br, img, input, meta). *)
	BEGIN
		h.Flush;
		h.out.PutByte(ORD("<")); h.out.Put(tag);
		h.pend := TRUE; h.leaf := TRUE
	END Leaf;

	PROCEDURE (VAR h: Html) Attr* (IN name, value: ARRAY OF SHORTCHAR), NEW;
		VAR i: INTEGER;
	BEGIN
		IF ~h.pend THEN h.bad := TRUE; RETURN END;
		h.out.PutByte(ORD(" ")); h.out.Put(name); h.out.Put('="');
		i := 0;
		WHILE value[i] # 0X DO
			IF mutAttrRaw IN mutations THEN h.out.PutByte(ORD(value[i])) ELSE h.out.PutEsc(ORD(value[i]), TRUE) END;
			INC(i)
		END;
		h.out.PutByte(ORD('"'))
	END Attr;

	PROCEDURE (VAR h: Html) AttrInt* (IN name: ARRAY OF SHORTCHAR; v: LONGINT), NEW;
	BEGIN
		IF ~h.pend THEN h.bad := TRUE; RETURN END;
		h.out.PutByte(ORD(" ")); h.out.Put(name); h.out.Put('="'); h.out.PutInt(v); h.out.PutByte(ORD('"'))
	END AttrInt;

	PROCEDURE (VAR h: Html) Text* (IN s: ARRAY OF SHORTCHAR), NEW;
		(** Текст с экранированием. *)
		VAR i: INTEGER;
	BEGIN
		h.Flush;
		i := 0;
		WHILE s[i] # 0X DO
			IF mutTextRaw IN mutations THEN h.out.PutByte(ORD(s[i])) ELSE h.out.PutEsc(ORD(s[i]), FALSE) END;
			INC(i)
		END
	END Text;

	PROCEDURE (VAR h: Html) TextBytes* (IN x: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(** Текст из байтов (например, параметр пути) с экранированием. *)
		VAR i: INTEGER;
	BEGIN
		h.Flush;
		FOR i := beg TO beg + len - 1 DO
			IF mutTextRaw IN mutations THEN h.out.PutByte(x[i] MOD 256) ELSE h.out.PutEsc(x[i] MOD 256, FALSE) END
		END
	END TextBytes;

	PROCEDURE (VAR h: Html) Int* (v: LONGINT), NEW;
	BEGIN
		h.Flush; h.out.PutInt(v)
	END Int;

	PROCEDURE (VAR h: Html) Raw* (IN s: ARRAY OF SHORTCHAR), NEW;
		(** Готовая разметка без экранирования (только доверенный текст). *)
	BEGIN
		h.Flush; h.out.Put(s)
	END Raw;

	PROCEDURE (VAR h: Html) Close* , NEW;
		(** Закрыть последний открытый элемент. *)
		VAR i, k: INTEGER;
	BEGIN
		h.Flush;
		IF h.depth = 0 THEN h.bad := TRUE; RETURN END;
		DEC(h.depth);
		h.out.Put("</");
		IF (h.depth < maxDepth) & ~(mutCloseNoName IN mutations) THEN
			k := h.tl[h.depth];
			FOR i := 0 TO k - 1 DO h.out.PutByte(h.out.b[h.tb[h.depth] + i] MOD 256) END
		END;
		h.out.PutByte(ORD(">"))
	END Close;

	PROCEDURE (VAR h: Html) CloseAll* , NEW;
	BEGIN
		WHILE h.depth > 0 DO h.Close END
	END CloseAll;

	(* --- Json --------------------------------------------------------------------------------- *)

	PROCEDURE (VAR j: Json) Init* (out: Body), NEW;
	BEGIN
		j.out := out; j.depth := 0; j.need[0] := FALSE; j.afterKey := FALSE; j.bad := FALSE
	END Init;

	PROCEDURE (VAR j: Json) Before (), NEW;
	BEGIN
		IF j.afterKey THEN j.afterKey := FALSE
		ELSE
			IF j.need[j.depth] & ~(mutJsonNoSep IN mutations) THEN j.out.PutByte(ORD(",")) END;
			j.need[j.depth] := TRUE
		END
	END Before;

	PROCEDURE (VAR j: Json) Quoted (IN s: ARRAY OF SHORTCHAR), NEW;
		VAR i, c: INTEGER;
	BEGIN
		j.out.PutByte(ORD('"'));
		i := 0;
		WHILE s[i] # 0X DO
			c := ORD(s[i]);
			IF mutJsonRaw IN mutations THEN j.out.PutByte(c)
			ELSIF c = ORD('"') THEN j.out.Put('\"')
			ELSIF c = ORD("\") THEN j.out.Put("\\")
			ELSIF c = 10 THEN j.out.Put("\n")
			ELSIF c = 13 THEN j.out.Put("\r")
			ELSIF c = 9 THEN j.out.Put("\t")
			ELSIF c < 32 THEN
				j.out.Put("\u00"); j.out.PutByte(48 + c DIV 16);
				IF c MOD 16 < 10 THEN j.out.PutByte(48 + c MOD 16) ELSE j.out.PutByte(87 + c MOD 16) END
			ELSE j.out.PutByte(c) END;
			INC(i)
		END;
		j.out.PutByte(ORD('"'))
	END Quoted;

	PROCEDURE (VAR j: Json) BeginObj* , NEW;
	BEGIN
		j.Before; j.out.PutByte(ORD("{"));
		IF j.depth + 1 < maxDepth THEN INC(j.depth); j.need[j.depth] := FALSE ELSE j.bad := TRUE END
	END BeginObj;

	PROCEDURE (VAR j: Json) EndObj* , NEW;
	BEGIN
		IF j.depth > 0 THEN DEC(j.depth) ELSE j.bad := TRUE END;
		j.out.PutByte(ORD("}"))
	END EndObj;

	PROCEDURE (VAR j: Json) BeginArr* , NEW;
	BEGIN
		j.Before; j.out.PutByte(ORD("["));
		IF j.depth + 1 < maxDepth THEN INC(j.depth); j.need[j.depth] := FALSE ELSE j.bad := TRUE END
	END BeginArr;

	PROCEDURE (VAR j: Json) EndArr* , NEW;
	BEGIN
		IF j.depth > 0 THEN DEC(j.depth) ELSE j.bad := TRUE END;
		j.out.PutByte(ORD("]"))
	END EndArr;

	PROCEDURE (VAR j: Json) Key* (IN name: ARRAY OF SHORTCHAR), NEW;
	BEGIN
		j.Before; j.Quoted(name); j.out.PutByte(ORD(":")); j.afterKey := TRUE
	END Key;

	PROCEDURE (VAR j: Json) Str* (IN s: ARRAY OF SHORTCHAR), NEW;
	BEGIN
		j.Before; j.Quoted(s)
	END Str;

	PROCEDURE (VAR j: Json) StrBytes* (IN x: ARRAY OF BYTE; beg, len: INTEGER), NEW;
		(** Строка из байтов (параметр пути); байты не 7-битные идут как есть. *)
		VAR i, c: INTEGER;
	BEGIN
		j.Before; j.out.PutByte(ORD('"'));
		FOR i := beg TO beg + len - 1 DO
			c := x[i] MOD 256;
			IF c = ORD('"') THEN j.out.Put('\"')
			ELSIF c = ORD("\") THEN j.out.Put("\\")
			ELSIF c < 32 THEN j.out.Put("\u00"); j.out.PutByte(48 + c DIV 16);
				IF c MOD 16 < 10 THEN j.out.PutByte(48 + c MOD 16) ELSE j.out.PutByte(87 + c MOD 16) END
			ELSE j.out.PutByte(c) END
		END;
		j.out.PutByte(ORD('"'))
	END StrBytes;

	PROCEDURE (VAR j: Json) Int* (v: LONGINT), NEW;
	BEGIN
		j.Before; j.out.PutInt(v)
	END Int;

	PROCEDURE (VAR j: Json) Num* (IN s: ARRAY OF SHORTCHAR), NEW;
		(** Число JSON готовым текстом (дробное, с показателем): текст пишется как есть — его проверяет вызывающий. *)
	BEGIN
		j.Before; j.out.Put(s)
	END Num;

	PROCEDURE (VAR j: Json) Bool* (v: BOOLEAN), NEW;
	BEGIN
		j.Before;
		IF v THEN j.out.Put("true") ELSE j.out.Put("false") END
	END Bool;

	PROCEDURE (VAR j: Json) Null* , NEW;
	BEGIN
		j.Before; j.out.Put("null")
	END Null;

	(* --- Reply -------------------------------------------------------------------------------- *)

	PROCEDURE (VAR r: Reply) Init* (body: Body), NEW;
		(** Чистый ответ 200 без заголовков; тело — body (сбрасывается). *)
	BEGIN
		r.status := 200; r.ctype := ""; r.nh := 0; r.body := body; r.src := NIL; r.srcLen := 0; r.sent := FALSE;
		body.Reset
	END Init;

	PROCEDURE (VAR r: Reply) Clear* , NEW;
		(** Выбросить всё, что набрано, и заголовки (пропуск звена, новый ответ). Text, StartHtml, Redirect и др. меняют
		только содержимое: заголовки, поставленные до них, остаются. *)
	BEGIN
		r.status := 200; r.ctype := ""; r.nh := 0; r.src := NIL; r.srcLen := 0;
		r.body.Reset
	END Clear;

	PROCEDURE (VAR r: Reply) Header* (IN name, value: ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		(** Дополнительный заголовок; FALSE — мест нет или не влезло (имя до 23, значение до 159 знаков). *)
	BEGIN
		IF (r.nh >= maxHdr) OR (LEN(name$) >= LEN(r.hn[0])) OR (LEN(value$) >= LEN(r.hv[0])) THEN RETURN FALSE END;
		r.hn[r.nh] := name$; r.hv[r.nh] := value$; INC(r.nh);
		RETURN TRUE
	END Header;

	PROCEDURE (VAR r: Reply) Content (status: INTEGER; IN ctype: ARRAY OF SHORTCHAR), NEW;
		(* новое содержимое; заголовки остаются *)
	BEGIN
		r.status := status; r.ctype := ctype$; r.src := NIL; r.srcLen := 0; r.body.Reset
	END Content;

	PROCEDURE (VAR r: Reply) Ok* , NEW;
	BEGIN
		r.Content(200, "")
	END Ok;

	PROCEDURE (VAR r: Reply) Status* (code: INTEGER; IN text: ARRAY OF SHORTCHAR), NEW;
		(** Код и короткий текст (Not Found и т.п.). *)
	BEGIN
		r.Content(code, typeText); r.body.Put(text)
	END Status;

	PROCEDURE (VAR r: Reply) NotFound* , NEW;
	BEGIN r.Status(404, "Not Found")
	END NotFound;

	PROCEDURE (VAR r: Reply) Text* (status: INTEGER; IN s: ARRAY OF SHORTCHAR), NEW;
	BEGIN
		r.Content(status, typeText); r.body.Put(s)
	END Text;

	PROCEDURE (VAR r: Reply) StartHtml* (status: INTEGER; VAR h: Html), NEW;
		(** Ответ-разметка: статус, тип, писатель в тело. *)
	BEGIN
		r.Content(status, typeHtml); h.Init(r.body)
	END StartHtml;

	PROCEDURE (VAR r: Reply) StartJson* (status: INTEGER; VAR j: Json), NEW;
	BEGIN
		r.Content(status, typeJson); j.Init(r.body)
	END StartJson;

	PROCEDURE (VAR r: Reply) Redirect* (status: INTEGER; IN url: ARRAY OF SHORTCHAR), NEW;
		(** Переадресация (301, 302, 303, 307, 308): Location и пустое тело. *)
		VAR ok: BOOLEAN;
	BEGIN
		IF mutNoStatus IN mutations THEN r.Content(200, typeText) ELSE r.Content(status, typeText) END;
		IF ~(mutNoLocation IN mutations) THEN
			ok := r.Header("Location", url);
			IF ~ok THEN r.Status(500, "Location too long") END
		END
	END Redirect;

	PROCEDURE (VAR r: Reply) Stream* (status: INTEGER; IN ctype: ARRAY OF SHORTCHAR; len: LONGINT;
			src: WebServer.Source), NEW;
		(** Тело из источника (файл, поток) известной длины. *)
	BEGIN
		r.Content(status, ctype); r.src := src; r.srcLen := len
	END Stream;

	PROCEDURE (VAR r: Reply) Detach* , NEW;
		(** Ответ даст обработчик сам позже (c.Defer): Send не пишет. *)
	BEGIN
		r.sent := TRUE
	END Detach;

	PROCEDURE (VAR r: Reply) Send* (c: WebServer.Conn), NEW;
		(** Единственная запись ответа в соединение. *)
		VAR i: INTEGER;
	BEGIN
		IF r.sent THEN RETURN END;
		r.sent := TRUE;
		IF r.body.over THEN
			r.status := 500; r.ctype := typeText; r.body.Reset; r.body.Put("Response too large"); r.src := NIL; r.nh := 0
		END;
		FOR i := 0 TO r.nh - 1 DO c.AddHeader(r.hn[i], r.hv[i]) END;
		IF r.src # NIL THEN c.ReplySource(r.status, r.ctype, r.srcLen, r.src)
		ELSE c.ReplyAt(r.status, r.ctype, r.body.b^, 0, r.body.n) END
	END Send;

BEGIN
	mutations := {}
END WebReply.

MODULE WebChain;
(** Мини-фреймворк Web, слой 1: маршруты, цепочка звеньев, параметры пути, обратная печать
	(docs/adr/0092-web-chain-reply.md; материал — docs/research/fsharp-web-primitives-2026-12-03.md).

	Звено — запись с методом Run (как Seq.Pred в ActorSeq), замыканий нет. Исход звена: next (идём к следующему),
	done (ответ дан, стоп), skip (не моё: пробуем следующий подходящий маршрут той же группы). «Следующее звено» —
	индекс в массиве звеньев маршрута; цепочку собирают при старте (Chain.Add, Table.Add), на запрос идёт только обход индексов.

	Маршруты — таблица, построенная при старте: дерево сегментов пути (литерал, {имя:i} — целое, {имя} — строка).
	Запрос идёт по дереву: на каждом уровне просматриваются дети узла (литералы раньше параметров), а не все маршруты;
	если литерал зашёл в тупик, берётся параметр (откат на глубину пути, не больше maxSegs). Метод выбирает маршрут в листе.
	HEAD идёт в GET, если для него нет своего маршрута. Путь есть, а метода нет — 405 с Allow.

	Группа — общий префикс и общая цепочка (именованный пайплайн): звенья группы идут раньше звеньев маршрута.
	Группа 0 (root) — без префикса и без звеньев. skip разрешён только внутри группы: следующий маршрут ищется среди
	маршрутов той же группы, не нашёлся — 404.

	Развилка по условию — звено Branch (Cond.Test выбирает одну из двух цепочек внутри маршрута).
	After звена вызывается после того, как цепочка кончилась, в обратном порядке (журнал, замер времени);
	After звеньев внутри Branch не вызывается.

	Обратная печать: маршрут можно назвать при добавлении; Print строит путь из маршрута и Args
	(параметры по порядку в шаблоне; строки кодируются как %XX).

	Выделений кучи на запрос нет: Ctx, Reply и Probe — на стеке, тело ответа — буфер таблицы (WebReply.Body).
	Один процесс, одна нить: таблицу строят до Listen и читает главная нить. *)

	IMPORT Kernel, WebHttp, WebServer, WebReply;

	CONST
		(** исход звена *)
		next* = 0; done* = 1; skip* = 2;

		(** res *)
		ok* = 0;
		tooMany* = 1;		(** звеньев, маршрутов, групп, узлов или сегментов больше предела *)
		badPattern* = 2;	(** шаблон пути не разобрался *)
		duplicate* = 3;		(** такой путь с таким методом уже есть *)
		badGroup* = 4;
		badArg* = 5;		(** аргумент не подходит: метод, имя, параметр печати *)
		noRoute* = 6;

		maxSteps* = 16;		(** звеньев в Chain *)
		maxRoutes* = 64;
		maxGroups* = 16;
		maxParams* = 8;		(** параметров в шаблоне *)
		maxSegs = 12;		(* сегментов в шаблоне *)
		maxRouteSteps = 32;
		maxNodes = 256;
		poolSize = 4096;
		maxName = 24;
		maxPrefix = 96;
		maxFull = 192;

		root* = 0;			(** группа без префикса и звеньев *)
		anyMethod* = {1..7};	(** все методы WebHttp (mGet..mPatch) *)

		kLit = 0; kInt = 1; kStr = 2;

		(** порчи — только для тестов (mutations) *)
		mutSkipAnyGroup* = 0;	(** skip ищет следующий маршрут в любой группе *)
		mutIntLoose* = 1;		(** {x:i} принимает не цифры *)
		mutLitPrefix* = 2;		(** литерал совпадает по префиксу *)
		mutAfterForward* = 3;	(** After идут в прямом порядке *)
		mutNoEncode* = 4;		(** Print не кодирует строки *)
		mutAnyMethod* = 5;		(** метод не проверяется *)
		mutNoGroupPipe* = 6;	(** звенья группы не добавляются в маршрут *)
		mutSkipIsDone* = 7;		(** skip считается done *)
		mutHeadNoGet* = 8;		(** HEAD не идёт в GET *)

	TYPE
		Step* = POINTER TO ABSTRACT RECORD END;

		Cond* = POINTER TO ABSTRACT RECORD END;

		Chain* = RECORD
			n-: INTEGER;
			s: ARRAY maxSteps OF Step
		END;

		(** Параметры пути: смещения и длины в буфере входа соединения (c.conn.w.in), не копии. *)
		Params* = RECORD
			n*: INTEGER;
			beg*, len*: ARRAY maxParams OF INTEGER
		END;

		Args* = RECORD
			n-: INTEGER;
			kind: ARRAY maxParams OF INTEGER;
			v: ARRAY maxParams OF LONGINT;
			s: ARRAY maxParams OF ARRAY 64 OF SHORTCHAR
		END;

		Node = RECORD
			kind, lb, ll: INTEGER;		(* вид; литерал — смещение и длина в pool *)
			child, next: INTEGER;
			rt: ARRAY 8 OF INTEGER		(* маршрут по методу *)
		END;

		Seg = RECORD kind, lb, ll: INTEGER END;

		RouteRec = RECORD
			used: BOOLEAN;
			grp: INTEGER;
			methods: SET;
			nSteps: INTEGER;
			steps: ARRAY maxRouteSteps OF Step;
			nseg: INTEGER;
			seg: ARRAY maxSegs OF Seg;
			nparam: INTEGER;
			name: ARRAY maxName OF SHORTCHAR
		END;

		Group = RECORD
			used: BOOLEAN;
			prefix: ARRAY maxPrefix OF SHORTCHAR;
			pipe: Chain
		END;

		Table* = POINTER TO RECORD
			nodes: ARRAY maxNodes OF Node;
			nNodes: INTEGER;
			pool: ARRAY poolSize OF SHORTCHAR;
			poolN: INTEGER;
			routes: ARRAY maxRoutes OF RouteRec;
			nRoutes-: INTEGER;
			groups: ARRAY maxGroups OF Group;
			nGroups: INTEGER;
			notFound: Step;
			body: WebReply.Body;
			served-, skipped-, missed-: INTEGER	(** обслужено, пропусков (skip), 404/405 *)
		END;

		Ctx* = RECORD
			conn-: WebServer.Conn;
			tab-: Table;
			route-: INTEGER;		(** индекс выбранного маршрута; -1 в notFound *)
			par*: Params;
			rep*: WebReply.Reply;
			ses*: ANYPTR				(** состояние звеньев (по выбору прикладного кода) *)
		END;

		Handler* = POINTER TO RECORD (WebServer.Handler)
			tab: Table
		END;

		Branch* = POINTER TO RECORD (Step)
			cond: Cond;
			yes, no: Chain
		END;

		Probe = RECORD
			method, grp: INTEGER;
			tried: ARRAY 2 OF SET;
			allow: SET;
			par: Params
		END;

	VAR
		mutations*: SET;	(** порчи для тестов *)

	(* --- звенья ---------------------------------------------------------------------------------- *)

	PROCEDURE (s: Step) Run* (VAR c: Ctx): INTEGER, NEW, ABSTRACT;
	(** Исход: next, done (ответ в c.rep или Detach), skip. *)

	PROCEDURE (s: Step) After* (VAR c: Ctx), NEW, EMPTY;
	(** Цепочка кончилась (звено уже вызывалось); обратный порядок. Ответ ещё не отправлен: можно дописать заголовок. *)

	PROCEDURE (k: Cond) Test* (IN c: Ctx): BOOLEAN, NEW, ABSTRACT;

	PROCEDURE (VAR ch: Chain) Init*, NEW;
		VAR i: INTEGER;
	BEGIN
		ch.n := 0;
		FOR i := 0 TO maxSteps - 1 DO ch.s[i] := NIL END
	END Init;

	PROCEDURE (VAR ch: Chain) Add* (s: Step; OUT res: INTEGER), NEW;
		(** Сборка цепочки (аналог >=>). *)
	BEGIN
		IF (s = NIL) OR (ch.n >= maxSteps) THEN res := tooMany; RETURN END;
		ch.s[ch.n] := s; INC(ch.n); res := ok
	END Add;

	PROCEDURE RunChain (IN ch: Chain; VAR c: Ctx): INTEGER;
		VAR i, out: INTEGER;
	BEGIN
		i := 0; out := next;
		WHILE (i < ch.n) & (out = next) DO out := ch.s[i].Run(c); INC(i) END;
		RETURN out
	END RunChain;

	PROCEDURE NewBranch* (cond: Cond; IN yes, no: Chain): Branch;
		(** Развилка: если cond.Test — идёт цепочка yes, иначе no (пустая — просто дальше). *)
		VAR b: Branch;
	BEGIN
		NEW(b); b.cond := cond; b.yes := yes; b.no := no;
		RETURN b
	END NewBranch;

	PROCEDURE (b: Branch) Run* (VAR c: Ctx): INTEGER;
	BEGIN
		IF b.cond.Test(c) THEN RETURN RunChain(b.yes, c) ELSE RETURN RunChain(b.no, c) END
	END Run;

	(* --- Args ------------------------------------------------------------------------------------ *)

	PROCEDURE (VAR a: Args) Reset*, NEW;
	BEGIN a.n := 0
	END Reset;

	PROCEDURE (VAR a: Args) Int* (v: LONGINT), NEW;
	BEGIN
		IF a.n < maxParams THEN a.kind[a.n] := kInt; a.v[a.n] := v; INC(a.n) END
	END Int;

	PROCEDURE (VAR a: Args) Str* (IN s: ARRAY OF SHORTCHAR), NEW;
	BEGIN
		IF (a.n < maxParams) & (LEN(s$) < LEN(a.s[0])) THEN a.kind[a.n] := kStr; a.s[a.n] := s$; INC(a.n) END
	END Str;

	(* --- построение таблицы ------------------------------------------------------------------------ *)

	PROCEDURE NewNode (t: Table; kind: INTEGER): INTEGER;
		VAR i, n: INTEGER;
	BEGIN
		IF t.nNodes >= maxNodes THEN RETURN -1 END;
		n := t.nNodes; INC(t.nNodes);
		t.nodes[n].kind := kind; t.nodes[n].lb := 0; t.nodes[n].ll := 0;
		t.nodes[n].child := -1; t.nodes[n].next := -1;
		FOR i := 0 TO 7 DO t.nodes[n].rt[i] := -1 END;
		RETURN n
	END NewNode;

	PROCEDURE NewTable* (): Table;
		VAR t: Table; i, n: INTEGER;
	BEGIN
		NEW(t);
		t.nNodes := 0; t.poolN := 0; t.nRoutes := 0; t.nGroups := 1; t.notFound := NIL;
		n := NewNode(t, kLit);
		FOR i := 0 TO maxRoutes - 1 DO t.routes[i].used := FALSE END;
		FOR i := 0 TO maxGroups - 1 DO t.groups[i].used := FALSE END;
		t.groups[root].used := TRUE; t.groups[root].prefix := ""; t.groups[root].pipe.Init;
		t.body := WebReply.NewBody(4096);
		t.served := 0; t.skipped := 0; t.missed := 0;
		RETURN t
	END NewTable;

	PROCEDURE (t: Table) SetNotFound* (s: Step), NEW;
		(** Звено вместо стандартного 404 (страница «не найдено»); ответ даёт само, исход игнорируется. *)
	BEGIN t.notFound := s
	END SetNotFound;

	PROCEDURE (t: Table) Group* (IN prefix: ARRAY OF SHORTCHAR; IN pipe: Chain; OUT g, res: INTEGER), NEW;
		(** Группа: общий префикс пути и общая цепочка (именованный пайплайн). *)
		VAR n: INTEGER;
	BEGIN
		g := -1;
		n := LEN(prefix$);
		IF (n >= maxPrefix) OR ((n > 0) & ((prefix[0] # "/") OR (prefix[n - 1] = "/"))) THEN res := badGroup; RETURN END;
		IF t.nGroups >= maxGroups THEN res := tooMany; RETURN END;
		g := t.nGroups; INC(t.nGroups);
		t.groups[g].used := TRUE; t.groups[g].prefix := prefix$; t.groups[g].pipe := pipe;
		res := ok
	END Group;

	PROCEDURE SameLit (t: Table; n: INTEGER; IN pat: ARRAY OF SHORTCHAR; beg, len: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF t.nodes[n].ll # len THEN RETURN FALSE END;
		FOR i := 0 TO len - 1 DO
			IF t.pool[t.nodes[n].lb + i] # pat[beg + i] THEN RETURN FALSE END
		END;
		RETURN TRUE
	END SameLit;

	PROCEDURE (t: Table) Child (n, kind: INTEGER; IN pat: ARRAY OF SHORTCHAR; beg, len: INTEGER): INTEGER, NEW;
		(* ребёнок узла n такого вида (и литерала); нет — создаётся: литералы, затем целые, затем строки *)
		VAR c, prev, m, i: INTEGER;
	BEGIN
		c := t.nodes[n].child; prev := -1;
		WHILE (c >= 0) & (t.nodes[c].kind <= kind) DO
			IF (t.nodes[c].kind = kind) & ((kind # kLit) OR SameLit(t, c, pat, beg, len)) THEN RETURN c END;
			prev := c; c := t.nodes[c].next
		END;
		IF (kind = kLit) & (t.poolN + len > poolSize) THEN RETURN -1 END;
		m := NewNode(t, kind);
		IF m < 0 THEN RETURN -1 END;
		IF kind = kLit THEN
			t.nodes[m].lb := t.poolN; t.nodes[m].ll := len;
			FOR i := 0 TO len - 1 DO t.pool[t.poolN + i] := pat[beg + i] END;
			INC(t.poolN, len)
		END;
		t.nodes[m].next := c;
		IF prev < 0 THEN t.nodes[n].child := m ELSE t.nodes[prev].next := m END;
		RETURN m
	END Child;

	PROCEDURE (t: Table) Insert (r: INTEGER; IN pat: ARRAY OF SHORTCHAR; methods: SET; OUT res: INTEGER), NEW;
		(* разобрать шаблон, вставить в дерево, поставить маршрут r в лист *)
		VAR i, n, node, k, e, m, np, ns: INTEGER; kind: INTEGER; sk, sb, sl: ARRAY maxSegs OF INTEGER;
	BEGIN
		n := LEN(pat$);
		IF (n = 0) OR (pat[0] # "/") THEN res := badPattern; RETURN END;
		ns := 0; np := 0; i := 0;
		WHILE i < n DO
			(* pat[i] = "/" *)
			INC(i); e := i;
			WHILE (e < n) & (pat[e] # "/") DO INC(e) END;
			IF e = i THEN
				IF (i = n) & (ns = 0) THEN i := n ELSE res := badPattern; RETURN END
			ELSE
				IF ns >= maxSegs THEN res := tooMany; RETURN END;
				IF pat[i] = "{" THEN
					IF (pat[e - 1] # "}") OR (e - i < 3) THEN res := badPattern; RETURN END;
					kind := kStr; k := i + 1;
					WHILE (k < e - 1) & (pat[k] # ":") DO INC(k) END;
					IF k = i + 1 THEN res := badPattern; RETURN END;
					IF k < e - 1 THEN
						IF (e - 1 - k # 2) OR ((pat[k + 1] # "i") & (pat[k + 1] # "s")) THEN res := badPattern; RETURN END;
						IF pat[k + 1] = "i" THEN kind := kInt END
					END;
					IF np >= maxParams THEN res := tooMany; RETURN END;
					INC(np);
					sk[ns] := kind; sb[ns] := i; sl[ns] := e - i
				ELSE
					k := i;
					WHILE (k < e) & (pat[k] # "{") & (pat[k] # "}") DO INC(k) END;
					IF k < e THEN res := badPattern; RETURN END;
					sk[ns] := kLit; sb[ns] := i; sl[ns] := e - i
				END;
				INC(ns);
				i := e
			END
		END;
		node := 0;
		FOR k := 0 TO ns - 1 DO
			node := t.Child(node, sk[k], pat, sb[k], sl[k]);
			IF node < 0 THEN res := tooMany; RETURN END
		END;
		FOR m := 1 TO 7 DO
			IF (m IN methods) & (t.nodes[node].rt[m] >= 0) THEN res := duplicate; RETURN END
		END;
		FOR m := 1 TO 7 DO IF m IN methods THEN t.nodes[node].rt[m] := r END END;
		(* сегменты для печати: литерал — в pool через узел не хранится, копируем смещения из дерева заново *)
		t.routes[r].nseg := ns; t.routes[r].nparam := np;
		FOR k := 0 TO ns - 1 DO
			t.routes[r].seg[k].kind := sk[k];
			t.routes[r].seg[k].lb := sb[k]; t.routes[r].seg[k].ll := sl[k]
		END;
		res := ok
	END Insert;

	PROCEDURE Concat (IN a, b: ARRAY OF SHORTCHAR; OUT s: ARRAY OF SHORTCHAR): BOOLEAN;
		(* префикс группы и шаблон маршрута; шаблон «/» — сам префикс *)
		VAR n: INTEGER;
	BEGIN
		IF (b # "/") OR (a = "") THEN s := a$ + b$ ELSE s := a$ END;
		n := LEN(s$);
		RETURN (n < LEN(s) - 1) & ((LEN(a$) + LEN(b$)) < maxFull)
	END Concat;

	PROCEDURE (t: Table) Add* (g: INTEGER; methods: SET; IN pattern, name: ARRAY OF SHORTCHAR;
			IN pipe: Chain; h: Step; OUT route, res: INTEGER), NEW;
		(** Маршрут: группа g (root — без), методы, шаблон «/users/{id:i}/{tab}», имя для Print (можно ""),
			собственная цепочка и обработчик h (последнее звено). Звенья группы идут раньше. *)
		VAR full: ARRAY maxFull OF SHORTCHAR; r, i, k: INTEGER;
	BEGIN
		route := -1;
		IF (g < 0) OR (g >= t.nGroups) OR ~t.groups[g].used THEN res := badGroup; RETURN END;
		IF (h = NIL) OR (methods * anyMethod = {}) OR (LEN(name$) >= maxName) THEN res := badArg; RETURN END;
		IF t.nRoutes >= maxRoutes THEN res := tooMany; RETURN END;
		IF ~Concat(t.groups[g].prefix, pattern, full) THEN res := badPattern; RETURN END;
		IF t.poolN + 2 * LEN(full$) > poolSize THEN res := tooMany; RETURN END;
		k := t.groups[g].pipe.n; IF mutNoGroupPipe IN mutations THEN k := 0 END;
		IF k + pipe.n + 1 > maxRouteSteps THEN res := tooMany; RETURN END;
		r := t.nRoutes;
		t.Insert(r, full, methods * anyMethod, res);
		IF res # ok THEN RETURN END;
		INC(t.nRoutes);
		t.routes[r].used := TRUE; t.routes[r].grp := g; t.routes[r].methods := methods * anyMethod;
		t.routes[r].name := name$;
		(* сегменты печати: литералы копируем в pool маршрута через full — смещения в full, строка full нужна, поэтому
		   литералы сегментов пересчитаем в pool при печати по дереву; здесь сохраняем литерал в pool *)
		FOR i := 0 TO t.routes[r].nseg - 1 DO
			IF t.routes[r].seg[i].kind = kLit THEN
				FOR k := 0 TO t.routes[r].seg[i].ll - 1 DO t.pool[t.poolN + k] := full[t.routes[r].seg[i].lb + k] END;
				t.routes[r].seg[i].lb := t.poolN; INC(t.poolN, t.routes[r].seg[i].ll)
			END
		END;
		k := 0;
		IF ~(mutNoGroupPipe IN mutations) THEN
			FOR i := 0 TO t.groups[g].pipe.n - 1 DO t.routes[r].steps[k] := t.groups[g].pipe.s[i]; INC(k) END
		END;
		FOR i := 0 TO pipe.n - 1 DO t.routes[r].steps[k] := pipe.s[i]; INC(k) END;
		t.routes[r].steps[k] := h; INC(k);
		t.routes[r].nSteps := k;
		route := r; res := ok
	END Add;

	PROCEDURE (t: Table) Find* (IN name: ARRAY OF SHORTCHAR): INTEGER, NEW;
		(** Номер маршрута по имени; -1 — нет. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO t.nRoutes - 1 DO
			IF (name # "") & (t.routes[i].name = name) THEN RETURN i END
		END;
		RETURN -1
	END Find;

	PROCEDURE (t: Table) ParamCount* (r: INTEGER): INTEGER, NEW;
		(** Сколько параметров у маршрута r. *)
	BEGIN
		IF (r < 0) OR (r >= t.nRoutes) THEN RETURN -1 END;
		RETURN t.routes[r].nparam
	END ParamCount;

	(* --- обратная печать ---------------------------------------------------------------------------- *)

	PROCEDURE PutS (IN s: ARRAY OF SHORTCHAR; VAR out: ARRAY OF SHORTCHAR; VAR n: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE s[i] # 0X DO
			IF n >= LEN(out) - 1 THEN RETURN FALSE END;
			out[n] := s[i]; INC(n); INC(i)
		END;
		RETURN TRUE
	END PutS;

	PROCEDURE Unreserved (c: INTEGER): BOOLEAN;
	BEGIN
		RETURN ((c >= 48) & (c <= 57)) OR ((c >= 65) & (c <= 90)) OR ((c >= 97) & (c <= 122))
			OR (c = 45) OR (c = 46) OR (c = 95) OR (c = 126)
	END Unreserved;

	PROCEDURE HexCh (d: INTEGER): SHORTCHAR;
	BEGIN
		IF d < 10 THEN RETURN SHORT(CHR(48 + d)) ELSE RETURN SHORT(CHR(55 + d)) END
	END HexCh;

	PROCEDURE (t: Table) Print* (r: INTEGER; IN a: Args; OUT url: ARRAY OF SHORTCHAR; OUT res: INTEGER), NEW;
		(** Путь маршрута r с параметрами a (по порядку шаблона; вид аргумента — как у параметра). *)
		VAR i, k, n, p, c, j: INTEGER; v: LONGINT; d: ARRAY 24 OF SHORTCHAR; good: BOOLEAN; lit: ARRAY 64 OF SHORTCHAR;
	BEGIN
		url := ""; res := noRoute;
		IF (r < 0) OR (r >= t.nRoutes) THEN RETURN END;
		IF a.n # t.routes[r].nparam THEN res := badArg; RETURN END;
		n := 0; p := 0; good := TRUE;
		IF t.routes[r].nseg = 0 THEN url[0] := "/"; url[1] := 0X; res := ok; RETURN END;
		FOR i := 0 TO t.routes[r].nseg - 1 DO
			good := good & PutS("/", url, n);
			IF t.routes[r].seg[i].kind = kLit THEN
				FOR k := 0 TO t.routes[r].seg[i].ll - 1 DO
					IF n < LEN(url) - 1 THEN url[n] := t.pool[t.routes[r].seg[i].lb + k]; INC(n) ELSE good := FALSE END
				END
			ELSIF t.routes[r].seg[i].kind = kInt THEN
				IF a.kind[p] # kInt THEN res := badArg; url := ""; RETURN END;
				v := a.v[p]; INC(p);
				IF v < 0 THEN good := good & PutS("-", url, n) END;
				IF v = MIN(LONGINT) THEN good := good & PutS("9223372036854775808", url, n)
				ELSE
					IF v < 0 THEN v := -v END;
					j := 0;
					REPEAT d[j] := SHORT(CHR(48 + SHORT(v MOD 10))); v := v DIV 10; INC(j) UNTIL v = 0;
					WHILE j > 0 DO
						DEC(j);
						IF n < LEN(url) - 1 THEN url[n] := d[j]; INC(n) ELSE good := FALSE END
					END
				END
			ELSE
				IF a.kind[p] # kStr THEN res := badArg; url := ""; RETURN END;
				lit := a.s[p]$; INC(p);
				j := 0;
				WHILE lit[j] # 0X DO
					c := ORD(lit[j]);
					IF Unreserved(c) OR (mutNoEncode IN mutations) THEN
						IF n < LEN(url) - 1 THEN url[n] := lit[j]; INC(n) ELSE good := FALSE END
					ELSE
						IF n < LEN(url) - 3 THEN
							url[n] := "%"; url[n + 1] := HexCh(c DIV 16); url[n + 2] := HexCh(c MOD 16); INC(n, 3)
						ELSE good := FALSE END
					END;
					INC(j)
				END
			END
		END;
		url[n] := 0X;
		IF good THEN res := ok ELSE url := ""; res := badArg END
	END Print;

	(* --- поиск маршрута ------------------------------------------------------------------------------ *)

	PROCEDURE IsInt (IN in: ARRAY OF BYTE; q, e: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF e <= q THEN RETURN FALSE END;
		IF mutIntLoose IN mutations THEN RETURN TRUE END;
		i := q;
		IF in[i] = 45 THEN INC(i) END;
		IF (i >= e) OR (e - i > 18) THEN RETURN FALSE END;
		WHILE i < e DO
			IF (in[i] < 48) OR (in[i] > 57) THEN RETURN FALSE END;
			INC(i)
		END;
		RETURN TRUE
	END IsInt;

	PROCEDURE Fits (t: Table; c: INTEGER; IN in: ARRAY OF BYTE; q, e: INTEGER): BOOLEAN;
		VAR i, ll: INTEGER;
	BEGIN
		IF t.nodes[c].kind = kLit THEN
			ll := t.nodes[c].ll;
			IF mutLitPrefix IN mutations THEN
				IF e - q < ll THEN RETURN FALSE END
			ELSIF e - q # ll THEN RETURN FALSE END;
			FOR i := 0 TO ll - 1 DO
				IF in[q + i] MOD 256 # ORD(t.pool[t.nodes[c].lb + i]) THEN RETURN FALSE END
			END;
			RETURN TRUE
		ELSIF t.nodes[c].kind = kInt THEN RETURN IsInt(in, q, e)
		ELSE RETURN e > q END
	END Fits;

	PROCEDURE Leaf (t: Table; n, np: INTEGER; VAR pb: Probe): INTEGER;
		VAR r, m: INTEGER;
	BEGIN
		r := -1;
		FOR m := 1 TO 7 DO IF t.nodes[n].rt[m] >= 0 THEN INCL(pb.allow, m) END END;
		IF mutAnyMethod IN mutations THEN
			FOR m := 7 TO 1 BY -1 DO IF t.nodes[n].rt[m] >= 0 THEN r := t.nodes[n].rt[m] END END
		ELSE
			IF (pb.method >= 1) & (pb.method <= 7) THEN r := t.nodes[n].rt[pb.method] END;
			IF (r < 0) & (pb.method = WebHttp.mHead) & ~(mutHeadNoGet IN mutations) THEN r := t.nodes[n].rt[WebHttp.mGet] END
		END;
		IF r < 0 THEN RETURN -1 END;
		IF (pb.grp >= 0) & (t.routes[r].grp # pb.grp) THEN RETURN -1 END;
		IF (r MOD 32) IN pb.tried[r DIV 32] THEN RETURN -1 END;
		pb.par.n := np;
		RETURN r
	END Leaf;

	PROCEDURE Walk (t: Table; IN in: ARRAY OF BYTE; n, p, end, np: INTEGER; VAR pb: Probe): INTEGER;
		(* узел n сопоставлен до p (p — на «/» или конец); ищем маршрут среди детей *)
		VAR q, e, c, r: INTEGER;
	BEGIN
		IF p >= end THEN RETURN Leaf(t, n, np, pb) END;
		q := p + 1; e := q;
		WHILE (e < end) & (in[e] # 47) DO INC(e) END;
		c := t.nodes[n].child;
		WHILE c >= 0 DO
			IF Fits(t, c, in, q, e) THEN
				IF t.nodes[c].kind = kLit THEN r := Walk(t, in, c, e, end, np, pb)
				ELSIF np < maxParams THEN
					pb.par.beg[np] := q; pb.par.len[np] := e - q;
					r := Walk(t, in, c, e, end, np + 1, pb)
				ELSE r := -1 END;
				IF r >= 0 THEN RETURN r END
			END;
			c := t.nodes[c].next
		END;
		RETURN -1
	END Walk;

	(* --- Ctx ---------------------------------------------------------------------------------------- *)

	PROCEDURE (IN c: Ctx) Method* (): INTEGER, NEW;
	BEGIN RETURN c.conn.w.req.method
	END Method;

	PROCEDURE (IN c: Ctx) Header* (IN name: ARRAY OF SHORTCHAR; OUT beg, len: INTEGER): BOOLEAN, NEW;
		(** Заголовок запроса: смещение и длина в c.conn.w.in. *)
	BEGIN RETURN c.conn.HeaderValue(name, beg, len)
	END Header;

	PROCEDURE (IN c: Ctx) HeaderIs* (IN name, value: ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR beg, len, i: INTEGER;
	BEGIN
		IF ~c.conn.HeaderValue(name, beg, len) THEN RETURN FALSE END;
		IF len # LEN(value$) THEN RETURN FALSE END;
		FOR i := 0 TO len - 1 DO
			IF c.conn.w.in[beg + i] MOD 256 # ORD(value[i]) THEN RETURN FALSE END
		END;
		RETURN TRUE
	END HeaderIs;

	PROCEDURE (IN c: Ctx) PathStart* (): INTEGER, NEW;
		(** Смещение пути запроса в c.conn.w.in; длина — c.conn.w.req.pathLen. *)
	BEGIN RETURN c.conn.w.req.uriBeg
	END PathStart;

	PROCEDURE (IN c: Ctx) Int* (i: INTEGER; OUT v: LONGINT): BOOLEAN, NEW;
		(** Параметр i как целое. *)
		VAR k, e: INTEGER; neg: BOOLEAN;
	BEGIN
		v := 0;
		IF (i < 0) OR (i >= c.par.n) THEN RETURN FALSE END;
		k := c.par.beg[i]; e := k + c.par.len[i]; neg := FALSE;
		IF (e > k) & (c.conn.w.in[k] = 45) THEN neg := TRUE; INC(k) END;
		IF (e <= k) OR (e - k > 18) THEN RETURN FALSE END;
		WHILE k < e DO
			IF (c.conn.w.in[k] < 48) OR (c.conn.w.in[k] > 57) THEN v := 0; RETURN FALSE END;
			v := v * 10 + (c.conn.w.in[k] - 48); INC(k)
		END;
		IF neg THEN v := -v END;
		RETURN TRUE
	END Int;

	PROCEDURE HexVal (b: INTEGER): INTEGER;
	BEGIN
		IF (b >= 48) & (b <= 57) THEN RETURN b - 48
		ELSIF (b >= 65) & (b <= 70) THEN RETURN b - 55
		ELSIF (b >= 97) & (b <= 102) THEN RETURN b - 87
		ELSE RETURN -1 END
	END HexVal;

	PROCEDURE (IN c: Ctx) Str* (i: INTEGER; OUT s: ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		(** Параметр i строкой, %XX раскодирован; FALSE — не поместилось (в s — начало) или нет параметра. *)
		VAR k, e, n, h, l, b: INTEGER;
	BEGIN
		s[0] := 0X;
		IF (i < 0) OR (i >= c.par.n) THEN RETURN FALSE END;
		k := c.par.beg[i]; e := k + c.par.len[i]; n := 0;
		WHILE k < e DO
			b := c.conn.w.in[k] MOD 256;
			IF (b = 37) & (k + 2 < e) & (HexVal(c.conn.w.in[k + 1] MOD 256) >= 0) & (HexVal(c.conn.w.in[k + 2] MOD 256) >= 0) THEN
				h := HexVal(c.conn.w.in[k + 1] MOD 256); l := HexVal(c.conn.w.in[k + 2] MOD 256);
				b := h * 16 + l; INC(k, 2)
			END;
			IF n >= LEN(s) - 1 THEN s[n] := 0X; RETURN FALSE END;
			s[n] := SHORT(CHR(b)); INC(n); INC(k)
		END;
		s[n] := 0X;
		RETURN TRUE
	END Str;

	PROCEDURE (IN c: Ctx) Print* (route: INTEGER; IN a: Args; OUT url: ARRAY OF SHORTCHAR; OUT res: INTEGER), NEW;
		(** Путь маршрута таблицы запроса (для редиректа). *)
	BEGIN c.tab.Print(route, a, url, res)
	END Print;

	(* --- обслуживание -------------------------------------------------------------------------------- *)

	PROCEDURE (t: Table) Dispatch* (c: WebServer.Conn), NEW;
		(** Выбрать маршрут, пройти звенья, отдать ответ (единственный Send). Выделений нет. *)
		VAR ctx: Ctx; pb: Probe; w: WebServer.Work; r, i, k, n, out, beg, end, first: INTEGER; hdrOk: BOOLEAN;
	BEGIN
		w := c.w; INC(t.served);
		ctx.conn := c; ctx.tab := t; ctx.route := -1; ctx.ses := NIL; ctx.par.n := 0;
		ctx.rep.Init(t.body);
		pb.method := w.req.method; pb.grp := -1; pb.tried[0] := {}; pb.tried[1] := {}; pb.allow := {}; pb.par.n := 0;
		beg := w.req.uriBeg; end := beg + w.req.pathLen;
		first := 0;
		LOOP
			IF (w.req.pathLen > 0) & (w.in[beg] = 47) THEN
				IF w.req.pathLen = 1 THEN r := Walk(t, w.in^, 0, end, end, 0, pb)
				ELSE r := Walk(t, w.in^, 0, beg, end, 0, pb) END
			ELSE r := -1 END;
			IF r < 0 THEN EXIT END;
			ctx.route := r; ctx.par := pb.par;
			n := t.routes[r].nSteps; i := 0; out := next;
			WHILE (i < n) & (out = next) DO out := t.routes[r].steps[i].Run(ctx); INC(i) END;
			IF mutAfterForward IN mutations THEN
				FOR k := 0 TO i - 1 DO t.routes[r].steps[k].After(ctx) END
			ELSE
				k := i - 1;
				WHILE k >= 0 DO t.routes[r].steps[k].After(ctx); DEC(k) END
			END;
			IF (out = skip) & ~(mutSkipIsDone IN mutations) THEN
				INC(t.skipped); INC(first);
				INCL(pb.tried[r DIV 32], r MOD 32);
				IF ~(mutSkipAnyGroup IN mutations) THEN pb.grp := t.routes[r].grp END;
				ctx.rep.Clear
			ELSE
				IF out = next THEN r := -1 END;	(* цепочка кончилась, никто не ответил *)
				EXIT
			END
		END;
		IF r < 0 THEN
			INC(t.missed);
			ctx.route := -1; ctx.rep.Clear;
			IF (first = 0) & (pb.allow # {}) THEN
				ctx.rep.Status(405, "Method Not Allowed");
				hdrOk := ctx.rep.Header("Allow", "GET, HEAD, POST, PUT, DELETE, OPTIONS, PATCH")
			ELSIF t.notFound # NIL THEN
				ctx.rep.NotFound;
				out := t.notFound.Run(ctx)
			ELSE ctx.rep.NotFound END
		END;
		IF ~ctx.rep.sent THEN ctx.rep.Send(c) END
	END Dispatch;

	PROCEDURE (h: Handler) Serve* (c: WebServer.Conn);
	BEGIN h.tab.Dispatch(c)
	END Serve;

	PROCEDURE ^ ChainOwned (IN ch: Chain; mod: Kernel.Module): BOOLEAN;

	PROCEDURE StepOwned (s: Step; mod: Kernel.Module): BOOLEAN;
	(* звено — код модуля mod: его тип или (развилка) условие и звенья её цепочек *)
	BEGIN
		IF s = NIL THEN RETURN FALSE END;
		IF Kernel.TypeOf(s^).mod = mod THEN RETURN TRUE END;
		WITH s: Branch DO
			RETURN (s.cond # NIL) & (Kernel.TypeOf(s.cond^).mod = mod) OR ChainOwned(s.yes, mod) OR ChainOwned(s.no, mod)
		ELSE RETURN FALSE
		END
	END StepOwned;

	PROCEDURE ChainOwned (IN ch: Chain; mod: Kernel.Module): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO ch.n - 1 DO IF StepOwned(ch.s[i], mod) THEN RETURN TRUE END END;
		RETURN FALSE
	END ChainOwned;

	PROCEDURE (h: Handler) Delegates* (mod: Kernel.Module): BOOLEAN;
		(* звенья и условия таблицы — код приложения: сторож выгрузки WebServer держит его модуль, пока таблица на
		   маршруте или ведёт соединение (ADR 0154) *)
		VAR t: Table; i, j: INTEGER;
	BEGIN
		t := h.tab;
		IF t = NIL THEN RETURN FALSE END;
		IF StepOwned(t.notFound, mod) THEN RETURN TRUE END;
		FOR i := 0 TO maxGroups - 1 DO
			IF t.groups[i].used & ChainOwned(t.groups[i].pipe, mod) THEN RETURN TRUE END
		END;
		FOR i := 0 TO maxRoutes - 1 DO
			IF t.routes[i].used THEN
				FOR j := 0 TO t.routes[i].nSteps - 1 DO IF StepOwned(t.routes[i].steps[j], mod) THEN RETURN TRUE END END
			END
		END;
		RETURN FALSE
	END Delegates;

	PROCEDURE NewHandler* (t: Table): Handler;
		VAR h: Handler;
	BEGIN
		NEW(h); h.tab := t;
		RETURN h
	END NewHandler;

	PROCEDURE Mount* (srv: WebServer.Server; IN prefix: ARRAY OF SHORTCHAR; t: Table);
		(** Подключить таблицу к серверу: все запросы с путём на prefix идут в t (prefix «/» — все). *)
	BEGIN
		srv.Handle(prefix, WebServer.allMethods, FALSE, NewHandler(t))
	END Mount;

BEGIN
	mutations := {}
END WebChain.

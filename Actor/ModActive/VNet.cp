MODULE ActorVNet;
(** Интерфейс одобрен владельцем 03.12.2026.

	Сеть и кластер виртуальных акторов ActorVGrain (docs/vactors-plan.md,
	шаг 5; ADR 0049). Один узел на процесс (ActorVGrain — один на процесс).

	Маршрут. Ключ попадает в корзину (диапазон хеша ключа, buckets
	корзин); корзина принадлежит живому члену с наибольшим весом
	ActorVHash.Weight(член, "vgrain", номер корзины) — тот же
	рандеву-хеш). Таблица «корзина → член» считается при
	смене состава (SetAlive; службу состава ведёт тот, кто
	знает о жизни узлов); на письмо — хеш ключа и чтение таблицы. Модуль ставит
	себя маршрутизатором ActorVGrain (Join): Tell чужому ключу — сюда.

	Кадр = байты писем. Письмо чужому ключу копируется (ActorV.Pack:
	«использованная длина», заполнители — нули) в пачку узла-владельца;
	Flush в конце прохода (после ActorV.Run) отдаёт проводу один кадр на
	узел. Кадр: заголовок 16 байт (метка, число записей, вид кадра, 0);
	записи по 16 байт заголовка (ключ 8, вид * 65536 + тип, длина) и байты
	до кратного 4. Имена видов и типов писем — словарь внутри кадра
	(запись с видом 0: номер, opKind или opType; байты — отпечаток
	раскладки 4 байта и имя по два байта на знак): каждый кадр читается
	сам, номера видов на узлах могут быть разными. Тип письма, отпечаток
	которого у получателя другой, отвергается (badLayout), остальные
	письма кадра доставляются.

	Рукопожатие (HelloFrame, Accept): первое сообщение соединения —
	метка, ширина адреса узла (4 или 8: смешанный кластер i386 + amd64
	разрешён), отпечаток раскладки (виды: имя и раскладка сохраняемой
	части; типы писем, объявленные Declare) и имя узла. Другой отпечаток —
	соединение отвергается.

	Переезд. Rebalance после смены состава: ключи этого узла, корзина
	которых ушла к другому члену, выгружаются (снимок), байты снимков
	уходят кадром снимков новому владельцу (ActorVGrain.TakeOut / PutIn):
	диапазон ключей — копией байтов. Вид без хранилища просто забывает
	ушедших. Напоминания ушедших ключей (ActorVRemind, если открыт) уходят
	своим кадром (вид кадра reminders) и встают у нового владельца.

	Без выделений на горячем пути: пачки — массивы, взятые при первом
	письме узлу; разбор кадра — на месте, письмо — через буфер вне кучи.
	Выделяют только смена состава и переезд.

	Перевод версий писем (ADR 0193). Новая раскладка письма — новый тип (ИмяV2); старый остаётся в образе, пока в
	кластере есть узлы старой версии. Upgrade(старый, новый, conv) — приём: письмо старого типа переводится в новый до
	ActorVGrain.Tell (цепочка V1 -> V2 -> V3, не больше maxUpgrades подряд; отказ conv или цикл — badUpgrade, письмо
	не доставляется). Downgrade(новый, старый, conv) — отправка: письмо нового типа уходит старым типом, пока он
	нужен узлам старой версии; в отпечаток рукопожатия объявленный новый тип входит своим старым, поэтому новый узел
	с Downgrade соединяется со старыми. Обновление по очереди: новые узлы — с Upgrade и Downgrade; когда старых не
	осталось, Downgrade снимается (conv = NIL) на всех узлах по очереди же. Таблицы — до прихода писем (без замка);
	перевод — в буфере вне кучи, без выделений.

	Провод — абстрактный Wire (ActorVNetTcp — TCP); доставка «не более
	одного раза». Request и Ask между узлами не сделаны (ActorVGrain.remote). *)

	IMPORT S := SYSTEM, Kernel, Os := ActorVOs, ActorV, ActorVGrain, ActorVRemind, ActorVHash;

	CONST
		maxNodes* = 32;
		buckets* = 4096;	(** корзин (диапазонов ключей) *)
		frameCap* = 100000H;	(** наибольший кадр, байт *)
		nameLen* = 64;

		(** вид кадра *)
		letters* = 0; snapshots* = 1; reminders* = 2;

		(** порчи для тестов *)
		mutNoLayoutCheck* = 0;	(** отпечаток типа в словаре кадра не сверяется *)
		mutRawCopy* = 1;	(** письмо копируется целиком, заполнители не обнуляются *)
		mutNoBatch* = 2;	(** кадр на каждое письмо *)
		mutStaleRoute* = 3;	(** смена состава не пересчитывает таблицу корзин *)
		mutNoMove* = 4;	(** Rebalance не переносит снимки ушедших ключей *)
		mutKeepDict* = 5;	(** словарь пачки не сбрасывается после кадра *)
		mutMinWeight* = 6;	(** владелец корзины — наименьший вес *)
		mutNoHelloCheck* = 7;	(** отпечаток рукопожатия не сверяется *)
		mutCountOff* = 8;	(** в заголовке кадра на запись меньше *)
		mutIgnoreDead* = 9;	(** таблица корзин считается и по мёртвым членам *)
		mutNoRemindMove* = 10;	(** Rebalance не переносит напоминания ушедших ключей *)
		mutNoUpgrade* = 11;	(** приём не переводит старый тип письма в новый *)
		mutNoDowngrade* = 12;	(** отправка не переводит новый тип письма в старый *)
		mutFingerNew* = 13;	(** отпечаток берёт новый тип, а не старый, при Downgrade *)

		maxUpgrades* = 16;	(** переводов в каждой таблице и подряд в одной цепочке *)
		(** итог Upgrade, Downgrade *)
		upOk* = 0; upBadType* = 1; upFull* = 2;

		fHead = 16; recHead = 16;
		frameMagic = 564E4631H;	(* "VNF1" *)
		helloMagic = 564E4831H;	(* "VNH1" *)
		opKind = 1; opType = 2;
		maxBt = 250; maxBk = 64;

	TYPE
		Name* = ARRAY nameLen OF CHAR;

		(** Провод: доставляет кадр узлу по имени. Принятый кадр провод отдаёт
			Deliver; первое сообщение соединения — HelloFrame, принимающая
			сторона сверяет его Accept. *)
		Wire* = POINTER TO ABSTRACT RECORD END;

		(** Перевод письма: old — запись старого типа, new — обнулённая запись нового (типы — как названы в Upgrade или
			Downgrade). FALSE — письмо не переводится. Без писем, записей и выделений. *)
		Converter* = PROCEDURE (IN old: ActorV.Msg; VAR new: ActorV.Msg): BOOLEAN;

		Bytes = POINTER TO ARRAY OF BYTE;

		Pack = RECORD
			b: Bytes; n, count, kindOf: INTEGER;
			bk: ARRAY maxBk OF INTEGER;	(* номер вида узла -> номер в словаре кадра *)
			bt: ARRAY maxBt OF S.ADDRESS; nbk, nbt: INTEGER;
			lastT: S.ADDRESS; lastTi: INTEGER
		END;

		Member = RECORD
			name: Name;
			alive: BOOLEAN;
			p, s, r: Pack	(* письма, снимки, напоминания *)
		END;

		Router = POINTER TO RECORD (ActorVGrain.Router) END;

		Declared = POINTER TO RECORD t: Kernel.Type; next: Declared END;

		Keys = POINTER TO ARRAY OF LONGINT;

	VAR
		self-: Name;	(** имя этого узла *)
		wire-: Wire;
		mutations*: SET;
		(** счётчики *)
		sent-, received-: LONGINT;	(** писем ушло в кадры; принято и отдано ActorVGrain *)
		framesOut-, framesIn-, bytesOut-, bytesIn-: LONGINT;
		badLayout-: LONGINT;	(** писем отвергнуто: отпечаток типа другой или тип неизвестен *)
		dropped-: LONGINT;	(** писем потеряно: провод не принял кадр, кадр испорчен, вид неизвестен *)
		forwarded-: LONGINT;	(** принятых писем, ушедших дальше (состав разошёлся) *)
		movedOut-, movedIn-: LONGINT;	(** снимков ушло и принято при переезде *)
		remindOut-, remindIn-: LONGINT;	(** записей напоминаний ушло и принято при переезде (ActorVRemind) *)
		refusedPeers-: LONGINT;	(** рукопожатий отвергнуто *)
		upgraded-, downgraded-: LONGINT;	(** писем переведено при приёме и при отправке *)
		badUpgrade-: LONGINT;	(** писем не доставлено: перевод отказал или зациклился *)
		rebalances-: INTEGER;

		m: ARRAY maxNodes OF Member; n, me: INTEGER;
		owner: ARRAY buckets OF BYTE;	(* номер члена; при n = 0 — всё здесь *)
		router: Router;
		declared: Declared;
		rkinds: ARRAY maxBk + 1 OF ActorVGrain.Kind;
		rtypes: ARRAY maxBt + 1 OF Kernel.Type;
		rscr, rup, rdown: S.ADDRESS;	(* приём; второй буфер перевода при приёме; перевод при отправке *)
		upFrom, upTo, downFrom, downTo: ARRAY maxUpgrades OF Kernel.Type;
		upConv, downConv: ARRAY maxUpgrades OF Converter; nUp, nDown: INTEGER;
		snap, rbuf: Bytes;
		keys: Keys;
		msgBase: Kernel.Type; startedSample: ActorV.Started;
		inDeliver: BOOLEAN;

	PROCEDURE (w: Wire) Send* (IN to: ARRAY OF CHAR; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN, NEW, ABSTRACT;
	(** Пост: TRUE — кадр b[0 .. len-1] принят к отправке узлу to. *)

	(* --- корзины и состав ------------------------------------------------------------ *)

	PROCEDURE Bucket* (key: LONGINT): INTEGER;
	(** Корзина ключа: 0 .. buckets-1; одинаково на i386 и amd64. *)
		VAR l0, l1, l2, l3, x: INTEGER;
	BEGIN
		l0 := SHORT(key MOD 10000H); key := key DIV 10000H;
		l1 := SHORT(key MOD 10000H); key := key DIV 10000H;
		l2 := SHORT(key MOD 10000H); key := key DIV 10000H;
		l3 := SHORT(key MOD 10000H);
		x := ((l3 * 31 + l2) * 65599 + l1) * 65599 + l0;
		x := x * (-1640531535);
		x := ORD(BITS(x) / BITS(ASH(x, -15)));
		x := x * (-2048144789);
		x := ORD(BITS(x) / BITS(ASH(x, -13)));
		RETURN x MOD buckets
	END Bucket;

	PROCEDURE IntStr (x: INTEGER; OUT s: ARRAY OF CHAR);
		VAR d: ARRAY 12 OF CHAR; i, j: INTEGER;
	BEGIN
		i := 0; REPEAT d[i] := CHR(ORD("0") + x MOD 10); x := x DIV 10; INC(i) UNTIL x = 0;
		j := 0; WHILE i > 0 DO DEC(i); s[j] := d[i]; INC(j) END; s[j] := 0X
	END IntStr;

	PROCEDURE Recompute;
		VAR b, i, best: INTEGER; w, bw: LONGINT; key: ARRAY 12 OF CHAR;
	BEGIN
		FOR b := 0 TO buckets - 1 DO
			IntStr(b, key); best := -1; bw := 0;
			FOR i := 0 TO n - 1 DO
				IF m[i].alive OR (mutIgnoreDead IN mutations) THEN
					w := ActorVHash.Weight(m[i].name, "vgrain", key);
					IF (best < 0) OR ~(mutMinWeight IN mutations) & ((w > bw) OR (w = bw) & (m[i].name < m[best].name))
						OR (mutMinWeight IN mutations) & (w < bw) THEN
						best := i; bw := w
					END
				END
			END;
			IF best < 0 THEN best := me END;
			owner[b] := SHORT(SHORT(best))
		END
	END Recompute;

	PROCEDURE Find (IN name: ARRAY OF CHAR): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < n) & (m[i].name # name) DO INC(i) END;
		IF i = n THEN RETURN -1 END;
		RETURN i
	END Find;

	PROCEDURE AddMember (IN name: ARRAY OF CHAR): INTEGER;
	BEGIN
		ASSERT(n < maxNodes, 21);
		m[n].name := name$; m[n].alive := TRUE;
		m[n].p.b := NIL; m[n].s.b := NIL; m[n].r.b := NIL; INC(n);
		RETURN n - 1
	END AddMember;

	PROCEDURE OwnerOf* (key: LONGINT; OUT node: ARRAY OF CHAR);
	(** Пост: имя узла-владельца ключа по таблице корзин этого узла. *)
	BEGIN
		IF n = 0 THEN node := self$ ELSE node := m[owner[Bucket(key)] MOD 256].name$ END
	END OwnerOf;

	PROCEDURE Here* (key: LONGINT): BOOLEAN;
	(** Пост: ключ живёт на этом узле. *)
	BEGIN
		RETURN (n = 0) OR (owner[Bucket(key)] MOD 256 = me)
	END Here;

	PROCEDURE Members* (): INTEGER;
	BEGIN
		RETURN n
	END Members;

	PROCEDURE MemberName* (i: INTEGER; OUT name: ARRAY OF CHAR);
	BEGIN
		IF (i < 0) OR (i >= n) THEN name := "" ELSE name := m[i].name$ END
	END MemberName;

	PROCEDURE Alive* (IN name: ARRAY OF CHAR): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := Find(name); RETURN (i >= 0) & m[i].alive
	END Alive;

	PROCEDURE Owned* (): INTEGER;
	(** Пост: корзин у этого узла. *)
		VAR b, c: INTEGER;
	BEGIN
		c := 0; FOR b := 0 TO buckets - 1 DO IF owner[b] MOD 256 = me THEN INC(c) END END;
		RETURN c
	END Owned;

	(* --- пачки ------------------------------------------------------------------------ *)

	PROCEDURE Reset (VAR p: Pack);
		VAR i: INTEGER;
	BEGIN
		p.n := fHead; p.count := 0;
		IF ~(mutKeepDict IN mutations) THEN
			FOR i := 0 TO maxBk - 1 DO p.bk[i] := 0 END;
			p.nbk := 0; p.nbt := 0; p.lastT := 0
		END
	END Reset;

	PROCEDURE Ensure (VAR p: Pack);
	BEGIN
		IF p.b = NIL THEN NEW(p.b, frameCap); p.nbk := 0; p.nbt := 0; Reset(p) END
	END Ensure;

	PROCEDURE PutRec (VAR p: Pack; key: LONGINT; kt, len: INTEGER);
	(* заголовок записи; байты (len) уже лежат с p.n + recHead *)
		VAR a: S.ADDRESS;
	BEGIN
		a := S.ADR(p.b[p.n]);
		S.PUT(a, key); S.PUT(a + 8, kt); S.PUT(a + 12, len);
		INC(p.n, recHead + (len + 3) DIV 4 * 4)
	END PutRec;

	PROCEDURE PutName (VAR p: Pack; no, op, layout: INTEGER; IN s: ARRAY OF CHAR);
		VAR a: S.ADDRESS; l: INTEGER;
	BEGIN
		l := LEN(s$);
		a := S.ADR(p.b[p.n + recHead]);
		S.PUT(a, layout); S.MOVE(S.ADR(s[0]), a + 4, 2 * l);
		PutRec(p, no, op, 4 + 2 * l)
	END PutName;

	PROCEDURE TypeName (t: Kernel.Type; OUT full: ARRAY OF CHAR);
		VAR mn, tn: Kernel.Name; i, j: INTEGER;
	BEGIN
		Kernel.GetModName(t.mod, mn); Kernel.GetTypeName(t, tn);
		j := 0; i := 0; WHILE mn[i] # 0X DO full[j] := mn[i]; INC(i); INC(j) END;
		full[j] := "."; INC(j); i := 0; WHILE tn[i] # 0X DO full[j] := tn[i]; INC(i); INC(j) END; full[j] := 0X
	END TypeName;

	PROCEDURE KindIdx (VAR p: Pack; k: ActorVGrain.Kind): INTEGER;
		VAR name: ARRAY 256 OF CHAR;
	BEGIN
		IF p.bk[k.id] = 0 THEN
			INC(p.nbk); p.bk[k.id] := p.nbk;
			ActorVGrain.KindName(k, name); PutName(p, p.nbk, opKind, ActorVGrain.StateLayout(k), name)
		END;
		RETURN p.bk[k.id]
	END KindIdx;

	PROCEDURE TypeIdx (VAR p: Pack; t: Kernel.Type): INTEGER;
		VAR a: S.ADDRESS; i: INTEGER; full: ARRAY 2 * Kernel.nameLen OF CHAR;
	BEGIN
		a := S.VAL(S.ADDRESS, t);
		IF a = p.lastT THEN RETURN p.lastTi END;
		i := 0; WHILE (i < p.nbt) & (p.bt[i] # a) DO INC(i) END;
		IF i = p.nbt THEN
			TypeName(t, full); p.bt[p.nbt] := a; INC(p.nbt); PutName(p, p.nbt, opType, ActorV.Layout(t), full)
		END;
		p.lastT := a; p.lastTi := i + 1;
		RETURN p.lastTi
	END TypeIdx;

	PROCEDURE Ship (j: INTEGER; VAR p: Pack): BOOLEAN;
		VAR a: S.ADDRESS; cnt: INTEGER; okw: BOOLEAN;
	BEGIN
		IF p.count = 0 THEN RETURN TRUE END;
		a := S.ADR(p.b[0]); cnt := p.count; IF mutCountOff IN mutations THEN DEC(cnt) END;
		S.PUT(a, frameMagic); S.PUT(a + 4, cnt); S.PUT(a + 8, p.kindOf); S.PUT(a + 12, 0);
		okw := (wire # NIL) & wire.Send(m[j].name, p.b^, p.n);
		IF okw THEN INC(framesOut); INC(bytesOut, p.n) ELSE INC(dropped, p.count) END;
		Reset(p);
		RETURN okw
	END Ship;

	PROCEDURE Room (j: INTEGER; VAR p: Pack; need: INTEGER);
		VAR okw: BOOLEAN;
	BEGIN
		IF p.n + need > frameCap THEN okw := Ship(j, p) END
	END Room;

	PROCEDURE^ Put (j: INTEGER; IN to: ActorVGrain.Id; k: ActorVGrain.Kind; t: Kernel.Type; IN msg: ActorV.Msg): BOOLEAN;
	PROCEDURE^ Zero (a: S.ADDRESS; c: INTEGER);

	PROCEDURE Forward (j: INTEGER; IN to: ActorVGrain.Id; IN msg: ActorV.Msg): BOOLEAN;
		VAR k: ActorVGrain.Kind; t: Kernel.Type; i: INTEGER;
	BEGIN
		k := ActorVGrain.KindAt(to.kind);
		IF (k = NIL) OR (k.id >= maxBk) THEN INC(dropped); RETURN FALSE END;
		Ensure(m[j].p); m[j].p.kindOf := letters;
		t := Kernel.TypeOf(msg);
		IF (nDown > 0) & ~(mutNoDowngrade IN mutations) THEN
			i := 0; WHILE (i < nDown) & (downFrom[i] # t) DO INC(i) END;
			IF i < nDown THEN
				Zero(rdown, downTo[i].size);
				IF ~downConv[i](msg, S.THISRECORD(rdown, S.VAL(S.ADDRESS, downTo[i]))) THEN INC(badUpgrade); RETURN FALSE END;
				INC(downgraded);
				RETURN Put(j, to, k, downTo[i], S.THISRECORD(rdown, S.VAL(S.ADDRESS, downTo[i])))
			END
		END;
		RETURN Put(j, to, k, t, msg)
	END Forward;

	PROCEDURE Put (j: INTEGER; IN to: ActorVGrain.Id; k: ActorVGrain.Kind; t: Kernel.Type; IN msg: ActorV.Msg): BOOLEAN;
		VAR len, ki, ti: INTEGER; okw: BOOLEAN;
	BEGIN
		Room(j, m[j].p, recHead + t.size + 2 * (recHead + 4 + 4 * Kernel.nameLen) + 8);
		IF m[j].p.nbt = maxBt THEN okw := Ship(j, m[j].p) END;
		ki := KindIdx(m[j].p, k); ti := TypeIdx(m[j].p, t);
		IF mutRawCopy IN mutations THEN
			len := t.size; S.MOVE(S.ADR(msg), S.ADR(m[j].p.b[m[j].p.n + recHead]), len)
		ELSIF ~ActorV.Pack(msg, m[j].p.b^, m[j].p.n + recHead, len) THEN INC(dropped); RETURN FALSE
		END;
		PutRec(m[j].p, to.key, ki * 65536 + ti, len);
		INC(m[j].p.count); INC(sent);
		IF inDeliver THEN INC(forwarded) END;
		IF mutNoBatch IN mutations THEN okw := Ship(j, m[j].p) END;
		RETURN TRUE
	END Put;

	PROCEDURE (r: Router) Here (IN to: ActorVGrain.Id): BOOLEAN;
	BEGIN
		RETURN (n = 0) OR (owner[Bucket(to.key)] MOD 256 = me)
	END Here;

	PROCEDURE (r: Router) Forward (IN to: ActorVGrain.Id; IN msg: ActorV.Msg): BOOLEAN;
	BEGIN
		RETURN Forward(owner[Bucket(to.key)] MOD 256, to, msg)
	END Forward;

	PROCEDURE Flush* (): INTEGER;
	(** Конец прохода: пачка каждого узла — одним кадром на провод. Звать
		после ActorV.Run (и ActorVGrain.Flush). Пост: кадров отдано. *)
		VAR j, c: INTEGER;
	BEGIN
		c := 0;
		FOR j := 0 TO n - 1 DO
			IF (m[j].p.b # NIL) & (m[j].p.count > 0) THEN IF Ship(j, m[j].p) THEN INC(c) END END
		END;
		RETURN c
	END Flush;

	(* --- приём ------------------------------------------------------------------------ *)

	PROCEDURE GetName (a: S.ADDRESS; nb: INTEGER; OUT s: ARRAY OF CHAR);
		VAR i: INTEGER; c: CHAR;
	BEGIN
		i := 0;
		WHILE (i < nb DIV 2) & (i < LEN(s) - 1) DO S.GET(a + 2 * i, c); s[i] := c; INC(i) END;
		s[i] := 0X
	END GetName;

	PROCEDURE FindType (IN full: ARRAY OF CHAR): Kernel.Type;
		VAR mn, tn: Kernel.Name; i, j, dot: INTEGER; md: Kernel.Module; t: Kernel.Type;
	BEGIN
		dot := -1; i := 0; WHILE full[i] # 0X DO IF full[i] = "." THEN dot := i END; INC(i) END;
		IF (dot <= 0) OR (dot >= LEN(mn)) OR (i - dot >= LEN(tn)) THEN RETURN NIL END;
		FOR j := 0 TO dot - 1 DO mn[j] := full[j] END; mn[dot] := 0X;
		j := 0; i := dot + 1; WHILE full[i] # 0X DO tn[j] := full[i]; INC(i); INC(j) END; tn[j] := 0X;
		md := Kernel.ThisMod(mn); IF md = NIL THEN RETURN NIL END;
		t := Kernel.ThisType(md, tn);
		IF (t = NIL) OR (Kernel.LevelOf(t) < 1) OR (t.base[0] # msgBase) OR (t.size > ActorV.maxMsg) THEN RETURN NIL END;
		RETURN t
	END FindType;

	PROCEDURE Zero (a: S.ADDRESS; c: INTEGER);
	BEGIN
		WHILE (c > 0) & (a MOD 4 # 0) DO S.PUT(a, SHORT(SHORT(0))); INC(a); DEC(c) END;
		WHILE c >= 4 DO S.PUT(a, 0); INC(a, 4); DEC(c, 4) END;
		WHILE c > 0 DO S.PUT(a, SHORT(SHORT(0))); INC(a); DEC(c) END
	END Zero;

	PROCEDURE Upgraded (VAR t: Kernel.Type): S.ADDRESS;
	(* письмо типа t в rscr переводится по таблице Upgrade, пока для его типа есть перевод; буферы rscr и rup — по
		очереди. Пост: адрес письма последнего типа t; 0 — перевод отказал или зациклился *)
		VAR cur, nxt: S.ADDRESS; i, hops: INTEGER;
	BEGIN
		cur := rscr; nxt := rup; hops := 0;
		LOOP
			i := 0; WHILE (i < nUp) & (upFrom[i] # t) DO INC(i) END;
			IF i = nUp THEN RETURN cur END;
			IF hops >= maxUpgrades THEN RETURN 0 END;
			Zero(nxt, upTo[i].size);
			IF ~upConv[i](S.THISRECORD(cur, S.VAL(S.ADDRESS, t)), S.THISRECORD(nxt, S.VAL(S.ADDRESS, upTo[i]))) THEN RETURN 0 END;
			INC(upgraded); INC(hops); t := upTo[i];
			IF cur = rscr THEN cur := rup; nxt := rscr ELSE cur := rscr; nxt := rup END
		END
	END Upgraded;

	PROCEDURE Deliver* (IN b: ARRAY OF BYTE; at, len: INTEGER);
	(** Кадр от провода. Письма — ActorVGrain.Tell (ключ, ушедший дальше по
		составу этого узла, пересылается); снимки — ActorVGrain.PutIn.
		Кадр — b[at .. at+len-1]. Испорченный кадр — остаток отбрасывается
		(dropped). Пред: 0 <= at, at + len <= LEN(b) — 20; не из обработчика. *)
		VAR a, ma: S.ADDRESS; pos, kt, ln, ki, ti, cnt, kind, magic, lay, ver, got: INTEGER; key: LONGINT;
			k: ActorVGrain.Kind; t: Kernel.Type; id: ActorVGrain.Id; full: ARRAY 2 * Kernel.nameLen OF CHAR;
	BEGIN
		ASSERT((at >= 0) & (len >= 0) & (at + len <= LEN(b)), 20);
		IF len < fHead THEN INC(dropped); RETURN END;
		a := S.ADR(b[0]) + at; S.GET(a, magic); S.GET(a + 4, cnt); S.GET(a + 8, kind);
		IF magic # frameMagic THEN INC(dropped); RETURN END;
		INC(framesIn); INC(bytesIn, len);
		FOR ki := 0 TO maxBk DO rkinds[ki] := NIL END;
		FOR ti := 0 TO maxBt DO rtypes[ti] := NIL END;
		pos := fHead; got := 0; inDeliver := TRUE;
		WHILE (pos + recHead <= len) & (got < cnt) DO
			S.GET(a + pos, key); S.GET(a + pos + 8, kt); S.GET(a + pos + 12, ln);
			IF (ln < 0) OR (pos + recHead + ln > len) THEN INC(dropped, cnt - got); pos := len
			ELSE
				ki := kt DIV 65536; ti := kt MOD 65536;
				IF ki = 0 THEN
					S.GET(a + pos + recHead, lay); GetName(a + pos + recHead + 4, ln - 4, full);
					IF (kt = opKind) & (key > 0) & (key <= maxBk) THEN
						k := ActorVGrain.ThisKind(full);
						IF (k # NIL) & (ActorVGrain.StateLayout(k) # lay) & ~(mutNoLayoutCheck IN mutations) THEN k := NIL END;
						rkinds[key] := k
					ELSIF (kt = opType) & (key > 0) & (key <= maxBt) THEN
						t := FindType(full);
						IF (t # NIL) & (ActorV.Layout(t) # lay) & ~(mutNoLayoutCheck IN mutations) THEN t := NIL END;
						rtypes[key] := t
					END
				ELSE
					INC(got);
					IF ki <= maxBk THEN k := rkinds[ki] ELSE k := NIL END;
					IF k = NIL THEN INC(dropped)
					ELSIF kind = reminders THEN
						IF ln > LEN(rbuf) THEN INC(dropped)
						ELSE
							IF ln > 0 THEN S.MOVE(a + pos + recHead, S.ADR(rbuf[0]), ln) END;
							IF ActorVRemind.PutIn(k, key, rbuf^, ln) THEN INC(remindIn) ELSE INC(dropped) END
						END
					ELSIF kind = snapshots THEN
						IF ln > LEN(snap) THEN INC(dropped)
						ELSE
							IF ln > 0 THEN S.MOVE(a + pos + recHead, S.ADR(snap[0]), ln) END;
							IF ActorVGrain.PutIn(k, key, snap^, ln, ti) THEN INC(movedIn) ELSE INC(dropped) END
						END
					ELSE
						IF ti <= maxBt THEN t := rtypes[ti] ELSE t := NIL END;
						IF (t = NIL) OR (ln > t.size) THEN INC(badLayout)
						ELSE
							Zero(rscr, t.size); IF ln > 0 THEN S.MOVE(a + pos + recHead, rscr, ln) END;
							ActorVGrain.IdOf(k, key, id);
							IF (nUp > 0) & ~(mutNoUpgrade IN mutations) THEN ma := Upgraded(t) ELSE ma := rscr END;
							IF ma = 0 THEN INC(badUpgrade)
							ELSIF ActorVGrain.Tell(id, S.THISRECORD(ma, S.VAL(S.ADDRESS, t))) THEN INC(received) ELSE INC(dropped) END
						END
					END
				END;
				pos := pos + recHead + (ln + 3) DIV 4 * 4
			END
		END;
		IF got < cnt THEN INC(dropped, cnt - got) END;
		inDeliver := FALSE
	END Deliver;

	(* --- рукопожатие ------------------------------------------------------------------- *)

	PROCEDURE Mix (h, x: INTEGER): INTEGER;
	BEGIN
		h := ORD(BITS(h) / BITS(x)); h := h * 16777619;
		RETURN ORD(BITS(h) / BITS(ASH(h, -16)))
	END Mix;

	PROCEDURE NameHash (IN s: ARRAY OF CHAR): INTEGER;
		VAR h, i: INTEGER;
	BEGIN
		h := -2128831035; i := 0;
		WHILE s[i] # 0X DO h := Mix(h, ORD(s[i])); INC(i) END;
		RETURN h
	END NameHash;

	PROCEDURE Shown (t: Kernel.Type): Kernel.Type;
	(* тип, которым t видят другие узлы: старый тип Downgrade, пока перевод стоит *)
		VAR i: INTEGER;
	BEGIN
		IF mutFingerNew IN mutations THEN RETURN t END;
		i := 0; WHILE (i < nDown) & (downFrom[i] # t) DO INC(i) END;
		IF i < nDown THEN RETURN downTo[i] END;
		RETURN t
	END Shown;

	PROCEDURE Fingerprint* (): INTEGER;
	(** Отпечаток раскладки узла: виды (имя, раскладка сохраняемой части) и
		типы писем, объявленные Declare (тип с Downgrade — своим старым типом;
		каждый тип один раз); от порядка регистрации не зависит. *)
		VAR f, i: INTEGER; k: ActorVGrain.Kind; name: ARRAY 256 OF CHAR; d, e: Declared; t: Kernel.Type;
			full: ARRAY 2 * Kernel.nameLen OF CHAR;
	BEGIN
		f := 0;
		FOR i := 1 TO ActorVGrain.KindCount() DO
			k := ActorVGrain.KindAt(i); ActorVGrain.KindName(k, name);
			IF name # "" THEN f := f + Mix(NameHash(name), ActorVGrain.StateLayout(k)) END
		END;
		d := declared;
		WHILE d # NIL DO
			t := Shown(d.t);
			e := declared; WHILE (e # d) & (Shown(e.t) # t) DO e := e.next END;
			IF e = d THEN TypeName(t, full); f := f + Mix(NameHash(full), ActorV.Layout(t)) * 3 END;	(* тип — один раз *)
			d := d.next
		END;
		RETURN f
	END Fingerprint;

	PROCEDURE Declare* (IN sample: ActorV.Msg; OUT res: INTEGER);
	(** Тип письма — в отпечаток рукопожатия (узлы с другой раскладкой его не
		соединятся). Пост: res = ActorV.ok или причина отказа типа. *)
		VAR t: Kernel.Type; d: Declared;
	BEGIN
		ActorV.RegisterMsg(sample, res);
		IF res # ActorV.ok THEN RETURN END;
		t := Kernel.TypeOf(sample);
		d := declared; WHILE (d # NIL) & (d.t # t) DO d := d.next END;
		IF d = NIL THEN NEW(d); d.t := t; d.next := declared; declared := d END
	END Declare;

	PROCEDURE MsgType (IN x: ActorV.Msg): Kernel.Type;
		VAR t: Kernel.Type;
	BEGIN
		t := Kernel.TypeOf(x);
		IF (Kernel.LevelOf(t) < 1) OR (t.base[0] # msgBase) OR (t.size > ActorV.maxMsg) THEN RETURN NIL END;
		RETURN t
	END MsgType;

	PROCEDURE Enter (VAR from, to: ARRAY OF Kernel.Type; VAR conv: ARRAY OF Converter; VAR cnt: INTEGER;
		IN a, b: ActorV.Msg; c: Converter; OUT res: INTEGER);
		VAR x, y: Kernel.Type; i: INTEGER;
	BEGIN
		x := MsgType(a); y := MsgType(b);
		IF (x = NIL) OR (y = NIL) OR (x = y) THEN res := upBadType; RETURN END;
		i := 0; WHILE (i < cnt) & (from[i] # x) DO INC(i) END;
		res := upOk;
		IF c = NIL THEN	(* снять перевод *)
			IF i < cnt THEN DEC(cnt); from[i] := from[cnt]; to[i] := to[cnt]; conv[i] := conv[cnt]; from[cnt] := NIL END
		ELSIF (i = cnt) & (cnt = maxUpgrades) THEN res := upFull
		ELSE from[i] := x; to[i] := y; conv[i] := c; IF i = cnt THEN INC(cnt) END
		END
	END Enter;

	PROCEDURE Upgrade* (IN old, new: ActorV.Msg; conv: Converter; OUT res: INTEGER);
	(** Приём: письмо типа old переводится в тип new процедурой conv (old и new — образцы). Тот же old второй раз —
		перевод заменяется; conv = NIL — перевод снят. Пост: res = upOk; upBadType — типы одинаковы, не письма или
		длиннее ActorV.maxMsg; upFull — таблица на maxUpgrades полна. Звать до прихода писем. *)
	BEGIN Enter(upFrom, upTo, upConv, nUp, old, new, conv, res) END Upgrade;

	PROCEDURE Downgrade* (IN new, old: ActorV.Msg; conv: Converter; OUT res: INTEGER);
	(** Отправка: письмо типа new уходит типом old (перевод conv), в отпечатке рукопожатия new — как old. conv = NIL —
		перевод снят (старых узлов в кластере не осталось). Итог — как у Upgrade. Звать до отправки писем. *)
	BEGIN Enter(downFrom, downTo, downConv, nDown, new, old, conv, res) END Downgrade;

	PROCEDURE HelloFrame* (VAR b: ARRAY OF BYTE; OUT len: INTEGER);
	(** Первое сообщение соединения: метка, ширина адреса, отпечаток, имя.
		Пред: LEN(b) >= 16 + 2 * nameLen — 20. *)
		VAR a: S.ADDRESS; l: INTEGER;
	BEGIN
		ASSERT(LEN(b) >= 16 + 2 * nameLen, 20);
		a := S.ADR(b[0]); l := LEN(self$);
		S.PUT(a, helloMagic); S.PUT(a + 4, SIZE(S.ADDRESS)); S.PUT(a + 8, Fingerprint()); S.PUT(a + 12, l);
		S.MOVE(S.ADR(self[0]), a + 16, 2 * l);
		len := 16 + 2 * l
	END HelloFrame;

	PROCEDURE Accept* (IN b: ARRAY OF BYTE; len: INTEGER; OUT peer: ARRAY OF CHAR; OUT width: INTEGER): BOOLEAN;
	(** Сверка рукопожатия: TRUE — узел peer (ширина адреса width) с тем же
		отпечатком; FALSE — соединение закрыть (refusedPeers). *)
		VAR a: S.ADDRESS; magic, fp, l: INTEGER;
	BEGIN
		peer := ""; width := 0;
		IF len < 16 THEN INC(refusedPeers); RETURN FALSE END;
		a := S.ADR(b[0]); S.GET(a, magic); S.GET(a + 4, width); S.GET(a + 8, fp); S.GET(a + 12, l);
		IF (magic # helloMagic) OR (l < 1) OR (l >= nameLen) OR (16 + 2 * l > len) THEN INC(refusedPeers); RETURN FALSE END;
		GetName(a + 16, 2 * l, peer);
		IF (fp # Fingerprint()) & ~(mutNoHelloCheck IN mutations) THEN INC(refusedPeers); RETURN FALSE END;
		RETURN TRUE
	END Accept;

	(* --- состав и переезд ------------------------------------------------------------- *)

	PROCEDURE Join* (IN name: ARRAY OF CHAR; w: Wire);
	(** Узел name с проводом w; состав — только он сам. Ставит модуль
		маршрутизатором ActorVGrain. Пред: name # "", короче nameLen — 20. *)
	BEGIN
		ASSERT((name # "") & (LEN(name$) < nameLen), 20);
		self := name$; wire := w; n := 0; me := AddMember(name);
		Recompute;
		IF router = NIL THEN NEW(router) END;
		ActorVGrain.SetRouter(router)
	END Join;

	PROCEDURE Leave*;
	(** Узел выходит из сети: один узел, маршрутизатора нет. *)
	BEGIN
		ActorVGrain.SetRouter(NIL); n := 0; wire := NIL
	END Leave;

	PROCEDURE SetAlive* (IN name: ARRAY OF CHAR; alive: BOOLEAN): BOOLEAN;
	(** Член name (новый — добавляется) жив или нет. Таблица корзин
		пересчитывается; ключи переезжают на Rebalance.
		Пред: узел в сети (Join) — 20. Пост: TRUE — состав изменился. *)
		VAR i: INTEGER;
	BEGIN
		ASSERT(n > 0, 20);
		i := Find(name);
		IF i < 0 THEN i := AddMember(name); m[i].alive := alive
		ELSIF m[i].alive = alive THEN RETURN FALSE
		ELSE m[i].alive := alive
		END;
		IF i = me THEN m[i].alive := TRUE END;
		IF ~(mutStaleRoute IN mutations) THEN Recompute END;
		RETURN TRUE
	END SetAlive;

	PROCEDURE AddKey (key: LONGINT; VAR c: INTEGER);
		VAR nk: Keys; i: INTEGER;
	BEGIN
		IF c = LEN(keys) THEN NEW(nk, 2 * c); FOR i := 0 TO c - 1 DO nk[i] := keys[i] END; keys := nk END;
		keys[c] := key; INC(c)
	END AddKey;

	PROCEDURE Collect (k: ActorVGrain.Kind; OUT c: INTEGER);
	(* ключи вида k, корзина которых не у этого узла: в keys[0 .. c-1] *)
		VAR pos: INTEGER; key: LONGINT;
	BEGIN
		c := 0;
		pos := 0; WHILE ActorVGrain.NextActive(k, pos, key) DO IF ~Here(key) THEN AddKey(key, c) END END;
		pos := 0;	(* поднятый ключ попадёт и сюда: второй TakeOut снимка уже не найдёт *)
		WHILE ActorVGrain.NextStored(k, pos, key) DO IF ~Here(key) THEN AddKey(key, c) END END
	END Collect;

	PROCEDURE Rebalance* (): INTEGER;
	(** После смены состава: таблица корзин пересчитывается, ключи этого
		узла, ушедшие к другим членам, выгружаются, их снимки уходят новому
		владельцу кадрами снимков (диапазоны ключей — копией байтов).
		Пред: не из обработчика — 20. Пост: ключей отдано. *)
		VAR i, c, j, len, ver, ki, kx, moved, pos: INTEGER; k: ActorVGrain.Kind; okw: BOOLEAN; key: LONGINT;
	BEGIN
		ASSERT(~ActorV.Running(), 20);
		IF ~(mutStaleRoute IN mutations) THEN Recompute END;
		INC(rebalances); moved := 0;
		okw := ActorVGrain.Flush();	(* сначала данные: пачка журнала *)
		FOR i := 1 TO ActorVGrain.KindCount() DO
			k := ActorVGrain.KindAt(i);
			Collect(k, c);
			FOR j := 0 TO c - 1 DO
				IF ActorVGrain.TakeOut(k, keys[j], snap^, len, ver) & ~(mutNoMove IN mutations) THEN
					ki := owner[Bucket(keys[j])] MOD 256;
					Ensure(m[ki].s); m[ki].s.kindOf := snapshots;
					Room(ki, m[ki].s, recHead + len + recHead + 4 + 512 + 8);
					kx := KindIdx(m[ki].s, k);	(* словарь — до байтов записи: он пишется на место p.n *)
					IF len > 0 THEN S.MOVE(S.ADR(snap[0]), S.ADR(m[ki].s.b[m[ki].s.n + recHead]), len) END;
					PutRec(m[ki].s, keys[j], kx * 65536 + ver, len);
					INC(m[ki].s.count); INC(movedOut); INC(moved)
				END
			END
		END;
		IF (ActorVRemind.store # NIL) & ~(mutNoRemindMove IN mutations) THEN
			okw := ActorVRemind.Flush();	(* правки по разобранным письмам — до переезда *)
			FOR i := 1 TO ActorVGrain.KindCount() DO
				k := ActorVGrain.KindAt(i);
				c := 0; pos := 0;
				WHILE ActorVRemind.NextKey(k, pos, key) DO IF ~Here(key) THEN AddKey(key, c) END END;
				FOR j := 0 TO c - 1 DO
					IF ActorVRemind.TakeOut(k, keys[j], rbuf^, len) THEN
						ki := owner[Bucket(keys[j])] MOD 256;
						Ensure(m[ki].r); m[ki].r.kindOf := reminders;
						Room(ki, m[ki].r, recHead + len + recHead + 4 + 512 + 8);
						kx := KindIdx(m[ki].r, k);
						IF len > 0 THEN S.MOVE(S.ADR(rbuf[0]), S.ADR(m[ki].r.b[m[ki].r.n + recHead]), len) END;
						PutRec(m[ki].r, keys[j], kx * 65536, len);
						INC(m[ki].r.count); INC(remindOut)
					END
				END
			END
		END;
		FOR j := 0 TO n - 1 DO
			IF (m[j].s.b # NIL) & (m[j].s.count > 0) THEN okw := Ship(j, m[j].s) END;
			IF (m[j].r.b # NIL) & (m[j].r.count > 0) THEN okw := Ship(j, m[j].r) END
		END;
		RETURN moved
	END Rebalance;

	PROCEDURE Init;
		VAR i: INTEGER;
	BEGIN
		n := 0; me := 0;
		FOR i := 0 TO buckets - 1 DO owner[i] := 0 END;
		rscr := Os.hook.Map(3 * ActorV.maxMsg + 4096);
		ASSERT(rscr # 0, 100);
		rup := rscr + (ActorV.maxMsg + 15) DIV 16 * 16; rdown := rup + (ActorV.maxMsg + 15) DIV 16 * 16;
		nUp := 0; nDown := 0;
		NEW(snap, 1000000H); NEW(rbuf, ActorVRemind.maxPerActor * 24); NEW(keys, 1024);
		msgBase := Kernel.TypeOf(startedSample).base[0]
	END Init;

BEGIN
	Init
END ActorVNet.

MODULE Actor_devVStream;
(** Тесты потоков ActorVStream (П4 раздела 5а, ADR 0056): раздача, подписка
	и отписка по Id, подписчики сверх inline — в хранилище, надёжный поток на
	журнале (позиции, догоняние, повторы, подъём), лёгкий поток, поток у
	владельца корзины (ActorVNet, один процесс играет оба узла). SYSTEM — для
	переменной среды VSTREAM_MUT (порча ActorVStream.mutations) и провода-ловушки. *)

	IMPORT SYSTEM, Kernel, Console, Strings, Libc := LinLibc,
		ActorV, VG := ActorVGrain, VN := ActorVNet, VS := ActorVStream, UnitAssert;

	CONST maxCap = 16;

	TYPE
		Tk = RECORD (VS.Event) v, pad: INTEGER END;

		Sb = RECORD (VG.State)
			cur: VS.Cursor;
			n, sum, dups, pad: INTEGER;
			pos: ARRAY 16 OF LONGINT
		END;
		GetSb = RECORD (ActorV.Visitor) s: Sb END;

		Batch = POINTER TO ARRAY OF BYTE;
		MemLog = POINTER TO RECORD (VG.Log)
			b: ARRAY 256 OF Batch; len: ARRAY 256 OF INTEGER; n, base: INTEGER
		END;

		Cap = POINTER TO RECORD (VN.Wire)
			n: INTEGER;
			to: ARRAY maxCap OF VN.Name;
			len: ARRAY maxCap OF INTEGER;
			b: ARRAY maxCap OF POINTER TO ARRAY OF BYTE
		END;

	VAR
		rel, light, subs: VG.Kind; st: VG.MemStore; ml: MemLog; cap: Cap;
		sample: Sb; noTemp: VG.NoTemp; nextKey: LONGINT; nextNs: INTEGER;

	PROCEDURE (VAR s: Sb) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
	BEGIN
		WITH m: Tk DO
			IF VS.Accept(s.cur, m) THEN
				IF s.n < LEN(s.pos) THEN s.pos[s.n] := m.pos END;
				INC(s.n); INC(s.sum, m.v)
			ELSE INC(s.dups)
			END
		ELSE
		END
	END Handle;

	PROCEDURE (VAR v: GetSb) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN v.s := s(Sb) END Do;

	PROCEDURE (l: MemLog) Append (IN b: ARRAY OF BYTE; len: INTEGER; OUT seq: LONGINT): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF l.n = LEN(l.b) THEN RETURN FALSE END;
		NEW(l.b[l.n], len); FOR i := 0 TO len - 1 DO l.b[l.n][i] := b[i] END; l.len[l.n] := len;
		INC(l.n); seq := l.n;
		RETURN TRUE
	END Append;

	PROCEDURE (l: MemLog) Read (r: VG.LogReader): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := l.base;
		WHILE (i < l.n) & r.Batch(i + 1, l.b[i]^, l.len[i]) DO INC(i) END;
		RETURN TRUE
	END Read;

	PROCEDURE (l: MemLog) Trim (upto: LONGINT): BOOLEAN;
	BEGIN
		IF upto > l.base THEN l.base := SHORT(upto) END;
		RETURN TRUE
	END Trim;

	PROCEDURE (c: Cap) Send (IN to: ARRAY OF CHAR; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF c.n = maxCap THEN RETURN FALSE END;
		i := c.n; INC(c.n);
		c.to[i] := to$; c.len[i] := len;
		IF (c.b[i] = NIL) OR (LEN(c.b[i]) < len) THEN NEW(c.b[i], len) END;
		SYSTEM.MOVE(SYSTEM.ADR(b[0]), SYSTEM.ADR(c.b[i][0]), len);
		RETURN TRUE
	END Send;

	(* --- помощники ------------------------------------------------------------------ *)

	PROCEDURE EnvMut (): SET;
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		s := "VSTREAM_MUT";
		p := Libc.getenv(SYSTEM.VAL(Libc.PtrSTR, SYSTEM.ADR(s)));
		IF p = NIL THEN RETURN {} END;
		n := 0; i := 0;
		WHILE (p[i] >= "0") & (p[i] <= "9") DO n := n * 10 + ORD(p[i]) - ORD("0"); INC(i) END;
		IF i = 0 THEN RETURN {} END;
		RETURN {n}
	END EnvMut;

	PROCEDURE Drain;
		VAR n: INTEGER;
	BEGIN
		REPEAT n := ActorV.Run(-1) UNTIL ActorV.Ready() = 0
	END Drain;

	PROCEDURE Pass;
	(* проход узла: письма, затем пачка в журнал *)
	BEGIN
		Drain; UnitAssert.True(VG.Flush(), "Flush")
	END Pass;

	PROCEDURE NewStream (k: VG.Kind; OUT id: VG.Id);
		VAR ns: ARRAY 16 OF CHAR;
	BEGIN
		INC(nextNs); Strings.IntToString(nextNs, ns);
		VS.StreamId(k, "test", ns, id)
	END NewStream;

	PROCEDURE NewSub (OUT id: VG.Id);
	BEGIN
		INC(nextKey); VG.IdOf(subs, nextKey, id)
	END NewSub;

	PROCEDURE Pub (IN s: VG.Id; v: INTEGER);
		VAR e: Tk;
	BEGIN
		e.v := v; UnitAssert.True(VS.Publish(s, e), "Publish")
	END Pub;

	PROCEDURE SubOf (IN id: VG.Id; OUT s: Sb);
		VAR g: GetSb;
	BEGIN
		IF ~VG.With(id, g) THEN g.s.n := 0; g.s.sum := 0; g.s.dups := 0 END;
		s := g.s
	END SubOf;

	PROCEDURE Setup*;
		VAR res: INTEGER;
	BEGIN
		Drain;
		VS.mutations := EnvMut();
		IF rel = NIL THEN
			st := VG.NewMemStore(); NEW(ml); NEW(cap);
			VS.NewKind("vsrel", st, rel, res); ASSERT(res = VG.ok, 100);
			VS.NewKind("vslight", NIL, light, res); ASSERT(res = VG.ok, 101);
			VG.RegisterKind("vssub", sample, noTemp, NIL, subs, res); ASSERT(res = VG.ok, 102);
			VG.SetIdle(rel, 0); VG.SetIdle(light, 0); VG.SetIdle(subs, 0);
			nextKey := 7000
		END;
		VG.SetLog(ml)
	END Setup;

	PROCEDURE Teardown*;
		VAR ok: BOOLEAN;
	BEGIN
		Drain; ok := VG.Flush(); VN.Leave; VS.mutations := {}
	END Teardown;

	(* --- тесты ---------------------------------------------------------------------- *)

	PROCEDURE FanOut (k: VG.Kind);
		VAR s: VG.Id; a: ARRAY 3 OF VG.Id; i, j: INTEGER; sb: Sb;
	BEGIN
		NewStream(k, s);
		FOR i := 0 TO 2 DO NewSub(a[i]); UnitAssert.True(VS.Subscribe(s, a[i], 0), "Subscribe") END;
		Pass;
		FOR i := 1 TO 5 DO Pub(s, i) END;
		Pass;
		FOR i := 0 TO 2 DO
			SubOf(a[i], sb);
			UnitAssert.EqualInt(5, sb.n, "каждому подписчику — все события");
			UnitAssert.EqualInt(15, sb.sum, "в порядке и целые");
			UnitAssert.True((sb.cur.stream.key = s.key) & (sb.cur.stream.kind = s.kind), "адрес потока в событии");
			FOR j := 1 TO 4 DO UnitAssert.True(sb.pos[j] > sb.pos[j - 1], "позиции растут") END
		END
	END FanOut;

	PROCEDURE TestFanOutReliable*;
	BEGIN
		FanOut(rel)
	END TestFanOutReliable;

	PROCEDURE TestLightStreamCounterNoCatchUp*;
		VAR s, a, b: VG.Id; sb: Sb; i: INTEGER;
	BEGIN
		FanOut(light);
		NewStream(light, s); NewSub(a);
		UnitAssert.True(VS.Subscribe(s, a, 0), "Subscribe"); Pass;
		FOR i := 1 TO 3 DO Pub(s, i) END; Pass;
		SubOf(a, sb);
		UnitAssert.True((sb.pos[0] = 1) & (sb.pos[1] = 2) & (sb.pos[2] = 3), "лёгкий поток: позиции — счётчик");
		NewSub(b); UnitAssert.True(VS.Subscribe(s, b, 1), "Subscribe с from"); Pass;
		SubOf(b, sb);
		UnitAssert.EqualInt(0, sb.n, "лёгкий поток не догоняет")
	END TestLightStreamCounterNoCatchUp;

	PROCEDURE TestUnsubscribeById*;
		VAR s, a, b: VG.Id; sa, sb: Sb;
	BEGIN
		NewStream(rel, s); NewSub(a); NewSub(b);
		UnitAssert.True(VS.Subscribe(s, a, 0) & VS.Subscribe(s, b, 0), "подписки"); Pass;
		Pub(s, 1); Pass;
		UnitAssert.True(VS.Unsubscribe(s, a), "Unsubscribe"); Pass;
		Pub(s, 2); Pass;
		SubOf(a, sa); SubOf(b, sb);
		UnitAssert.EqualInt(1, sa.n, "отписанный — только до отписки");
		UnitAssert.EqualInt(2, sb.n, "второй — оба")
	END TestUnsubscribeById;

	PROCEDURE TestOverflowSubscribersInStore*;
		VAR s: VG.Id; a: ARRAY 20 OF VG.Id; i, got: INTEGER; sb: Sb; n, last, pub: LONGINT;
	BEGIN
		NewStream(rel, s);
		FOR i := 0 TO 19 DO NewSub(a[i]); UnitAssert.True(VS.Subscribe(s, a[i], 0), "Subscribe") END;
		Pass; Pub(s, 7); Pass;
		got := 0; FOR i := 0 TO 19 DO SubOf(a[i], sb); IF sb.n = 1 THEN INC(got) END END;
		UnitAssert.EqualInt(20, got, "все 20: 8 в состоянии и 12 на странице хранилища");
		UnitAssert.True(VS.Info(s, n, last, pub), "поток поднят");
		UnitAssert.EqualInt(20, SHORT(n), "подписчиков 20")
	END TestOverflowSubscribersInStore;

	PROCEDURE TestCatchUpFromJournal*;
	(* три события в трёх записях журнала; новый подписчик с позиции второго
	   получает второе и третье, затем новое *)
		VAR s, a, b: VG.Id; sa, sb: Sb; i: INTEGER;
	BEGIN
		NewStream(rel, s); NewSub(a);
		UnitAssert.True(VS.Subscribe(s, a, 0), "A"); Pass;
		FOR i := 1 TO 3 DO Pub(s, i); Pass END;
		SubOf(a, sa); UnitAssert.EqualInt(3, sa.n, "A получил три");
		NewSub(b); UnitAssert.True(VS.Subscribe(s, b, sa.pos[1]), "B с позиции второго"); Pass;
		SubOf(b, sb);
		UnitAssert.EqualInt(2, sb.n, "B догнал два события из журнала");
		UnitAssert.EqualInt(5, sb.sum, "второе и третье");
		UnitAssert.True((sb.pos[0] = sa.pos[1]) & (sb.pos[1] = sa.pos[2]), "позиции догоняния = живые позиции");
		Pub(s, 4); Pass; SubOf(b, sb);
		UnitAssert.EqualInt(3, sb.n, "затем — новое")
	END TestCatchUpFromJournal;

	PROCEDURE TestCatchUpIncludesUnflushed*;
	(* событие ещё в несброшенной пачке: догоняние находит его там *)
		VAR s, a, b: VG.Id; sa, sb: Sb;
	BEGIN
		NewStream(rel, s); NewSub(a);
		UnitAssert.True(VS.Subscribe(s, a, 0), "A"); Pass;
		Pub(s, 10); Drain;	(* без Flush *)
		SubOf(a, sa); UnitAssert.EqualInt(1, sa.n, "A получил");
		NewSub(b); UnitAssert.True(VS.Subscribe(s, b, sa.pos[0]), "B"); Drain;
		SubOf(b, sb);
		UnitAssert.EqualInt(1, sb.n, "B догнал событие из несброшенной пачки");
		UnitAssert.EqualInt(10, sb.sum, "то самое");
		Pass
	END TestCatchUpIncludesUnflushed;

	PROCEDURE TestDuplicatesDropped*;
	(* подписчик возобновляет с позиции, которую уже прошёл: повторы отсекаются *)
		VAR s, a: VG.Id; sa: Sb; i: INTEGER;
	BEGIN
		NewStream(rel, s); NewSub(a);
		UnitAssert.True(VS.Subscribe(s, a, 0), "A"); Pass;
		FOR i := 1 TO 3 DO Pub(s, i); Pass END;
		SubOf(a, sa);
		UnitAssert.True(VS.Subscribe(s, a, sa.pos[0]), "A ещё раз с первой позиции"); Pass;
		SubOf(a, sa);
		UnitAssert.EqualInt(3, sa.n, "новых нет");
		UnitAssert.EqualInt(3, sa.dups, "три повтора отброшены");
		UnitAssert.EqualInt(3, SHORT(sa.cur.dups), "и посчитаны в Cursor");
		Pub(s, 4); Pass; SubOf(a, sa);
		UnitAssert.EqualInt(4, sa.n, "подписчик один, не два")
	END TestDuplicatesDropped;

	PROCEDURE TestRecoverKeepsPositions*;
	(* падение процесса (Abandon) и подъём из журнала: поток восстанавливает
	   подписчиков и номера; новое событие и догоняние совпадают с живыми *)
		VAR s, a, c: VG.Id; sa, sc: Sb; res: INTEGER; p1, p2, p3: LONGINT;
	BEGIN
		NewStream(rel, s); NewSub(a);
		UnitAssert.True(VS.Subscribe(s, a, 0), "A"); Pass;
		Pub(s, 1); Pass; Pub(s, 2); Pass;
		SubOf(a, sa); p1 := sa.pos[0]; p2 := sa.pos[1];
		Drain; VG.Abandon; VG.Recover(res); UnitAssert.EqualInt(VG.ok, res, "Recover");
		Drain;
		SubOf(a, sa); UnitAssert.EqualInt(2, sa.n, "на проигрыше подписчику ничего не ушло");
		Pub(s, 3); Pass;
		SubOf(a, sa); UnitAssert.EqualInt(3, sa.n, "подписка пережила подъём");
		p3 := sa.pos[2]; UnitAssert.True(p3 > p2, "позиция после подъёма больше");
		NewSub(c); UnitAssert.True(VS.Subscribe(s, c, p1), "C с первой позиции"); Pass;
		SubOf(c, sc);
		UnitAssert.EqualInt(3, sc.n, "C догнал три");
		UnitAssert.True((sc.pos[0] = p1) & (sc.pos[1] = p2) & (sc.pos[2] = p3), "позиции журнала = живые позиции")
	END TestRecoverKeepsPositions;

	PROCEDURE TestStreamIdNamespaces*;
		VAR a, b, c: VG.Id;
	BEGIN
		VS.StreamId(rel, "orders", "42", a); VS.StreamId(rel, "orders", "42", b); VS.StreamId(rel, "users", "42", c);
		UnitAssert.True(a.key = b.key, "тот же поток — тот же ключ");
		UnitAssert.True(a.key # c.key, "пространство входит в ключ");
		UnitAssert.EqualInt(rel.id, a.kind, "вид потока")
	END TestStreamIdNamespaces;

	PROCEDURE TestNoAllocationsLight*;
		VAR s: VG.Id; a: ARRAY 4 OF VG.Id; i: INTEGER; a0, a1: LONGINT; sb: Sb;
	BEGIN
		NewStream(light, s);
		FOR i := 0 TO 3 DO NewSub(a[i]); UnitAssert.True(VS.Subscribe(s, a[i], 0), "Subscribe") END;
		FOR i := 1 TO 200 DO Pub(s, 1) END; Drain;
		a0 := Kernel.AllocCount();
		FOR i := 1 TO 10000 DO Pub(s, 1); IF i MOD 100 = 0 THEN Drain END END;
		Drain; a1 := Kernel.AllocCount();
		SubOf(a[3], sb);
		UnitAssert.EqualInt(10200, sb.n, "все события");
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "ноль выделений на 10 000 событий и 40 000 копий")
	END TestNoAllocationsLight;

	PROCEDURE KeyOn (IN node: ARRAY OF CHAR; from: LONGINT): LONGINT;
		VAR o: VN.Name;
	BEGIN
		LOOP VN.OwnerOf(from, o); IF o = node THEN RETURN from END; INC(from) END
	END KeyOn;

	PROCEDURE Be (IN me, other: ARRAY OF CHAR);
		VAR ch: BOOLEAN;
	BEGIN
		VN.Leave; VN.Join(me, cap); ch := VN.SetAlive(other, TRUE); ch := VN.Rebalance() >= 0;
		cap.n := 0
	END Be;

	PROCEDURE TestStreamLivesAtBucketOwner*;
	(* узел A: подписка и событие потоку, чей ключ у B, — кадром на B; на B
	   поток поднимается и раздаёт подписчику на A — кадром на A *)
		VAR s, a: VG.Id; sb: Sb; f: INTEGER; key: LONGINT;
	BEGIN
		VG.SetLog(NIL);	(* сеть — с лёгким потоком: журнала у «двух узлов» одного процесса нет *)
		Be("A", "B");
		key := KeyOn("B", 900000); VG.IdOf(light, key, s);
		key := KeyOn("A", 910000); VG.IdOf(subs, key, a);
		UnitAssert.True(VS.Subscribe(s, a, 0), "Subscribe с A"); Pub(s, 5); Drain;
		UnitAssert.True(~VG.Active(s), "на A поток не поднят");
		f := VN.Flush(); UnitAssert.EqualInt(1, cap.n, "кадр владельцу");
		UnitAssert.True(cap.to[0] = "B", "владелец — B");
		Be("B", "A"); VN.Deliver(cap.b[0]^, 0, cap.len[0]); cap.n := 0; Drain;
		UnitAssert.True(VG.Active(s), "поток поднят на B");
		f := VN.Flush(); UnitAssert.EqualInt(1, cap.n, "копия подписчику — кадром на A");
		UnitAssert.True(cap.to[0] = "A", "подписчик на A");
		Be("A", "B"); VN.Deliver(cap.b[0]^, 0, cap.len[0]); Drain;
		SubOf(a, sb);
		UnitAssert.EqualInt(1, sb.n, "подписчик на A получил событие");
		UnitAssert.EqualInt(5, sb.sum, "целым");
		UnitAssert.True(sb.cur.stream.key = s.key, "с адресом потока");
		VN.Leave; VG.SetLog(ml)
	END TestStreamLivesAtBucketOwner;

	(* --- замер ---------------------------------------------------------------------- *)

	PROCEDURE PerSec (IN key: ARRAY OF CHAR; t0: LONGINT; n: INTEGER);
		VAR s: ARRAY 32 OF CHAR; dt: LONGINT;
	BEGIN
		dt := Kernel.Time() - t0; IF dt = 0 THEN dt := 1 END;
		Strings.IntToString(n * 1000 DIV dt, s); Console.WriteStr(" "); Console.WriteStr(key);
		Console.WriteStr("PerSec="); Console.WriteStr(s)
	END PerSec;

	PROCEDURE Bench*;
	(** Замер: событий в секунду через лёгкий и надёжный поток (журнал в
		памяти, Flush каждые 1000) на 4 подписчика; догоняние 10 000 событий. *)
		CONST n = 200000;
		VAR s, r: VG.Id; a: ARRAY 4 OF VG.Id; b: VG.Id; i: INTEGER; t0, a0: LONGINT; sa: ARRAY 32 OF CHAR; sb: Sb; ok: BOOLEAN;
	BEGIN
		Setup;
		Console.WriteStr("VSTREAM bench");
		NewStream(light, s); NewStream(rel, r);
		FOR i := 0 TO 3 DO NewSub(a[i]); ok := VS.Subscribe(s, a[i], 0) & VS.Subscribe(r, a[i], 0) END; Pass;
		a0 := Kernel.AllocCount();
		t0 := Kernel.Time(); FOR i := 1 TO n DO Pub(s, 1); IF i MOD 1000 = 0 THEN Drain END END; Drain; PerSec("light4", t0, n);
		Strings.IntToString(Kernel.AllocCount() - a0, sa); Console.WriteStr(" lightAllocs="); Console.WriteStr(sa);
		ml.base := ml.n;
		t0 := Kernel.Time(); FOR i := 1 TO 50000 DO Pub(r, 1); IF i MOD 1000 = 0 THEN Pass END END; Pass; PerSec("reliable4", t0, 50000);
		NewSub(b); ok := VS.Subscribe(r, b, 1); t0 := Kernel.Time(); Pass; PerSec("catchUp", t0, 50000);
		SubOf(b, sb); Strings.IntToString(sb.n, sa); Console.WriteStr(" caught="); Console.WriteStr(sa);
		Console.WriteLn
	END Bench;

END Actor_devVStream.

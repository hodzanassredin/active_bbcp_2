MODULE Actor_devSeq;
(** Тесты последовательностей ActorSeq (П1 раздела 5а, ADR 0053). SYSTEM —
	только чтобы прочитать переменную среды SEQ_MUT (порча
	ActorSeq.mutations). Bench — замер, не тест. *)

	IMPORT SYSTEM, Kernel, Console, Strings, Libc := LinLibc, ActorV, VG := ActorVGrain, Seq := ActorSeq, UnitAssert;

	TYPE
		Pair = RECORD (Seq.Item) a, b: INTEGER END;	(* выход Map: другой тип *)
		Rec = RECORD (Seq.Item) x, pad: INTEGER END;
		WithPtr = RECORD (Seq.Item) p: ANYPTR END;

		Even = RECORD (Seq.Pred) calls: INTEGER END;
		Square = RECORD (Seq.Mapper) END;
		Sum = RECORD (Seq.Folder) s: LONGINT END;
		RecX = RECORD (Seq.Mapper) END;

		Acc = RECORD (VG.State) n, sum: INTEGER END;
		Tmp = RECORD (VG.Temp) END;
		Add = RECORD (ActorV.Msg) x: INTEGER END;
		Other = RECORD (ActorV.Msg) y: INTEGER END;

		Batch = POINTER TO ARRAY OF BYTE;
		MemLog = POINTER TO RECORD (VG.Log)
			b: ARRAY 64 OF Batch; len: ARRAY 64 OF INTEGER; n, base: INTEGER
		END;

	VAR
		acc: VG.Kind; st: VG.MemStore; ml: MemLog; sample: Acc; tmp: Tmp; nextKey: LONGINT;

	PROCEDURE (VAR p: Even) Test (IN x: Seq.Item): BOOLEAN;
	BEGIN
		INC(p.calls);
		RETURN ~ODD(x(Seq.Int).v)
	END Test;

	PROCEDURE (VAR f: Square) Map (IN x: Seq.Item; VAR y: Seq.Item);
		VAR v: INTEGER;
	BEGIN
		v := SHORT(x(Seq.Int).v);
		WITH y: Pair DO y.a := v; y.b := v * v END
	END Map;

	PROCEDURE (VAR f: RecX) Map (IN x: Seq.Item; VAR y: Seq.Item);
	BEGIN
		y(Seq.Int).v := x(Rec).x
	END Map;

	PROCEDURE (VAR f: Sum) Add (IN x: Seq.Item);
	BEGIN
		f.s := f.s + x(Seq.Int).v
	END Add;

	PROCEDURE (VAR s: Acc) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
	BEGIN
		WITH m: Add DO INC(s.n); INC(s.sum, m.x) ELSE END
	END Handle;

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

	PROCEDURE EnvMut (): SET;
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		s := "SEQ_MUT";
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
		n := ActorV.Run(-1)
	END Drain;

	PROCEDURE Setup*;
		VAR res: INTEGER;
	BEGIN
		Seq.mutations := EnvMut();
		IF acc = NIL THEN
			st := VG.NewMemStore();
			VG.RegisterKind("seqacc", sample, tmp, st, acc, res); ASSERT(res = VG.ok, 100);
			NEW(ml); VG.SetLog(ml); nextKey := 5000
		END
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		Seq.mutations := {}
	END Teardown;

	(* --- тесты ------------------------------------------------------------------- *)

	PROCEDURE TestFilterMapTakeIsLazy*;
	(* бесконечный (почти) Range: чётные, квадрат в другой тип, первые 5;
	   источник читается ровно до пятого чётного *)
		VAR r: Seq.Range; s: Seq.Seq; e: Even; f: Square; i: Seq.Int; p, out: Pair; n: INTEGER;
	BEGIN
		Seq.SetRange(r, 1, MAX(LONGINT), 1);
		Seq.From(s, r, i); Seq.Filter(s, e); Seq.Map(s, f, i, p); Seq.Take(s, 5);
		UnitAssert.EqualInt(Seq.ok, s.res, "сборка");
		n := 0;
		WHILE s.Next(out) DO INC(n); UnitAssert.EqualInt(2 * n, out.a, "чётное"); UnitAssert.EqualInt(4 * n * n, out.b, "квадрат") END;
		UnitAssert.EqualInt(5, n, "пять элементов");
		UnitAssert.EqualInt(10, SHORT(s.pulled), "источник прочитан до 10, не дальше");
		UnitAssert.EqualInt(10, e.calls, "условие — на каждый прочитанный")
	END TestFilterMapTakeIsLazy;

	PROCEDURE TestTypesCheckedAtBuild*;
		VAR r: Seq.Range; s: Seq.Seq; f: Square; i: Seq.Int; p: Pair; rec: Rec;
	BEGIN
		Seq.SetRange(r, 1, 10, 1);
		Seq.From(s, r, i); Seq.Map(s, f, rec, p);
		UnitAssert.EqualInt(Seq.badType, s.res, "вход Map не того типа — отказ при сборке");
		UnitAssert.True(~s.Next(p), "после отказа — пусто");
		Seq.SetRange(r, 1, 10, 1);
		Seq.From(s, r, i);
		UnitAssert.True(~s.Next(p), "Next в запись не того типа — FALSE");
		UnitAssert.EqualInt(Seq.badType, s.res, "и res = badType")
	END TestTypesCheckedAtBuild;

	PROCEDURE TestPointerRejected*;
		VAR r: Seq.Range; s: Seq.Seq; w: WithPtr; i: Seq.Int; f: Square;
	BEGIN
		Seq.SetRange(r, 1, 10, 1);
		Seq.From(s, r, w);
		UnitAssert.EqualInt(Seq.hasPointers, s.res, "буфер с указателем — отказ");
		Seq.From(s, r, i); Seq.Map(s, f, i, w);
		UnitAssert.EqualInt(Seq.hasPointers, s.res, "выход Map с указателем — отказ")
	END TestPointerRejected;

	PROCEDURE TestSkipTake*;
		VAR r: Seq.Range; s: Seq.Seq; i: Seq.Int; n: INTEGER;
	BEGIN
		Seq.SetRange(r, 1, 10, 1);
		Seq.From(s, r, i); Seq.Skip(s, 3); Seq.Take(s, 4);
		n := 0;
		WHILE s.Next(i) DO INC(n); UnitAssert.EqualInt(3 + n, SHORT(i.v), "4, 5, 6, 7") END;
		UnitAssert.EqualInt(4, n, "четыре");
		Seq.SetRange(r, 10, 1, -3);
		Seq.From(s, r, i);
		UnitAssert.EqualInt(4, SHORT(Seq.Count(s, i)), "10, 7, 4, 1")
	END TestSkipTake;

	PROCEDURE TestConcatArrayAndNested*;
	(* массив записей, затем вложенная цепочка (Range через Skip) *)
		VAR a: ARRAY 3 OF Rec; arr: Seq.Array; inner, s: Seq.Seq; r: Seq.Range; i, ib: Seq.Int; rx: RecX; x: Rec;
			outer: Seq.Seq; want: ARRAY 6 OF INTEGER; n: INTEGER;
	BEGIN
		a[0].x := 7; a[1].x := 8; a[2].x := 9;
		Seq.Over(arr, a[0], 3);
		Seq.SetRange(r, 1, 5, 1);
		Seq.From(inner, r, ib); Seq.Skip(inner, 2);	(* 3, 4, 5 *)
		Seq.From(s, arr, x); Seq.Map(s, rx, x, i);	(* 7, 8, 9 *)
		Seq.From(outer, s, i); Seq.Concat(outer, inner);
		UnitAssert.EqualInt(Seq.ok, outer.res, "сборка");
		want[0] := 7; want[1] := 8; want[2] := 9; want[3] := 3; want[4] := 4; want[5] := 5;
		n := 0;
		WHILE outer.Next(i) DO
			IF n < 6 THEN UnitAssert.EqualInt(want[n], SHORT(i.v), "порядок") END;
			INC(n)
		END;
		UnitAssert.EqualInt(6, n, "оба источника");
		Seq.Concat(outer, inner);
		UnitAssert.EqualInt(Seq.ok, outer.res, "Concat до звеньев — можно");
		Seq.Take(outer, 1); Seq.Concat(outer, inner);
		UnitAssert.EqualInt(Seq.badOrder, outer.res, "Concat после звена — отказ")
	END TestConcatArrayAndNested;

	PROCEDURE TestFold*;
		VAR r: Seq.Range; s: Seq.Seq; i: Seq.Int; sum: Sum; e: Even;
	BEGIN
		Seq.SetRange(r, 1, 100, 1);
		Seq.From(s, r, i); Seq.Filter(s, e);
		UnitAssert.EqualInt(50, SHORT(Seq.Fold(s, sum, i)), "50 чётных");
		UnitAssert.EqualInt(2550, SHORT(sum.s), "сумма чётных до 100")
	END TestFold;

	PROCEDURE TestKeysOfKind*;
	(* ключи вида: поднятые и выгруженные в хранилище, каждый один раз *)
		VAR id: VG.Id; m: Add; k, k2: Seq.Keys; s: Seq.Seq; i: Seq.Int; j, n, found: INTEGER; ok: BOOLEAN;
			seen: ARRAY 10 OF BOOLEAN;
	BEGIN
		FOR j := 0 TO 9 DO
			seen[j] := FALSE; VG.IdOf(acc, nextKey + j, id); m.x := j; ok := VG.Tell(id, m)
		END;
		Drain;
		FOR j := 0 TO 4 DO VG.IdOf(acc, nextKey + j, id); ok := VG.Passivate(id) END;
		Drain;
		Seq.OverKind(k, acc); Seq.OverActive(k2, acc); Seq.From(s, k, i); Seq.Concat(s, k2); Seq.Take(s, 100);
		n := 0; found := 0;
		WHILE s.Next(i) DO
			IF (i.v >= nextKey) & (i.v < nextKey + 10) THEN	(* ключи прошлых тестов не считаются *)
				INC(n); IF ~seen[i.v - nextKey] THEN seen[i.v - nextKey] := TRUE; INC(found) END
			END
		END;
		UnitAssert.EqualInt(10, found, "все десять ключей: пять выгруженных и пять поднятых");
		UnitAssert.EqualInt(10, n, "без повторов");
		Seq.OverStore(k, st, st.TypeNo("seqacc")); Seq.From(s, k, i); Seq.Take(s, 100);
		n := 0; WHILE s.Next(i) DO IF (i.v >= nextKey) & (i.v < nextKey + 10) THEN INC(n) END END;
		UnitAssert.EqualInt(5, n, "в хранилище — пять выгруженных");
		INC(nextKey, 10)
	END TestKeysOfKind;

	PROCEDURE TestJournalFromMarker*;
	(* три записи журнала по два письма; чтение после записи 1 — письма записей 2 и 3 *)
		VAR id: VG.Id; m: Add; j: Seq.Journal; s: Seq.Seq; l: Seq.Letter; pass, n, sum: INTEGER; ok: BOOLEAN;
			first: LONGINT; rec: Other;
	BEGIN
		VG.IdOf(acc, nextKey, id); INC(nextKey);
		ok := VG.Flush(); first := VG.lastSeq;
		FOR pass := 1 TO 3 DO
			m.x := pass * 10; ok := VG.Tell(id, m); m.x := pass * 10 + 1; ok := VG.Tell(id, m);
			Drain; UnitAssert.True(VG.Flush(), "Flush")
		END;
		UnitAssert.EqualInt(SHORT(first + 3), SHORT(VG.lastSeq), "три записи");
		Seq.FromLog(j, ml, first + 1); Seq.From(s, j, l);
		n := 0; sum := 0;
		WHILE s.Next(l) DO
			INC(n);
			UnitAssert.True(l.key = id.key, "ключ");
			UnitAssert.EqualInt(acc.id, l.kind, "вид по имени словаря пачки");
			UnitAssert.True(l.seq > first + 1, "запись после маркера");
			UnitAssert.True(Seq.Body(l, m), "тело письма своего типа");
			UnitAssert.True(~Seq.Body(l, rec), "чужой тип не читается");
			INC(sum, m.x)
		END;
		UnitAssert.EqualInt(4, n, "четыре письма");
		UnitAssert.EqualInt(20 + 21 + 30 + 31, sum, "письма записей 2 и 3")
	END TestJournalFromMarker;

	PROCEDURE TestNoAllocations*;
		VAR r: Seq.Range; s: Seq.Seq; e: Even; f: Square; i: Seq.Int; p, out: Pair; k, n: INTEGER; a0, a1: LONGINT;
	BEGIN
		FOR k := 0 TO 1100 DO
			IF k = 100 THEN a0 := Kernel.AllocCount() END;
			Seq.SetRange(r, 1, 1000, 1);
			Seq.From(s, r, i); Seq.Filter(s, e); Seq.Map(s, f, i, p); Seq.Skip(s, 3); Seq.Take(s, 100);
			n := 0; WHILE s.Next(out) DO INC(n) END
		END;
		a1 := Kernel.AllocCount();
		UnitAssert.EqualInt(100, n, "сто");
		UnitAssert.EqualInt(0, SHORT(a1 - a0), "ноль выделений на тысячу цепочек")
	END TestNoAllocations;

	PROCEDURE Ns (IN key: ARRAY OF CHAR; t0: LONGINT; n: INTEGER);
		VAR s: ARRAY 32 OF CHAR; dt: LONGINT;
	BEGIN
		dt := Kernel.Time() - t0; IF dt = 0 THEN dt := 1 END;
		Strings.IntToString(n * 1000 DIV dt, s); Console.WriteStr(" "); Console.WriteStr(key);
		Console.WriteStr("PerSec="); Console.WriteStr(s)
	END Ns;

	PROCEDURE Bench*;
	(** Замер: элементов в секунду для Range, Range→Filter→Map, массив записей. *)
		CONST n = 10000000;
		VAR r: Seq.Range; s: Seq.Seq; e: Even; f: Square; i: Seq.Int; p: Pair; t0, a0: LONGINT; c: LONGINT;
			a: POINTER TO ARRAY OF Rec; arr: Seq.Array; x: Rec; k: INTEGER; sa: ARRAY 32 OF CHAR;
	BEGIN
		Setup;
		NEW(a, 1000000); FOR k := 0 TO LEN(a^) - 1 DO a[k].x := k END;
		Console.WriteStr("SEQ bench"); a0 := Kernel.AllocCount();
		Seq.SetRange(r, 1, n, 1); Seq.From(s, r, i);
		t0 := Kernel.Time(); c := Seq.Count(s, i); Ns("range", t0, n);
		Seq.SetRange(r, 1, n, 1); Seq.From(s, r, i); Seq.Filter(s, e); Seq.Map(s, f, i, p);
		t0 := Kernel.Time(); c := Seq.Count(s, p); Ns("filterMap", t0, n);
		t0 := Kernel.Time();
		FOR k := 1 TO 10 DO Seq.Over(arr, a[0], LEN(a^)); Seq.From(s, arr, x); c := Seq.Count(s, x) END;
		Ns("array", t0, 10 * LEN(a^));
		Strings.IntToString(Kernel.AllocCount() - a0, sa); Console.WriteStr(" allocs="); Console.WriteStr(sa); Console.WriteLn
	END Bench;

END Actor_devSeq.

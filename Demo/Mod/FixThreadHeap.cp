MODULE DemoFixThreadHeap;
(** Б11: NEW и сборка мусора на рабочих нитях ОС (pthread). Куча остаётся одна; нити
	зарегистрированы в ядре (Kernel.AllowThreads, Kernel.RegisterThread), NEW идёт под замком,
	сборка останавливает остальные нити сигналом и просматривает их стеки.

	Do: нитей 2, 4, 8; каждая в цикле делает NEW записей и массивов, держит часть живыми
	(список в локальной переменной, пара свежих записей в аргументах вызова, цепочка кадров рекурсии),
	проверяет у живых контрольную сумму; главная нить тем временем часто зовёт Kernel.Collect и тоже
	держит живой список. Ожидается строка "ok": живые объекты целы, процесс не падает, куча
	не растёт (память после последней сборки и пик Kernel.Used много меньше выделенного).
	Foreign: нить не зарегистрирована, режим включён — трап 124 и выход 3 (как DemoFixForeignNew).
	Bench: NEW в секунду на 0..8 нитях (режим выключен/включён). Pause, PauseOff: пауза Kernel.Collect с 0, 4, 8
	нитями и без режима. Cost: цена горячего NEW на главной нити в режиме без нитей и с включённым режимом.
	На Windows и BSD AllowThreads даёт FALSE, примеры ничего не проверяют. *)

IMPORT S := SYSTEM, Kernel, Log, Dl := LinDl, Libc := LinLibc;

CONST
	maxT = 8;
	keepMax = 300;	(* живых узлов на нить *)
	bigN = 300000;	(* живая куча главной нити для паузы сборки *)
	runBig = 40000;	(* живая куча главной нити в Do: сборка идёт дольше, окно для гонки шире *)

TYPE
	Node = POINTER TO RECORD v, chk: INTEGER; next: Node; pad: ARRAY 6 OF INTEGER END;
	Arr = POINTER TO ARRAY OF INTEGER;
	Cell = POINTER TO RECORD item: Node END;
	Ctl = RECORD
		id, rounds, bad, checks, regd, done, mode: INTEGER;
		allocs: LONGINT
	END;
	PCtl = POINTER [untagged] TO Ctl;
	Start = PROCEDURE [ccall] (arg: S.ADDRESS): S.ADDRESS;
	Create = PROCEDURE [ccall] (VAR th: S.ADDRESS; attr: S.ADDRESS; start: Start; arg: S.ADDRESS): INTEGER;
	Join = PROCEDURE [ccall] (th: S.ADDRESS; ret: S.ADDRESS): INTEGER;
	Usleep = PROCEDURE [ccall] (us: INTEGER): INTEGER;

VAR
	ws: ARRAY maxT OF Ctl;	(* только числа: куча сюда не ссылается *)
	stop: INTEGER;	(* 1 — Bench и Pause просят нити кончить *)
	create: Create; join: Join; usleep: Usleep;
	big: Node;	(* живая куча для Pause *)
	sink: INTEGER;

PROCEDURE Sym (lib: Dl.HANDLE; IN name: ARRAY OF SHORTCHAR): Dl.HANDLE;
	VAR s: ARRAY 64 OF SHORTCHAR;
BEGIN
	s := name$;
	RETURN Dl.dlsym(lib, s)
END Sym;

PROCEDURE Libs;
	VAR lib: Dl.HANDLE; name: ARRAY 16 OF SHORTCHAR;
BEGIN
	name := "libc.so.6";
	lib := Dl.dlopen(name, Dl.RTLD_NOW);
	create := S.VAL(Create, Sym(lib, "pthread_create"));
	join := S.VAL(Join, Sym(lib, "pthread_join"));
	usleep := S.VAL(Usleep, Sym(lib, "usleep"))
END Libs;

PROCEDURE Now (): LONGINT;
	VAR ts: Libc.timespec_t; sec: LONGINT;
BEGIN
	IF Libc.clock_gettime(Libc.CLOCK_MONOTONIC, ts) # 0 THEN RETURN Kernel.Time() * 1000000 END;
	sec := ts.tv_sec;
	RETURN sec * 1000000000 + ts.tv_nsec
END Now;

PROCEDURE Chk (v, id: INTEGER): INTEGER;
BEGIN
	RETURN v * 31 + id * 7 + 12345
END Chk;

PROCEDURE NewNode (v, id: INTEGER): Node;
	VAR n: Node;
BEGIN
	NEW(n); n.v := v; n.chk := Chk(v, id);
	RETURN n
END NewNode;

PROCEDURE Good (n: Node; v, id: INTEGER): BOOLEAN;
BEGIN
	RETURN (n # NIL) & (n.v = v) & (n.chk = Chk(v, id))
END Good;

PROCEDURE Wipe;
(* Обнуляет стек ниже кадра вызывающего: прежние копии указателей в мёртвых кадрах не станут корнями. *)
	VAR a: ARRAY 600 OF INTEGER; i: INTEGER;
BEGIN
	FOR i := 0 TO LEN(a) - 1 DO a[i] := 0 END
END Wipe;

PROCEDURE Shuffle (c: Cell; v, id, n: INTEGER): BOOLEAN;
(* Живой узел (в c.item, положен вызывающим) прячется то в куче, то только в локальной переменной
   (в ней его видит просмотр стека, в c.item — просмотр кучи): сборка при работающей нити
   потеряла бы его между двумя просмотрами. Стек перед входом очищен Wipe. *)
	VAR i: INTEGER; x: Node;
BEGIN
	x := c.item; c.item := NIL;
	FOR i := 1 TO n DO
		c.item := x; x := NIL;
		x := c.item; c.item := NIL
	END;
	RETURN Good(x, v, id)
END Shuffle;

PROCEDURE Pair (a, b: Node; v, id: INTEGER): BOOLEAN;
(* a и b вычислены в аргументах: пока считался b, a жила только во временной ячейке или регистре. *)
BEGIN
	RETURN Good(a, v, id) & Good(b, v + 1, id)
END Pair;

PROCEDURE Garbage (n, id: INTEGER);
	VAR i: INTEGER; junk: Node; arr: Arr;
BEGIN
	FOR i := 1 TO n DO NEW(junk); junk.v := i; NEW(arr, 4 + i MOD 32); arr[0] := i END
END Garbage;

PROCEDURE Deep (depth: INTEGER; w: PCtl);
(* Цепочка кадров: в каждом по живому узлу; на дне — мусор и сборки; на обратном пути узлы проверяются. *)
	VAR a: Node; junk: Node; c: Cell;
BEGIN
	a := NewNode(depth, w.id);
	IF depth > 0 THEN Deep(depth - 1, w)
	ELSE
		Garbage(300, w.id); NEW(junk); NEW(c);
		INC(w.checks); c.item := NewNode(7, w.id); Wipe;
		IF ~Shuffle(c, 7, w.id, 1000000) THEN INC(w.bad) END
	END;
	INC(w.checks);
	IF ~Good(a, depth, w.id) THEN INC(w.bad) END
END Deep;

PROCEDURE CheckList (live: Node; top: INTEGER; w: PCtl);
	VAR n: Node; v: INTEGER;
BEGIN
	n := live; v := top;
	WHILE n # NIL DO
		INC(w.checks);
		IF ~Good(n, v, w.id) THEN INC(w.bad); RETURN END;
		DEC(v); n := n.next
	END
END CheckList;

PROCEDURE [ccall] Worker (arg: S.ADDRESS): S.ADDRESS;
	VAR w: PCtl; live, n, t: Node; r, cnt, k: INTEGER; cell: Cell;
BEGIN
	w := S.VAL(PCtl, arg);
	w.regd := 0;
	IF Kernel.RegisterThread() THEN
		w.regd := 1; live := NIL; cnt := 0; NEW(cell);
		FOR r := 1 TO w.rounds DO
			n := NewNode(r, w.id); n.next := live; live := n; INC(cnt);
			IF cnt > keepMax THEN	(* укоротить цепочку: хвост — мусор *)
				t := live; k := 1;
				WHILE k < keepMax DIV 2 DO t := t.next; INC(k) END;
				t.next := NIL; cnt := k
			END;
			INC(w.checks);
			IF ~Pair(NewNode(r, w.id), NewNode(r + 1, w.id), r, w.id) THEN INC(w.bad) END;
			Garbage(40, w.id);
			IF r MOD 4 = 0 THEN Deep(150, w) END;
			IF r MOD 2 = 0 THEN INC(w.checks); cell.item := NewNode(r, w.id); Wipe; IF ~Shuffle(cell, r, w.id, 1000) THEN INC(w.bad) END END;
			IF r MOD 64 = 0 THEN CheckList(live, r, w) END
		END;
		CheckList(live, w.rounds, w);
		Kernel.UnregisterThread
	END;
	w.done := 1;
	RETURN 0
END Worker;

PROCEDURE Run (nt, rounds: INTEGER; OUT ok: BOOLEAN);
	VAR th: ARRAY maxT OF S.ADDRESS; i, res, running, bad, checks, regd: INTEGER; live, n, t: Node;
		cnt, k, step, collects: INTEGER; cell: Cell; used, maxUsed, t0: LONGINT; blocks0: LONGINT;
BEGIN
	ok := FALSE;
	IF ~Kernel.AllowThreads() THEN Log.String("AllowThreads = FALSE: нити ядром не поддержаны"); Log.Ln; ok := TRUE; RETURN END;
	Libs;
	FOR i := 0 TO nt - 1 DO
		ws[i].id := i + 1; ws[i].rounds := rounds; ws[i].bad := 0; ws[i].checks := 0;
		ws[i].regd := 0; ws[i].done := 0; ws[i].allocs := 0
	END;
	blocks0 := Kernel.AllocCount(); big := NIL; FOR i := 1 TO runBig DO n := NewNode(i, 0); n.next := big; big := n END;
	maxUsed := 0; collects := 0; live := NIL; cnt := 0; step := 0; t0 := Kernel.Time(); NEW(cell);
	FOR i := 0 TO nt - 1 DO res := create(th[i], 0, Worker, S.ADR(ws[i])); ASSERT(res = 0, 100) END;
	REPEAT
		INC(step);
		n := NewNode(step, 0); n.next := live; live := n; INC(cnt);
		IF cnt > keepMax THEN
			t := live; k := 1;
			WHILE k < keepMax DIV 2 DO t := t.next; INC(k) END;
			t.next := NIL; cnt := k
		END;
		Garbage(200, 0);
		cell.item := NewNode(step, 0); Wipe;
		IF ~Shuffle(cell, step, 0, 1000) THEN Log.String("FAILED: главная нить, Shuffle"); Log.Ln; ok := FALSE; RETURN END;
		IF step MOD 2 = 0 THEN Kernel.Collect ELSE Kernel.FastCollect END; INC(collects);
		n := live; k := step;
		WHILE n # NIL DO
			IF ~Good(n, k, 0) THEN Log.String("FAILED: главная нить, узел испорчен"); Log.Ln; ok := FALSE; RETURN END;
			DEC(k); n := n.next
		END;
		used := Kernel.Used(); IF used > maxUsed THEN maxUsed := used END;
		running := 0; FOR i := 0 TO nt - 1 DO IF ws[i].done = 0 THEN INC(running) END END
	UNTIL running = 0;
	FOR i := 0 TO nt - 1 DO res := join(th[i], 0) END;
	bad := 0; checks := 0; regd := 0;
	FOR i := 0 TO nt - 1 DO INC(bad, ws[i].bad); INC(checks, ws[i].checks); INC(regd, ws[i].regd) END;
	live := NIL; n := NIL; t := NIL; big := NIL; Kernel.Collect; Kernel.Collect;
	Log.String("threads="); Log.Int(nt); Log.String(" registered="); Log.Int(regd);
	Log.String(" rounds="); Log.Int(rounds); Log.String(" collects="); Log.Int(collects);
	Log.String(" checks="); Log.Int(checks); Log.String(" bad="); Log.Int(bad);
	Log.String(" blocks(K)="); Log.Int(SHORT((Kernel.AllocCount() - blocks0) DIV 1000));
	Log.String(" maxUsed(MB)="); Log.Int(SHORT(maxUsed DIV 1048576));
	Log.String(" allocated after(KB)="); Log.Int(SHORT(Kernel.Allocated() DIV 1024));
	Log.String(" ms="); Log.Int(SHORT(Kernel.Time() - t0));
	ok := (bad = 0) & (regd = nt) & (checks > 0) & (maxUsed < 16 * 1048576) & (Kernel.Allocated() < 64 * 1048576);
	IF ok THEN Log.String(" ok") ELSE Log.String(" FAILED") END;
	Log.Ln
END Run;

PROCEDURE Do*;
	VAR ok, all: BOOLEAN;
BEGIN
	all := TRUE;
	Run(2, 1500, ok); all := all & ok;
	Run(4, 1500, ok); all := all & ok;
	Run(8, 1000, ok); all := all & ok;
	IF all THEN Log.String("DemoFixThreadHeap: ok") ELSE Log.String("DemoFixThreadHeap: FAILED") END;
	Log.Ln
END Do;

PROCEDURE [ccall] ForeignWorker (arg: S.ADDRESS): S.ADDRESS;
	VAR p: Node;
BEGIN
	NEW(p);	(* нить не зарегистрирована: трап 124 *)
	RETURN 0
END ForeignWorker;

PROCEDURE Foreign*;
	VAR th: S.ADDRESS; res: INTEGER; p: Node;
BEGIN
	IF ~Kernel.AllowThreads() THEN Log.String("AllowThreads = FALSE"); Log.Ln; RETURN END;
	Libs;
	NEW(p); p.v := 7;
	IF p.v = 7 THEN Log.String("main thread NEW: ok") ELSE Log.String("main thread NEW: FAILED") END; Log.Ln;
	res := create(th, 0, ForeignWorker, 0);
	Garbage(100000, 0);
	res := join(th, 0);
	Log.String("FAILED: незарегистрированная нить дошла до конца"); Log.Ln
END Foreign;

(* ---------- замеры ---------- *)

PROCEDURE [ccall] BenchWorker (arg: S.ADDRESS): S.ADDRESS;
	VAR w: PCtl; p: Node; i: INTEGER; n: LONGINT;
BEGIN
	w := S.VAL(PCtl, arg);
	IF Kernel.RegisterThread() THEN
		n := 0;
		WHILE stop = 0 DO
			FOR i := 1 TO 1000 DO NEW(p) END; INC(n, 1000)
		END;
		w.allocs := n;
		Kernel.UnregisterThread
	END;
	w.done := 1;
	RETURN 0
END BenchWorker;

PROCEDURE BenchN (nt: INTEGER; ms: INTEGER);
	VAR th: ARRAY maxT OF S.ADDRESS; i, res: INTEGER; total, t, n: LONGINT; p: Node;
BEGIN
	stop := 0;
	FOR i := 0 TO nt - 1 DO ws[i].id := i + 1; ws[i].done := 0; ws[i].allocs := 0; res := create(th[i], 0, BenchWorker, S.ADR(ws[i])) END;
	(* главная нить занята тем же: NEW-ы без сборок вручную *)
	t := Now(); n := 0;
	WHILE Now() - t < LONG(ms) * 1000000 DO FOR i := 1 TO 1000 DO NEW(p) END; INC(n, 1000) END;
	t := Now() - t;
	stop := 1;
	FOR i := 0 TO nt - 1 DO res := join(th[i], 0) END;
	total := n; FOR i := 0 TO nt - 1 DO total := total + ws[i].allocs END;
	Log.String("BENCH threads="); Log.Int(nt + 1); Log.String(" (main + "); Log.Int(nt); Log.String(" workers) NEW/s (M)="); Log.Int(SHORT(total * 1000 DIV t));
	Log.String(" (x1000: "); Log.Int(SHORT(total * 1000000 DIV t)); Log.String(" per ms) main share="); Log.Int(SHORT(n * 100 DIV total)); Log.String("%"); Log.Ln
END BenchN;

PROCEDURE Bench*;
	VAR nt: INTEGER;
BEGIN
	Libs;
	Log.String("BENCH mode: single-thread (AllowThreads not called)"); Log.Ln;
	BenchN(0, 1000);
	IF Kernel.AllowThreads() THEN
		Log.String("BENCH mode: AllowThreads on"); Log.Ln;
		FOR nt := 0 TO 8 DO
			IF (nt = 0) OR (nt = 1) OR (nt = 2) OR (nt = 3) OR (nt = 4) OR (nt = 7) THEN BenchN(nt, 1000) END
		END
	END
END Bench;

PROCEDURE Cost*;
(* Цена NEW на главной нити, пс: режим без нитей и после AllowThreads (замок кучи). *)
	VAR t, best: LONGINT; i, k: INTEGER; p: Node;
BEGIN
	best := MAX(LONGINT);
	FOR k := 1 TO 5 DO
		t := Kernel.Time(); FOR i := 1 TO 10000000 DO NEW(p) END; t := Kernel.Time() - t;
		IF t < best THEN best := t END
	END;
	Log.String("hot NEW, ps (threads off): "); Log.Int(SHORT(best * 100)); Log.Ln;
	IF Kernel.AllowThreads() THEN
		best := MAX(LONGINT);
		FOR k := 1 TO 5 DO
			t := Kernel.Time(); FOR i := 1 TO 10000000 DO NEW(p) END; t := Kernel.Time() - t;
			IF t < best THEN best := t END
		END;
		Log.String("hot NEW, ps (threads on, no workers): "); Log.Int(SHORT(best * 100)); Log.Ln
	END
END Cost;

PROCEDURE [ccall] IdleWorker (arg: S.ADDRESS): S.ADDRESS;
	VAR w: PCtl; res: INTEGER;
BEGIN
	w := S.VAL(PCtl, arg);
	IF Kernel.RegisterThread() THEN
		WHILE stop = 0 DO res := usleep(200) END;
		Kernel.UnregisterThread
	END;
	w.done := 1;
	RETURN 0
END IdleWorker;

PROCEDURE PauseN (nt: INTEGER);
	VAR th: ARRAY maxT OF S.ADDRESS; i, k, res: INTEGER; t, sum, worst, best: LONGINT;
BEGIN
	stop := 0;
	FOR i := 0 TO nt - 1 DO ws[i].id := i + 1; ws[i].done := 0; res := create(th[i], 0, IdleWorker, S.ADR(ws[i])) END;
	IF nt > 0 THEN res := usleep(50000) END;
	Kernel.Collect;
	sum := 0; worst := 0; best := MAX(LONGINT);
	FOR k := 1 TO 20 DO
		t := Now(); Kernel.Collect; t := Now() - t;
		sum := sum + t; IF t > worst THEN worst := t END; IF t < best THEN best := t END
	END;
	stop := 1;
	FOR i := 0 TO nt - 1 DO res := join(th[i], 0) END;
	Log.String("PAUSE workers="); Log.Int(nt); Log.String(" Collect, us: mean="); Log.Int(SHORT(sum DIV 20000));
	Log.String(" min="); Log.Int(SHORT(best DIV 1000)); Log.String(" max="); Log.Int(SHORT(worst DIV 1000)); Log.Ln
END PauseN;

PROCEDURE PauseSet (live: INTEGER; threads: BOOLEAN);
	VAR i: INTEGER; n: Node;
BEGIN
	big := NIL;
	FOR i := 1 TO live DO n := NewNode(i, 0); n.next := big; big := n END;
	Kernel.Collect;
	Log.String("PAUSE live nodes="); Log.Int(live); Log.Ln;
	IF ~threads THEN
		Log.String("PAUSE mode: AllowThreads not called"); Log.Ln; PauseN(0)
	ELSIF Kernel.AllowThreads() THEN
		Log.String("PAUSE mode: AllowThreads on"); Log.Ln;
		PauseN(0); PauseN(4); PauseN(8)
	END
END PauseSet;

PROCEDURE PauseOff*;
(* Пауза сборки в процессе, где AllowThreads не зовётся. *)
BEGIN
	Libs;
	PauseSet(bigN, FALSE); PauseSet(0, FALSE);
	big := NIL; Kernel.Collect
END PauseOff;

PROCEDURE Pause*;
(* Пауза сборки с 0, 4 и 8 зарегистрированными нитями (они спят в usleep). *)
BEGIN
	Libs;
	PauseSet(bigN, TRUE); PauseSet(0, TRUE);
	big := NIL; Kernel.Collect
END Pause;

END DemoFixThreadHeap.

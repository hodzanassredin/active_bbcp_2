MODULE System_devThreadHeap;
(** Куча для рабочих нитей ОС (docs/adr/0065-multithread-heap.md): NEW и сборка мусора законны на
	нитях (pthread), зарегистрированных в ядре (Kernel.AllowThreads, RegisterThread, UnregisterThread);
	нить вне реестра — прежний трап foreignThread, замок кучи после него свободен.

	Нити делают NEW записей и массивов, держат часть живыми (список в локальной переменной, пару свежих
	записей в аргументах вызова, цепочку кадров рекурсии, узел, который то лежит в куче, то только
	в локальной переменной), проверяют контрольные суммы; главная нить в это время держит свою
	живую кучу и часто собирает. Сборка, начатая рабочей нитью, должна увидеть стеки всех: стек
	самой нити, стек главной нити, спящие стеки задач и стек задачи, на которой главная нить стоит
	в момент остановки (его s.sp в реестре стеков устарел, вершину берёт реестр нитей).

	Порчи (временные правки копии ядра, tools/threadheap-mut.sh) обязаны давать красный:
	(а) стек рабочей нити не просматривается, (б) нить не останавливается на время сборки,
	(в) NEW без замка, (г) стек остановленной нити не берётся из реестра стеков задач,
	(д) хвост запаса памяти нити не закрыт перед сборкой (запас — шаг 2 ADR 0065). *)

	IMPORT S := SYSTEM, Kernel, LinKernel, Libc := LinLibc, LinThreads, Tasks, UnitAssert;

	CONST
		maxT = 8;
		keepMax = 300;	(* живых узлов на нить *)
		runBig = 40000;	(* живая куча главной нити: сборка идёт дольше, окно для гонки шире *)
		nHolders = 200;	(* спящих задач в тесте задач *)
		holderStack = 64 * 1024;
		spinStack = 256 * 1024;
		attemptsMax = 100;

	TYPE
		Node = POINTER TO RECORD v, chk: INTEGER; next: Node; pad: ARRAY 6 OF INTEGER END;
		Arr = POINTER TO ARRAY OF INTEGER;
		Cell = POINTER TO RECORD item: Node END;
		Ctl = RECORD
			id, rounds, bad, checks, regd, done, collectEvery: INTEGER
		END;
		PCtl = POINTER [untagged] TO Ctl;
		Holder = POINTER TO RECORD (Tasks.Task) id: INTEGER END;
		Spinner = POINTER TO RECORD (Tasks.Task) ms: LONGINT END;

	VAR
		ws: ARRAY maxT OF Ctl;	(* только числа: куча сюда не ссылается *)
		stop: INTEGER;	(* 1 — нити тестов задач и повторной регистрации кончают *)
		big: Node;	(* живая куча главной нити *)
		parked, hbad, sdone, sbad: INTEGER;
		jb: Libc.sigjmp_buf;
		armed: BOOLEAN;
		traps, made, lastErr, errOther: INTEGER;
		keep: Node;

	PROCEDURE BlockSignals;
		VAR set: LinThreads.SigSet; res: INTEGER;
	BEGIN
		res := LinThreads.sigemptyset(S.ADR(set));
		res := LinThreads.sigaddset(S.ADR(set), LinThreads.SIGINT);
		res := LinThreads.sigaddset(S.ADR(set), LinThreads.SIGTERM);
		res := LinThreads.pthread_sigmask(LinThreads.SIG_BLOCK, S.ADR(set), 0)
	END BlockSignals;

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
	BlockSignals;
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
			IF (w.collectEvery > 0) & (r MOD w.collectEvery = 0) THEN Kernel.Collect END;
			IF r MOD 64 = 0 THEN CheckList(live, r, w) END
		END;
		CheckList(live, w.rounds, w);
		Kernel.UnregisterThread
	END;
	w.done := 1;
	RETURN 0
END Worker;

PROCEDURE Run (nt, rounds: INTEGER; OUT ok: BOOLEAN);
	VAR th: ARRAY maxT OF LinThreads.Thread; i, res, running, bad, checks, regd: INTEGER; live, n, t: Node;
		cnt, k, step, collects: INTEGER; cell: Cell; used, maxUsed: LONGINT;
BEGIN
	ok := FALSE;
	FOR i := 0 TO nt - 1 DO
		ws[i].id := i + 1; ws[i].rounds := rounds; ws[i].bad := 0; ws[i].checks := 0;
		ws[i].regd := 0; ws[i].done := 0; ws[i].collectEvery := 0
	END;
	big := NIL; FOR i := 1 TO runBig DO n := NewNode(i, 0); n.next := big; big := n END;
	maxUsed := 0; collects := 0; live := NIL; cnt := 0; step := 0; NEW(cell);
	FOR i := 0 TO nt - 1 DO res := LinThreads.pthread_create(th[i], 0, S.ADR(Worker), S.ADR(ws[i])); ASSERT(res = 0, 100) END;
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
		IF ~Shuffle(cell, step, 0, 1000) THEN UnitAssert.Fail("main thread: Shuffle lost a live node"); big := NIL; RETURN END;
		IF step MOD 2 = 0 THEN Kernel.Collect ELSE Kernel.FastCollect END; INC(collects);
		n := live; k := step;
		WHILE n # NIL DO
			IF ~Good(n, k, 0) THEN UnitAssert.Fail("main thread: live node corrupted"); big := NIL; RETURN END;
			DEC(k); n := n.next
		END;
		used := Kernel.Used(); IF used > maxUsed THEN maxUsed := used END;
		running := 0; FOR i := 0 TO nt - 1 DO IF ws[i].done = 0 THEN INC(running) END END
	UNTIL running = 0;
	FOR i := 0 TO nt - 1 DO res := LinThreads.pthread_join(th[i], 0) END;
	bad := 0; checks := 0; regd := 0;
	FOR i := 0 TO nt - 1 DO INC(bad, ws[i].bad); INC(checks, ws[i].checks); INC(regd, ws[i].regd) END;
	live := NIL; n := NIL; t := NIL; big := NIL; Kernel.Collect; Kernel.Collect;
	UnitAssert.EqualInt(0, bad, "live objects of the workers are intact");
	UnitAssert.EqualInt(nt, regd, "every worker registered");
	UnitAssert.True(checks > 0, "workers checked something");
	UnitAssert.True(maxUsed < 16 * 1048576, "the heap does not grow: peak Kernel.Used below 16 MB");
	UnitAssert.True(Kernel.Allocated() < 64 * 1048576, "after the last collection allocated is small");
	UnitAssert.EqualInt(0, Kernel.Threads(), "no registered workers left");
	ok := (bad = 0) & (regd = nt)
END Run;

PROCEDURE Enable;
BEGIN
	UnitAssert.True(Kernel.AllowThreads(), "Kernel.AllowThreads (Linux)")
END Enable;

PROCEDURE TestProcWorkers2*;
	VAR ok: BOOLEAN;
BEGIN Enable; Run(2, 1500, ok)
END TestProcWorkers2;

PROCEDURE TestProcWorkers4*;
	VAR ok: BOOLEAN;
BEGIN Enable; Run(4, 1500, ok)
END TestProcWorkers4;

PROCEDURE TestProcWorkers8*;
	VAR ok: BOOLEAN;
BEGIN Enable; Run(8, 1000, ok)
END TestProcWorkers8;

(* ---------- сборка рабочей нити и стеки задач главной нити ---------- *)

PROCEDURE (t: Holder) Run;
	VAR p: Node;
BEGIN
	p := NewNode(t.id, 77);
	INC(parked);
	Tasks.Park;
	IF ~Good(p, t.id, 77) THEN INC(hbad) END	(* ссылка снова нужна: компилятор держит её на стеке *)
END Run;

PROCEDURE (t: Spinner) Run;
(* Главная нить стоит на стеке этой задачи, пока рабочие нити собирают: s.sp её записи устарел. *)
	VAR live, n: Node; i, k: INTEGER; t0: LONGINT;
BEGIN
	live := NIL;
	FOR i := 1 TO 200 DO n := NewNode(i, 5); n.next := live; live := n END;
	t0 := Kernel.Time();
	WHILE Kernel.Time() - t0 < t.ms DO
		Garbage(50, 5);
		n := live; k := 200;
		WHILE n # NIL DO
			IF ~Good(n, k, 5) THEN INC(sbad); n := NIL ELSE DEC(k); n := n.next END
		END
	END;
	sdone := 1
END Run;

PROCEDURE Pump (ms: LONGINT): BOOLEAN;
	VAR t0: LONGINT;
BEGIN
	t0 := Kernel.Time();
	WHILE (Tasks.Count() > 0) & (Kernel.Time() - t0 <= ms) DO Tasks.Step END;
	RETURN Tasks.Count() = 0
END Pump;

PROCEDURE TestProcTaskStacks*;
(** Спящие задачи и задача, на которой стоит главная нить, переживают сборки, начатые рабочими нитями. *)
	VAR th: ARRAY 3 OF LinThreads.Thread; i, res, bad: INTEGER; hs: ARRAY nHolders OF Holder; sp: Spinner; t0: LONGINT;
BEGIN
	Enable;
	parked := 0; hbad := 0; sdone := 0; sbad := 0;
	FOR i := 0 TO nHolders - 1 DO
		NEW(hs[i]); hs[i].id := i;
		Tasks.SetStackSize(hs[i], holderStack); Tasks.Start(hs[i])
	END;
	t0 := Kernel.Time();
	WHILE (parked < nHolders) & (Kernel.Time() - t0 < 60000) DO Tasks.Step END;
	UnitAssert.EqualInt(nHolders, parked, "all holder tasks parked");
	FOR i := 0 TO 2 DO
		ws[i].id := i + 1; ws[i].rounds := 2500; ws[i].bad := 0; ws[i].checks := 0;
		ws[i].regd := 0; ws[i].done := 0; ws[i].collectEvery := 10;
		res := LinThreads.pthread_create(th[i], 0, S.ADR(Worker), S.ADR(ws[i])); ASSERT(res = 0, 100)
	END;
	NEW(sp); sp.ms := 3000; Tasks.SetStackSize(sp, spinStack); Tasks.Start(sp);
	t0 := Kernel.Time();
	WHILE (sdone = 0) & (Kernel.Time() - t0 < 60000) DO Tasks.Step END;
	UnitAssert.EqualInt(1, sdone, "the spinning task finished");
	UnitAssert.EqualInt(0, sbad, "live nodes on the stack main thread stood on");
	FOR i := 0 TO 2 DO res := LinThreads.pthread_join(th[i], 0) END;
	bad := 0; FOR i := 0 TO 2 DO INC(bad, ws[i].bad) END;
	UnitAssert.EqualInt(0, bad, "live objects of the workers are intact");
	Kernel.Collect;
	FOR i := 0 TO nHolders - 1 DO Tasks.Unpark(hs[i]) END;
	UnitAssert.True(Pump(60000), "holder tasks finished");
	UnitAssert.EqualInt(0, hbad, "objects referenced only by a sleeping stack are intact")
END TestProcTaskStacks;

(* ---------- нить вне реестра, реестр при частом входе и выходе ---------- *)

PROCEDURE Handler (sig, err: INTEGER; pc, val, sp, fp: S.ADDRESS);
BEGIN
	IF armed THEN
		IF (lastErr # 0) & (err # lastErr) THEN INC(errOther) END;
		lastErr := err;
		Libc.siglongjmp(jb, 1)
	END
END Handler;

PROCEDURE [ccall] ForeignWorker (arg: S.ADDRESS): S.ADDRESS;
	VAR p: Node; a: Arr; i: INTEGER;
BEGIN
	BlockSignals;
	IF Libc.sigsetjmp(jb, 0) # 0 THEN INC(traps) END;
	armed := TRUE;
	WHILE traps + made < attemptsMax DO
		IF ODD(traps) THEN NEW(a, 8) ELSE NEW(p) END;
		INC(made)	(* до сюда NEW не доходит: трап уходит siglongjmp в точку выше *)
	END;
	armed := FALSE;
	RETURN 0
END ForeignWorker;

PROCEDURE TestProcUnregistered*;
(** Нить вне реестра при включённом режиме: трап foreignThread на каждом NEW, замок кучи свободен. *)
	VAR th: LinThreads.Thread; res, n0, i: INTEGER; p: Node;
BEGIN
	Enable;
	n0 := Kernel.trapCount;
	traps := 0; made := 0; lastErr := 0; errOther := 0; armed := FALSE;
	LinKernel.SetWorkerTrap(Handler);
	res := LinThreads.pthread_create(th, 0, S.ADR(ForeignWorker), 0); ASSERT(res = 0, 100);
	res := LinThreads.pthread_join(th, 0);
	LinKernel.SetWorkerTrap(NIL);
	UnitAssert.EqualInt(attemptsMax, traps, "every NEW of an unregistered thread trapped");
	UnitAssert.EqualInt(0, made, "nothing was allocated by the unregistered thread");
	UnitAssert.EqualInt(Kernel.foreignThread, lastErr, "trap number is foreignThread");
	UnitAssert.EqualInt(0, errOther, "every trap had the same number");
	UnitAssert.EqualInt(n0, Kernel.trapCount, "main thread saw no trap");
	(* замок свободен: главная нить выделяет и собирает, не повиснув *)
	keep := NIL;
	FOR i := 1 TO 10000 DO p := NewNode(i, 3); IF i MOD 100 = 0 THEN keep := p END END;
	Kernel.Collect;
	UnitAssert.True(Good(keep, 10000, 3), "heap object survived collection")
END TestProcUnregistered;

PROCEDURE [ccall] ShortWorker (arg: S.ADDRESS): S.ADDRESS;
	VAR w: PCtl; i: INTEGER; live, n: Node;
BEGIN
	w := S.VAL(PCtl, arg);
	BlockSignals;
	IF Kernel.RegisterThread() THEN
		IF Kernel.RegisterThread() THEN INC(w.regd) END;	(* повторная регистрация — та же запись *)
		live := NIL;
		FOR i := 1 TO 200 DO n := NewNode(i, w.id); n.next := live; live := n END;
		n := live; i := 200;
		WHILE n # NIL DO IF ~Good(n, i, w.id) THEN INC(w.bad) END; DEC(i); n := n.next END;
		Kernel.UnregisterThread
	END;
	w.done := 1;
	RETURN 0
END ShortWorker;

PROCEDURE TestProcRegistryChurn*;
(** Нити приходят и уходят: реестр не течёт, повторная регистрация и снятие — по одной записи на нить. *)
	VAR th: ARRAY 4 OF LinThreads.Thread; r, i, res, bad, regd: INTEGER;
BEGIN
	Enable;
	bad := 0; regd := 0;
	FOR r := 1 TO 40 DO
		FOR i := 0 TO 3 DO
			ws[i].id := i + 1; ws[i].bad := 0; ws[i].regd := 0; ws[i].done := 0;
			res := LinThreads.pthread_create(th[i], 0, S.ADR(ShortWorker), S.ADR(ws[i])); ASSERT(res = 0, 100)
		END;
		IF r MOD 5 = 0 THEN Kernel.Collect END;
		FOR i := 0 TO 3 DO res := LinThreads.pthread_join(th[i], 0); INC(bad, ws[i].bad); INC(regd, ws[i].regd) END;
		UnitAssert.EqualInt(0, Kernel.Threads(), "registry is empty after the round")
	END;
	UnitAssert.EqualInt(0, bad, "nodes intact");
	UnitAssert.EqualInt(160, regd, "second RegisterThread of a registered thread succeeds")
END TestProcRegistryChurn;

END System_devThreadHeap.

MODULE System_devWinThreadHeap;
(** Куча для рабочих нитей ОС на Windows x64 под wine (ADR 0085; Linux-вариант — System_devThreadHeap): NEW и
	сборка законны на нитях CreateThread, зарегистрированных в ядре (Kernel.AllowThreads, RegisterThread);
	остановка нитей для сборщика — SuspendThread/GetThreadContext, регистры нити — корни сборщика.
	Тело проверок то же, что у Linux-варианта (проверка живых объектов, главная нить собирает параллельно);
	теста задач и нити вне реестра здесь нет (последняя ждёт обработчика трапов нитей, ActorVOs). *)

	IMPORT S := SYSTEM, Kernel, W := WinNative, UnitAssert;

	CONST
		maxT = 8;
		keepMax = 300;
		runBig = 40000;

	TYPE
		Node = POINTER TO RECORD v, chk: INTEGER; next: Node; pad: ARRAY 6 OF INTEGER END;
		Arr = POINTER TO ARRAY OF INTEGER;
		Cell = POINTER TO RECORD item: Node END;
		Ctl = RECORD
			id, rounds, bad, checks, regd, done, collectEvery: INTEGER
		END;
		PCtl = POINTER [untagged] TO Ctl;

	VAR
		ws: ARRAY maxT OF Ctl;	(* только числа: куча сюда не ссылается *)
		big: Node;

	PROCEDURE Start (entry, arg: S.ADDRESS): S.ADDRESS;
		VAR id: INTEGER; h: S.ADDRESS;
	BEGIN
		h := W.CreateThread(0, 0, entry, arg, 0, id);
		ASSERT(h # 0, 100);
		RETURN h
	END Start;

	PROCEDURE Join (h: S.ADDRESS);
		VAR r: INTEGER;
	BEGIN
		r := W.WaitForSingleObject(h, W.INFINITE); r := W.CloseHandle(h)
	END Join;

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

PROCEDURE [ms64] Worker (arg: S.ADDRESS): INTEGER;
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
	VAR th: ARRAY maxT OF S.ADDRESS; i, res, running, bad, checks, regd: INTEGER; live, n, t: Node;
		cnt, k, step, collects: INTEGER; cell: Cell; used, maxUsed: LONGINT;
BEGIN
	ok := FALSE;
	FOR i := 0 TO nt - 1 DO
		ws[i].id := i + 1; ws[i].rounds := rounds; ws[i].bad := 0; ws[i].checks := 0;
		ws[i].regd := 0; ws[i].done := 0; ws[i].collectEvery := 0
	END;
	big := NIL; FOR i := 1 TO runBig DO n := NewNode(i, 0); n.next := big; big := n END;
	maxUsed := 0; collects := 0; live := NIL; cnt := 0; step := 0; NEW(cell);
	FOR i := 0 TO nt - 1 DO th[i] := Start(S.ADR(Worker), S.ADR(ws[i])) END;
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
		W.Sleep(1);	(* сборки без передышки останавливали рабочих (SuspendThread) подряд: под нагрузкой рабочие почти не шли,
			прогон упирался в тайм-аут (ADR 0152). Сборки по-прежнему идут, пока рабочие работают — это проверяет collects ниже *)
		n := live; k := step;
		WHILE n # NIL DO
			IF ~Good(n, k, 0) THEN UnitAssert.Fail("main thread: live node corrupted"); big := NIL; RETURN END;
			DEC(k); n := n.next
		END;
		used := Kernel.Used(); IF used > maxUsed THEN maxUsed := used END;
		running := 0; FOR i := 0 TO nt - 1 DO IF ws[i].done = 0 THEN INC(running) END END
	UNTIL running = 0;
	FOR i := 0 TO nt - 1 DO Join(th[i]) END;
	bad := 0; checks := 0; regd := 0;
	FOR i := 0 TO nt - 1 DO INC(bad, ws[i].bad); INC(checks, ws[i].checks); INC(regd, ws[i].regd) END;
	live := NIL; n := NIL; t := NIL; big := NIL; Kernel.Collect; Kernel.Collect;
	UnitAssert.True(collects >= 10, "the main thread collected while the workers ran");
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
	UnitAssert.True(Kernel.AllowThreads(), "Kernel.AllowThreads (Windows)")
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


PROCEDURE [ms64] ShortWorker (arg: S.ADDRESS): INTEGER;
	VAR w: PCtl; i: INTEGER; live, n: Node;
BEGIN
	w := S.VAL(PCtl, arg);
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
	VAR th: ARRAY 4 OF S.ADDRESS; r, i, res, bad, regd: INTEGER;
BEGIN
	Enable;
	bad := 0; regd := 0;
	FOR r := 1 TO 40 DO
		FOR i := 0 TO 3 DO
			ws[i].id := i + 1; ws[i].bad := 0; ws[i].regd := 0; ws[i].done := 0;
			th[i] := Start(S.ADR(ShortWorker), S.ADR(ws[i]))
		END;
		IF r MOD 5 = 0 THEN Kernel.Collect END;
		FOR i := 0 TO 3 DO Join(th[i]); INC(bad, ws[i].bad); INC(regd, ws[i].regd) END;
		UnitAssert.EqualInt(0, Kernel.Threads(), "registry is empty after the round")
	END;
	UnitAssert.EqualInt(0, bad, "nodes intact");
	UnitAssert.EqualInt(160, regd, "second RegisterThread of a registered thread succeeds")
END TestProcRegistryChurn;

END System_devWinThreadHeap.

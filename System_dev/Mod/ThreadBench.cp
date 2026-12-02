MODULE System_devThreadBench;
(** Замеры кучи для рабочих нитей ОС (docs/adr/0065-multithread-heap.md, docs/measurements.md §40); не тест Unit.
	Команды (каждая — отдельный процесс консоли):
	Bench — NEW в секунду на главной нити без режима, затем после AllowThreads: главная нить и 0..7 рабочих;
	Cost — цена горячего NEW на главной нити: режим выключен и режим включён без рабочих нитей;
	PauseOff, Pause — пауза Kernel.Collect: без режима и с 0, 4, 8 зарегистрированными спящими нитями
	(живая куча 300 000 узлов и пустая). *)

	IMPORT S := SYSTEM, Kernel, Log, Dl := LinDl, Libc := LinLibc, LinThreads;

	CONST
		maxT = 8;
		bigN = 300000;	(* живая куча главной нити для паузы сборки *)

	TYPE
		Node = POINTER TO RECORD v, chk: INTEGER; next: Node; pad: ARRAY 6 OF INTEGER END;
		Ctl = RECORD id, done: INTEGER; allocs: LONGINT END;
		PCtl = POINTER [untagged] TO Ctl;
		Usleep = PROCEDURE [ccall] (us: INTEGER): INTEGER;

	VAR
		ws: ARRAY maxT OF Ctl;	(* только числа: куча сюда не ссылается *)
		stop: INTEGER;	(* 1 — нити просят кончить *)
		usleep: Usleep;
		big: Node;	(* живая куча для Pause *)

	PROCEDURE Libs;
		VAR lib: Dl.HANDLE; name: ARRAY 16 OF SHORTCHAR; s: ARRAY 16 OF SHORTCHAR;
	BEGIN
		name := "libc.so.6";
		lib := Dl.dlopen(name, Dl.RTLD_NOW);
		s := "usleep";
		usleep := S.VAL(Usleep, Dl.dlsym(lib, s))
	END Libs;

	PROCEDURE Now (): LONGINT;
		VAR ts: Libc.timespec_t; sec: LONGINT;
	BEGIN
		IF Libc.clock_gettime(Libc.CLOCK_MONOTONIC, ts) # 0 THEN RETURN Kernel.Time() * 1000000 END;
		sec := ts.tv_sec;
		RETURN sec * 1000000000 + ts.tv_nsec
	END Now;

	PROCEDURE NewNode (v: INTEGER): Node;
		VAR n: Node;
	BEGIN
		NEW(n); n.v := v; n.chk := v * 31;
		RETURN n
	END NewNode;

	PROCEDURE BlockSignals;
		VAR set: LinThreads.SigSet; res: INTEGER;
	BEGIN
		res := LinThreads.sigemptyset(S.ADR(set));
		res := LinThreads.sigaddset(S.ADR(set), LinThreads.SIGINT);
		res := LinThreads.sigaddset(S.ADR(set), LinThreads.SIGTERM);
		res := LinThreads.pthread_sigmask(LinThreads.SIG_BLOCK, S.ADR(set), 0)
	END BlockSignals;

	PROCEDURE [ccall] BenchWorker (arg: S.ADDRESS): S.ADDRESS;
		VAR w: PCtl; p: Node; i: INTEGER; n: LONGINT;
	BEGIN
		w := S.VAL(PCtl, arg);
		BlockSignals;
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
		VAR th: ARRAY maxT OF LinThreads.Thread; i, res: INTEGER; total, t, n: LONGINT; p: Node;
	BEGIN
		stop := 0;
		FOR i := 0 TO nt - 1 DO
			ws[i].id := i + 1; ws[i].done := 0; ws[i].allocs := 0;
			res := LinThreads.pthread_create(th[i], 0, S.ADR(BenchWorker), S.ADR(ws[i]))
		END;
		(* главная нить занята тем же *)
		t := Now(); n := 0;
		WHILE Now() - t < LONG(ms) * 1000000 DO FOR i := 1 TO 1000 DO NEW(p) END; INC(n, 1000) END;
		t := Now() - t;
		stop := 1;
		FOR i := 0 TO nt - 1 DO res := LinThreads.pthread_join(th[i], 0) END;
		total := n; FOR i := 0 TO nt - 1 DO total := total + ws[i].allocs END;
		Log.String("BENCH threads="); Log.Int(nt + 1); Log.String(" (main + "); Log.Int(nt);
		Log.String(" workers) NEW/s (M)="); Log.Int(SHORT(total * 10000 DIV t DIV 10));
		Log.String("."); Log.Int(SHORT(total * 10000 DIV t MOD 10));
		Log.String(" main share=");
		Log.Int(SHORT(n * 100 DIV total)); Log.String("%"); Log.Ln
	END BenchN;

	PROCEDURE Bench*;
		VAR nt: INTEGER;
	BEGIN
		Log.String("BENCH mode: single-thread (AllowThreads not called)"); Log.Ln;
		BenchN(0, 1000);
		IF Kernel.AllowThreads() THEN
			Log.String("BENCH mode: AllowThreads on"); Log.Ln;
			FOR nt := 0 TO 7 DO
				IF (nt = 0) OR (nt = 1) OR (nt = 3) OR (nt = 7) THEN BenchN(nt, 1000) END
			END
		END
	END Bench;

	PROCEDURE Cost*;
	(* Цена NEW на главной нити, пс: режим без нитей и после AllowThreads. *)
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
		BlockSignals;
		IF Kernel.RegisterThread() THEN
			WHILE stop = 0 DO res := usleep(200) END;
			Kernel.UnregisterThread
		END;
		w.done := 1;
		RETURN 0
	END IdleWorker;

	PROCEDURE PauseN (nt: INTEGER);
		VAR th: ARRAY maxT OF LinThreads.Thread; i, k, res: INTEGER; t, sum, worst, best: LONGINT;
	BEGIN
		stop := 0;
		FOR i := 0 TO nt - 1 DO
			ws[i].id := i + 1; ws[i].done := 0;
			res := LinThreads.pthread_create(th[i], 0, S.ADR(IdleWorker), S.ADR(ws[i]))
		END;
		IF nt > 0 THEN res := usleep(50000) END;
		Kernel.Collect;
		sum := 0; worst := 0; best := MAX(LONGINT);
		FOR k := 1 TO 20 DO
			t := Now(); Kernel.Collect; t := Now() - t;
			sum := sum + t; IF t > worst THEN worst := t END; IF t < best THEN best := t END
		END;
		stop := 1;
		FOR i := 0 TO nt - 1 DO res := LinThreads.pthread_join(th[i], 0) END;
		Log.String("PAUSE workers="); Log.Int(nt); Log.String(" Collect, us: mean="); Log.Int(SHORT(sum DIV 20000));
		Log.String(" min="); Log.Int(SHORT(best DIV 1000)); Log.String(" max="); Log.Int(SHORT(worst DIV 1000)); Log.Ln
	END PauseN;

	PROCEDURE PauseSet (live: INTEGER; threads: BOOLEAN);
		VAR i: INTEGER; n: Node;
	BEGIN
		big := NIL;
		FOR i := 1 TO live DO n := NewNode(i); n.next := big; big := n END;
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

END System_devThreadBench.

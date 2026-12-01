MODULE Actor_devStress;
(** Стресс-тест акторов одного процесса: сколько акторов создаётся и живы ли они.

	Одна ступень — один процесс: tools/stress-actors.sh запускает
	Actor_devStress.Run с параметрами командной строки и собирает строки
	STRESS. Тело ступени идёт в задаче, как в Actor_devBench: Unpark из
	задачи будит исполнителя без задержки планировщика.

	Параметры:
		--MODE=plain	актор без состояния на пуле ActorRun;
		--MODE=state	актор с записью и счётчиком, поведение — в стеке
				поведений (BecomeStacked);
		--MODE=own	актор с собственной задачей и стеком (Props.dedicated);
		--N=<число>	сколько акторов создать;
		--EXEC=<число>	исполнителей пула (4);
		--GC=0	сборка мусора запрещена на весь прогон (Kernel.blockCollect);
		--BUDGETMB=<МБ>	создание останавливается, когда кластеры кучи
				(Kernel.Used) заняли больше;
		--ROUNDS=<число>	повторов каждой нагрузки (3);
		--PACEMS=<мс>	период редкой нагрузки (1000);
		--RALLYMS=<мс>	длительность пинг-понга (1000);
		--BALLS=<число>	одновременных обменов пинг-понга (1000);
		--ASKS=<число>	вопросов Ask в одном повторе (2000).

	Фазы и их строки (все времена — CLOCK_MONOTONIC, наносекунды):
		create	создание N акторов и обработка Started каждым;
		mem	куча после сборки, байт на актор, кластеры, резидентная память;
		gc	пауза Kernel.FastCollect и Kernel.Collect при N живых акторах;
		sweep	письмо каждому актору подряд без паузы: время обхода;
		paced	письмо каждому актору раз в период, равномерно по периоду:
			задержка письма от Tell до обработчика и время круга;
		rally	BALLS обменов: актор шлёт письмо случайному актору, тот
			отвечает Respond, получивший ответ выбирает следующего;
		scatter	один актор шлёт вопрос всем, каждый отвечает ему;
		ask	ActorCore.Ask случайным акторам из задачи, по одному;
		done	ступень прошла целиком.
	Задержки копятся в гистограмме с четырьмя корзинами на удвоение:
	p50 и p99 — верхние границы корзин, max — точное значение. *)

	IMPORT S := SYSTEM, Kernel, Services, Tasks, Console, Strings, Dialog, Libc := LinLibc,
		ActorCore, ActorRun;

	CONST
		plain = 0; state = 1; own = 2;
		slicePool = 4096;	(* писем-тиков: одно на пачку *)
		histN = 256;
		replyBytes = 200;	(* куча на актор за первый круг вопросов без сборки мусора; замер на 5 млн — 183 *)
		sweepBatch = 256;	(* столько ящиков пул из четырёх исполнителей обходит между уступками *)

	TYPE
		Msg = ActorCore.Msg;

		Tick = POINTER TO RECORD (Msg) t0: LONGINT; left: INTEGER END;
		Ball = POINTER TO RECORD (Msg) t0: LONGINT; pong: BOOLEAN END;
		Query = POINTER TO RECORD (Msg) END;
		Answer = POINTER TO RECORD (Msg) END;
		Go = POINTER TO RECORD (Msg) END;

		Plain = POINTER TO RECORD (ActorCore.Actor) END;

		Stateful = POINTER TO RECORD (ActorCore.Actor)
			id: INTEGER;
			count: LONGINT;
			rec: RECORD sum, last: LONGINT; tag: ARRAY 16 OF CHAR END
		END;

		Active = POINTER TO RECORD (ActorCore.Behavior) END;

		Collector = POINTER TO RECORD (ActorCore.Actor) END;

		Driver = POINTER TO RECORD (Tasks.Task) END;

	VAR
		mode, n, exec, rounds, balls, asks: INTEGER;
		paceMs, rallyMs: INTEGER;
		budget: LONGINT;
		short: BOOLEAN;	(* круг вопросов остановлен пределом budget *)
		gc: BOOLEAN;
		modeName: ARRAY 16 OF CHAR;

		refs: POINTER TO ARRAY OF ActorCore.Ref;
		count: INTEGER;	(* акторов создано *)
		created, starts, ids: INTEGER;
		got: INTEGER;	(* тиков обработано в текущем круге *)
		trips, parked: INTEGER;
		answers: INTEGER;
		rallying: BOOLEAN;
		touched: LONGINT;	(* сумма счётчиков акторов с состоянием *)

		ticks: ARRAY slicePool OF Tick; tk, extra: INTEGER;
		query: Query; answer: Answer; go: Go; active: Active;
		collector: ActorCore.Ref;

		hist: ARRAY histN OF LONGINT; hcount, hmax: LONGINT;
		seed: LONGINT;
		done, failed: BOOLEAN;

	(* --- вывод, время, память -------------------------------------------------- *)

	PROCEDURE W (IN s: ARRAY OF CHAR);
	BEGIN
		Console.WriteStr(s)
	END W;

	PROCEDURE P (IN key: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); W(" "); W(key); W("="); W(s)
	END P;

	PROCEDURE Head (IN phase: ARRAY OF CHAR);
	BEGIN
		W("STRESS mode="); W(modeName); P("n", n); W(" phase="); W(phase)
	END Head;

	PROCEDURE Now* (): LONGINT;
	(** Пост: монотонные часы машины в наносекундах; одни для всех процессов. *)
		VAR ts: Libc.timespec_t; sec: LONGINT;
	BEGIN
		IF Libc.clock_gettime(Libc.CLOCK_MONOTONIC, ts) # 0 THEN RETURN Kernel.Time() * 1000000 END;
		sec := ts.tv_sec;	(* i386: time_t — INTEGER, tv_sec * 10^9 переполнял INTEGER *)
		RETURN sec * 1000000000 + ts.tv_nsec
	END Now;

	PROCEDURE RssKb* (): LONGINT;
	(** Пост: резидентная память процесса в КБ (второе поле /proc/self/statm,
	   страницы по 4 КБ); 0 — файл не читается. *)
		VAR nm: ARRAY 24 OF SHORTCHAR; buf: ARRAY 128 OF BYTE; fd, len, i: INTEGER; x: LONGINT;
	BEGIN
		nm := "/proc/self/statm";
		fd := Libc.open(nm, Libc.O_RDONLY + Libc.O_CLOEXEC, {});
		IF fd < 0 THEN RETURN 0 END;
		len := SHORT(Libc.read(fd, S.ADR(buf), LEN(buf) - 1));
		IF Libc.close(fd) # 0 THEN END;
		i := 0;
		WHILE (i < len) & (buf[i] # ORD(" ")) DO INC(i) END;
		INC(i); x := 0;
		WHILE (i < len) & (buf[i] >= ORD("0")) & (buf[i] <= ORD("9")) DO
			x := x * 10 + (buf[i] - ORD("0")); INC(i)
		END;
		RETURN x * 4
	END RssKb;

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res);
		IF (res # 0) OR (s = "") THEN RETURN def END;
		Strings.StringToInt(s, x, res);
		IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE SetSeed* (x: LONGINT);
	(** Пред: 0 < x < 2147483647 — 20. Пост: ряд Rand начат с x. *)
	BEGIN
		ASSERT((x > 0) & (x < 2147483647), 20);
		seed := x
	END SetSeed;

	PROCEDURE Rand* (k: INTEGER): INTEGER;
	(** Пред: k > 0. Пост: число из 0 .. k-1; ряд задан зерном. *)
	BEGIN
		seed := seed * 48271 MOD 2147483647;
		RETURN SHORT(seed MOD k)
	END Rand;

	(* --- гистограмма задержек ---------------------------------------------------- *)

	PROCEDURE Reset*;
	(** Пост: гистограмма пуста. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO histN - 1 DO hist[i] := 0 END;
		hcount := 0; hmax := 0
	END Reset;

	PROCEDURE Rec* (ns: LONGINT);
	(** Пост: ns учтено. Корзина 4 * (e + 1) + k хранит числа из
	   [(4 + k) * 2^e, (5 + k) * 2^e), k = 0 .. 3; числа меньше 4 — корзины 0 .. 3. *)
		VAR e, i: INTEGER; x: LONGINT;
	BEGIN
		IF ns < 1 THEN ns := 1 END;
		IF ns > hmax THEN hmax := ns END;
		INC(hcount);
		IF ns < 4 THEN i := SHORT(ns)
		ELSE
			e := 0; x := ns;
			WHILE x >= 8 DO x := x DIV 2; INC(e) END;
			i := 4 * (e + 1) + SHORT(x - 4)
		END;
		INC(hist[i])
	END Rec;

	PROCEDURE Pct* (perMille: INTEGER): LONGINT;
	(** Пост: верхняя граница корзины, в которую попадает доля perMille / 1000
	   учтённых чисел, но не больше наибольшего; 0 — чисел нет. *)
		VAR i, e: INTEGER; want, sum, hi: LONGINT;
	BEGIN
		IF hcount = 0 THEN RETURN 0 END;
		want := (hcount * perMille + 999) DIV 1000; sum := 0; i := 0;
		WHILE (i < histN - 1) & (sum + hist[i] < want) DO INC(sum, hist[i]); INC(i) END;
		IF i < 4 THEN hi := i
		ELSE
			e := i DIV 4 - 1; hi := 5 + i MOD 4;
			WHILE e > 0 DO hi := hi * 2; DEC(e) END
		END;
		IF hi > hmax THEN hi := hmax END;
		RETURN hi
	END Pct;

	PROCEDURE Samples* (): LONGINT;
	(** Пост: сколько чисел учтено после Reset. *)
	BEGIN
		RETURN hcount
	END Samples;

	PROCEDURE Max* (): LONGINT;
	(** Пост: наибольшее учтённое число; 0 — чисел нет. *)
	BEGIN
		RETURN hmax
	END Max;

	PROCEDURE Lat;
	BEGIN
		P("samples", hcount); P("p50ns", Pct(500)); P("p99ns", Pct(990)); P("maxns", hmax)
	END Lat;

	(* --- акторы ------------------------------------------------------------------ *)

	PROCEDURE Handle (c: ActorCore.Context; m: Msg);
	BEGIN
		WITH m: Tick DO
			Rec(Now() - m.t0); DEC(m.left); INC(got)
		| m: Ball DO
			IF ~m.pong THEN m.pong := TRUE; c.Respond(m)
			ELSE
				IF m.t0 # 0 THEN Rec(Now() - m.t0); INC(trips) END;
				IF rallying THEN
					m.pong := FALSE; m.t0 := Now(); c.Tell(refs[Rand(count)], m)
				ELSE INC(parked)
				END
			END
		| m: Query DO c.Respond(answer)
		ELSE
		END
	END Handle;

	PROCEDURE (a: Plain) Receive (c: ActorCore.Context; m: Msg);
	BEGIN
		IF m IS ActorCore.Started THEN INC(starts) ELSE Handle(c, m) END
	END Receive;

	PROCEDURE NewPlain (): ActorCore.Actor;
		VAR a: Plain;
	BEGIN
		NEW(a); RETURN a
	END NewPlain;

	PROCEDURE (a: Stateful) Receive (c: ActorCore.Context; m: Msg);
	BEGIN
		IF m IS ActorCore.Started THEN INC(starts); c.BecomeStacked(active) END
	END Receive;

	PROCEDURE (b: Active) Receive (a: ActorCore.Actor; c: ActorCore.Context; m: Msg);
	BEGIN
		WITH a: Stateful DO
			INC(a.count); a.rec.last := a.count; INC(a.rec.sum, a.id); INC(touched)
		ELSE
		END;
		Handle(c, m)
	END Receive;

	PROCEDURE NewStateful (): ActorCore.Actor;
		VAR a: Stateful;
	BEGIN
		NEW(a); INC(ids); a.id := ids; a.rec.tag := "stress"; RETURN a
	END NewStateful;

	PROCEDURE (a: Collector) Receive (c: ActorCore.Context; m: Msg);
		VAR i: INTEGER;
	BEGIN
		WITH m: Go DO
			FOR i := 0 TO count - 1 DO c.Tell(refs[i], query) END
		| m: Answer DO INC(answers)
		ELSE
		END
	END Receive;

	PROCEDURE NewCollector (): ActorCore.Actor;
		VAR a: Collector;
	BEGIN
		NEW(a); RETURN a
	END NewCollector;

	(* --- фазы -------------------------------------------------------------------- *)

	PROCEDURE NextTick (): Tick;
	(* Пост: письмо-тик, которое никто не ждёт: из набора или новое. *)
		VAR m: Tick;
	BEGIN
		m := ticks[tk MOD slicePool]; INC(tk);
		IF m.left > 0 THEN NEW(m); INC(extra) END;
		RETURN m
	END NextTick;

	PROCEDURE Create;
	(* Пост: count акторов создано и каждый обработал Started; count < n —
	   куча вышла за budget. *)
		VAR p: ActorCore.Props; i: INTEGER; t0, heap0, ns: LONGINT; over: BOOLEAN;
	BEGIN
		IF gc THEN Kernel.Collect END;
		heap0 := Kernel.Allocated();
		IF mode = state THEN p := ActorCore.NewProps(NewStateful) ELSE p := ActorCore.NewProps(NewPlain) END;
		p.dedicated := mode = own;
		NEW(refs, n);
		t0 := Now(); i := 0; over := FALSE;
		WHILE (i < n) & ~over DO
			refs[i] := ActorCore.Spawn(NIL, p, ""); INC(i); created := i;
			IF i MOD 256 = 0 THEN
				Tasks.Yield;
				IF (i MOD 4096 = 0) & (Kernel.Used() > budget) THEN over := TRUE END
			END
		END;
		count := i;
		WHILE starts < count DO Tasks.Yield END;
		ns := Now() - t0;
		Head("create"); P("created", count); P("ms", ns DIV 1000000); P("nsPerActor", ns DIV count);
		IF over THEN W(" stop=budget") END;
		Console.WriteLn;
		IF gc THEN Kernel.Collect END;
		Head("mem"); P("heapBytes", Kernel.Allocated() - heap0);
		P("bytesPerActor", (Kernel.Allocated() - heap0) DIV count);
		P("usedMb", Kernel.Used() DIV 1048576); P("rssMb", RssKb() DIV 1024); P("tasks", Tasks.Count());
		Console.WriteLn
	END Create;

	PROCEDURE Collect;
		VAR r: INTEGER; t, fast, full: LONGINT;
	BEGIN
		FOR r := 1 TO rounds DO
			t := Now(); Kernel.FastCollect; fast := Now() - t;
			t := Now(); Kernel.Collect; full := Now() - t;
			Head("gc"); P("fastUs", fast DIV 1000); P("fullUs", full DIV 1000); Console.WriteLn
		END
	END Collect;

	PROCEDURE Sweep;
	(* Письмо каждому актору подряд, пачками по sweepBatch с уступкой. *)
		VAR r, i, j, k: INTEGER; t0, ns: LONGINT; m: Tick;
	BEGIN
		FOR r := 1 TO rounds DO
			Reset; got := 0; i := 0; t0 := Now();
			WHILE i < count DO
				k := MIN(sweepBatch, count - i);
				m := NextTick(); m.left := k; m.t0 := Now();
				FOR j := i TO i + k - 1 DO ActorCore.Tell(refs[j], m) END;
				INC(i, k); Tasks.Yield
			END;
			WHILE got < count DO Tasks.Yield END;
			ns := Now() - t0;
			Head("sweep"); P("ms", ns DIV 1000000); P("nsPerLetter", ns DIV count);
			P("lettersPerSec", LONG(count) * 1000000000 DIV ns); Lat; Console.WriteLn
		END
	END Sweep;

	PROCEDURE Paced;
	(* Письмо каждому актору раз в paceMs, равномерно: каждую миллисекунду
	   уходит столько писем, сколько положено к этому времени. *)
		VAR r, i, j, due, slices, maxSlice: INTEGER; t0, ns, round: LONGINT; m: Tick;
	BEGIN
		round := LONG(paceMs) * 1000000;
		FOR r := 1 TO rounds DO
			Reset; got := 0; i := 0; slices := 0; maxSlice := 0; t0 := Now();
			WHILE i < count DO
				ns := Now() - t0;
				IF ns >= round THEN due := count ELSE due := SHORT(LONG(count) * ns DIV round) END;
				IF due > i THEN
					m := NextTick(); m.left := due - i; m.t0 := Now();
					IF due - i > maxSlice THEN maxSlice := due - i END;
					FOR j := i TO due - 1 DO ActorCore.Tell(refs[j], m) END;
					i := due; INC(slices)
				END;
				IF i < count THEN Tasks.Sleep(1) END
			END;
			WHILE got < count DO Tasks.Yield END;
			ns := Now() - t0;
			Head("paced"); P("periodMs", paceMs); P("roundMs", ns DIV 1000000); P("slices", slices);
			P("maxSlice", maxSlice); Lat; Console.WriteLn;
			(* остаток периода — тишина, как у настоящей редкой нагрузки *)
			IF ns < round THEN Tasks.Sleep((round - ns) DIV 1000000) END
		END
	END Paced;

	PROCEDURE Rally;
	(* balls обменов «письмо случайному актору — ответ» идут rallyMs мс. *)
		VAR r, i, k: INTEGER; t0, ns: LONGINT; b: POINTER TO ARRAY OF Ball;
	BEGIN
		k := MIN(balls, count); NEW(b, k);
		FOR i := 0 TO k - 1 DO NEW(b[i]) END;
		FOR r := 1 TO rounds DO
			Reset; trips := 0; parked := 0; rallying := TRUE; t0 := Now();
			FOR i := 0 TO k - 1 DO
				b[i].pong := TRUE; b[i].t0 := 0; ActorCore.Tell(refs[Rand(count)], b[i])
			END;
			Tasks.Sleep(rallyMs);
			rallying := FALSE;
			WHILE parked < k DO Tasks.Yield END;
			ns := Now() - t0;
			Head("rally"); P("balls", k); P("ms", ns DIV 1000000); P("trips", trips);
			P("lettersPerSec", 2 * LONG(trips) * 1000000000 DIV ns); Lat; Console.WriteLn
		END
	END Rally;

	PROCEDURE Scatter;
	(* Один актор шлёт вопрос всем и собирает ответы. Первый круг растит
	   очереди ящиков; без сборки мусора за budget он не начинается. *)
		VAR r: INTEGER; t0, ns: LONGINT;
	BEGIN
		collector := ActorCore.Spawn(NIL, ActorCore.NewProps(NewCollector), "collector");
		r := 1;
		WHILE (r <= rounds) & ~short DO
			IF ~gc & (r = 1) & (Kernel.Used() + LONG(count) * replyBytes > budget) THEN
				short := TRUE; Head("scatter"); W(" stop=budget"); P("usedMb", Kernel.Used() DIV 1048576);
				Console.WriteLn
			ELSE
				answers := 0; t0 := Now();
				ActorCore.Tell(collector, go);
				WHILE answers < count DO Tasks.Yield END;
				ns := Now() - t0;
				Head("scatter"); P("ms", ns DIV 1000000); P("nsPerActor", ns DIV count);
				P("lettersPerSec", 2 * LONG(count) * 1000000000 DIV ns); Console.WriteLn
			END;
			INC(r)
		END
	END Scatter;

	PROCEDURE Ask;
	(* asks вопросов случайным акторам по очереди: цена Ask и его разброс. *)
		VAR r, i, bad: INTEGER; t0, t, ns: LONGINT; reply: Msg;
	BEGIN
		FOR r := 1 TO rounds DO
			Reset; bad := 0; t0 := Now();
			FOR i := 1 TO asks DO
				t := Now();
				IF ActorCore.Ask(refs[Rand(count)], query, 60000, reply) # ActorCore.ok THEN INC(bad) END;
				Rec(Now() - t)
			END;
			ns := Now() - t0;
			Head("ask"); P("asks", asks); P("bad", bad); P("nsPerAsk", ns DIV asks); Lat; Console.WriteLn
		END
	END Ask;

	PROCEDURE (d: Driver) Run;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO slicePool - 1 DO NEW(ticks[i]) END;
		NEW(query); NEW(answer); NEW(go); NEW(active);
		Create;
		IF count = n THEN
			IF gc THEN Collect END;
			Sweep; Paced; Rally; Scatter; Ask;
			IF gc THEN Collect END;
			Head("done"); IF short THEN P("ok", 0) ELSE P("ok", 1) END; P("extraTicks", extra); P("deadLetters", ActorCore.deadLetters);
			P("rssMb", RssKb() DIV 1024);
			IF mode = state THEN P("touched", touched) END;
			Console.WriteLn
		END;
		done := TRUE
	END Run;

	PROCEDURE Run*;
	(** Одна ступень стресс-теста; параметры — в описании модуля. Процесс
		завершается сам: код 0 — ступень прошла или остановлена пределом
		BUDGETMB, код 3 — задача ступени кончилась трапом (нет памяти или стека). *)
		VAR d: Driver; s: ARRAY 16 OF CHAR; res: INTEGER;
	BEGIN
		Dialog.GetPar("MODE", s, res);
		IF res # 0 THEN s := "plain" END;
		IF s = "state" THEN mode := state ELSIF s = "own" THEN mode := own ELSE mode := plain; s := "plain" END;
		modeName := s$;
		n := GetInt("N", 10000); ASSERT(n > 0, 20);
		exec := GetInt("EXEC", 4);
		gc := GetInt("GC", 1) # 0;
		budget := LONG(GetInt("BUDGETMB", 1024)) * 1048576;
		rounds := GetInt("ROUNDS", 3); paceMs := GetInt("PACEMS", 1000); rallyMs := GetInt("RALLYMS", 1000);
		balls := GetInt("BALLS", 1000); asks := GetInt("ASKS", 2000);
		seed := 20261130; done := FALSE; failed := FALSE; short := FALSE;
		IF ~gc THEN Kernel.blockCollect := TRUE END;
		ActorRun.Start(exec);
		NEW(d); Tasks.Start(d);
		WHILE ~done & ~(Tasks.State(d) IN {Tasks.Finished, Tasks.Cancelled}) DO Services.actionHook.Step END;
		IF ~done THEN
			Head("fail"); P("created", created); P("usedMb", Kernel.Used() DIV 1048576);
			P("rssMb", RssKb() DIV 1024); P("tasks", Tasks.Count()); Console.WriteLn;
			Kernel.Quit(3)
		END;
		Kernel.Quit(0)
	END Run;

BEGIN
	seed := 20261130
END Actor_devStress.

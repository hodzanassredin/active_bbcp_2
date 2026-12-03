MODULE Dev_devProfLin;
(** Выборочный профилировщик Linux (DevProfiler__Lin, ADR 0086).

	Проверяется на настоящем таймере SIGPROF и на заданных вручную стеках:
	- счёт: выборки идут, почти все — в горячей процедуре Hot; после Stop счёт стоит;
	- цепочка кадров: стек выборки в Hot — Outer;Mid;Hot (корень слева), а не одна процедура;
	- таблица стеков: одинаковые стеки складываются, разные нет, переполнение считается в StacksLost,
	  глубина обрезает внешние кадры;
	- Find: адрес процедуры даёт её номер, адрес вне модулей — -1;
	- выгрузка WriteFolded: строки «Mod.Proc;Mod.Proc N».
	Порчи (PROF_MUT=n, DevProfiler__Lin.mutations n = 0..3): тесты на них обязаны стать красными
	(tools/prof-mut.sh): 0 — кадры не обходятся, 1 — Stop не гасит таймер, 2 — все выборки приписаны одной нити
	(последнюю ловит Actor_devVProf: нити исполнителя ActorV). *)

	IMPORT S := SYSTEM, Libc := LinLibc, Strings, DevProfiler, DevProfiler__Lin, UnitAssert;

	CONST
		me = "Dev_devProfLin";

	TYPE
		Proc = PROCEDURE;

	VAR
		sink: LONGINT;

	PROCEDURE EnvMut (): SET;
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		s := "PROF_MUT";
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(s)));
		IF p = NIL THEN RETURN {} END;
		n := 0; i := 0;
		WHILE (p[i] >= "0") & (p[i] <= "9") DO n := n * 10 + ORD(p[i]) - ORD("0"); INC(i) END;
		IF i = 0 THEN RETURN {} END;
		RETURN {n}
	END EnvMut;

	PROCEDURE CpuMs (): LONGINT;
		VAR tp: Libc.timespec_t; res: INTEGER;
	BEGIN
		res := Libc.clock_gettime(Libc.CLOCK_PROCESS_CPUTIME_ID, tp);
		RETURN tp.tv_sec * 1000 + tp.tv_nsec DIV 1000000
	END CpuMs;

	PROCEDURE Hot (ms: INTEGER);
		(* ms миллисекунд процессорного времени в арифметике; часы — раз в 200000 шагов, чтобы выборки не падали в libc *)
		VAR t0: LONGINT; x, i: INTEGER;
	BEGIN
		t0 := CpuMs(); x := 1;
		WHILE CpuMs() - t0 < ms DO
			FOR i := 1 TO 200000 DO x := x DIV 2 + i END	(* без переполнения: на i386 оно трапает *)
		END;
		sink := x
	END Hot;

	PROCEDURE Mid (ms: INTEGER);
	BEGIN
		Hot(ms); sink := sink + 1
	END Mid;

	PROCEDURE Outer (ms: INTEGER);
	BEGIN
		Mid(ms); sink := sink + 2
	END Outer;

	PROCEDURE Hot0; BEGIN sink := sink + 1 END Hot0;
	PROCEDURE Mid0; BEGIN sink := sink + 2 END Mid0;
	PROCEDURE Outer0; BEGIN sink := sink + 3 END Outer0;
	PROCEDURE Other0; BEGIN sink := sink + 4 END Other0;

	PROCEDURE Setup;
	BEGIN
		DevProfiler__Lin.mutations := EnvMut()
	END Setup;

	PROCEDURE Begin (depth: INTEGER);
	BEGIN
		DevProfiler.SetModuleList(me);
		DevProfiler.SetStackDepth(depth);
		DevProfiler__Lin.SetPeriod(1000);
		DevProfiler.Start
	END Begin;

	PROCEDURE EndsWith (IN s, tail: ARRAY OF CHAR): BOOLEAN;
		VAR n, m, i: INTEGER;
	BEGIN
		n := LEN(s$); m := LEN(tail$);
		IF n < m THEN RETURN FALSE END;
		i := 0; WHILE (i < m) & (s[n - m + i] = tail[i]) DO INC(i) END;
		RETURN i = m
	END EndsWith;

	PROCEDURE Sum (IN tail: ARRAY OF CHAR): INTEGER;
		(* число выборок в стеках, кончающихся на tail *)
		VAR i, c, total: INTEGER; line: ARRAY 4096 OF CHAR;
	BEGIN
		total := 0;
		FOR i := 0 TO DevProfiler.stSlots - 1 DO
			DevProfiler.Stack(i, line, c);
			IF (c > 0) & EndsWith(line, tail) THEN INC(total, c) END
		END;
		RETURN total
	END Sum;

	(* --- счёт --- *)

	PROCEDURE TestProcSamples*;
		VAR inM, outM, a, b: INTEGER;
	BEGIN
		Setup;
		Begin(8);
		Outer(400);
		DevProfiler.Stop;
		DevProfiler.Samples(inM, outM);
		UnitAssert.True(inM >= 20, "выборки идут: за 400 мс процессорного времени не меньше 20 в модуле");
		UnitAssert.True(Sum(".Hot") * 10 >= inM * 8, "не меньше 80% выборок — в Hot");
		DevProfiler.Samples(a, b);
		Outer(150);	(* после Stop счёт стоит *)
		DevProfiler.Samples(inM, outM);
		UnitAssert.EqualInt(a + b, inM + outM, "после Stop выборки не копятся");
		DevProfiler.Reset
	END TestProcSamples;

	(* --- цепочка кадров --- *)

	PROCEDURE TestProcChain*;
		VAR inM, outM: INTEGER;
	BEGIN
		Setup;
		Begin(8);
		Outer(400);
		DevProfiler.Stop;
		DevProfiler.Samples(inM, outM);
		UnitAssert.True(inM >= 20, "выборки идут");
		UnitAssert.True(Sum(me + ".Outer;" + me + ".Mid;" + me + ".Hot") * 10 >= inM * 8,
			"стек выборки в Hot — Outer;Mid;Hot (корень слева)");
		UnitAssert.EqualInt(0, SHORT(DevProfiler.StacksLost()), "таблица стеков не переполнена");
		DevProfiler.Reset
	END TestProcChain;

	PROCEDURE TestProcDepthCut*;
		(* глубина 2: цепочка обрезана — в стеке Mid;Hot, Outer нет *)
		VAR inM, outM: INTEGER;
	BEGIN
		Setup;
		Begin(2);
		Outer(300);
		DevProfiler.Stop;
		DevProfiler.Samples(inM, outM);
		UnitAssert.True(inM >= 15, "выборки идут");
		UnitAssert.True(Sum(me + ".Mid;" + me + ".Hot") * 10 >= inM * 8, "стек глубины 2 — Mid;Hot");
		UnitAssert.EqualInt(0, Sum(me + ".Outer;" + me + ".Mid;" + me + ".Hot"), "кадров глубже заказанной глубины нет");
		DevProfiler.Reset
	END TestProcDepthCut;

	(* --- таблица стеков на заданных данных --- *)

	PROCEDURE TestProcStackTable*;
		VAR p: Proc; hot, mid, outer, other, c, i, n, lines: INTEGER; st: ARRAY 4 OF INTEGER; line: ARRAY 4096 OF CHAR;
	BEGIN
		Setup;
		Begin(3); DevProfiler.Stop;	(* таблицы собраны, таймер стоит: дальше счёт только наш *)
		p := Hot0; hot := DevProfiler.Find(S.VAL(S.ADDRESS, p));
		UnitAssert.True(hot >= 0, "Find: адрес процедуры модуля даёт её номер");
		UnitAssert.EqualInt(-1, DevProfiler.Find(S.VAL(S.ADDRESS, 16)), "Find: адрес вне модулей — -1");
		p := Mid0; mid := DevProfiler.Find(S.VAL(S.ADDRESS, p));
		p := Outer0; outer := DevProfiler.Find(S.VAL(S.ADDRESS, p));
		p := Other0; other := DevProfiler.Find(S.VAL(S.ADDRESS, p));
		UnitAssert.True((mid >= 0) & (outer >= 0) & (other >= 0), "Find: все четыре процедуры найдены");
		st[0] := hot; st[1] := mid; st[2] := outer;
		FOR i := 1 TO 5 DO DevProfiler.CountStack(st, 3) END;
		DevProfiler.CountStack(st, 2);	(* тот же лист, короче — другой стек *)
		st[1] := other;
		DevProfiler.CountStack(st, 3);
		DevProfiler.CountStack(st, 7);	(* глубже заказанной глубины 3: обрезан до 3, тот же стек *)
		UnitAssert.EqualInt(3, DevProfiler.StackCount(), "три разных стека");
		n := 0; lines := 0;
		FOR i := 0 TO DevProfiler.stSlots - 1 DO
			DevProfiler.Stack(i, line, c);
			IF c > 0 THEN INC(lines); INC(n, c) END
		END;
		UnitAssert.EqualInt(3, lines, "Stack отдаёт три строки");
		UnitAssert.EqualInt(8, n, "сумма счётчиков стеков равна числу выборок");
		DevProfiler.Reset
	END TestProcStackTable;

	PROCEDURE TestProcStackFull*;
		(* все загруженные модули, глубина 2: различных пар процедур больше, чем мест в таблице; лишние идут в StacksLost, листья считаются *)
		VAR i, n, a, b: INTEGER; st: ARRAY 2 OF INTEGER;
	BEGIN
		Setup;
		DevProfiler.Reset;
		DevProfiler.SetStackDepth(2);
		DevProfiler.Start; DevProfiler.Stop;
		n := DevProfiler.Procs();
		UnitAssert.True(n >= 100, "в загруженных модулях не меньше 100 процедур");
		DevProfiler.Samples(a, b);
		FOR i := 0 TO DevProfiler.stSlots + 99 DO
			st[0] := i MOD n; st[1] := i DIV n; DevProfiler.CountStack(st, 2)	(* разные пары: n >= 100, пар больше мест *)
		END;
		UnitAssert.EqualInt(DevProfiler.stSlots, DevProfiler.StackCount(), "таблица заполнена");
		UnitAssert.EqualInt(100, SHORT(DevProfiler.StacksLost()), "сверх таблицы — в StacksLost");
		DevProfiler.Samples(a, b);
		UnitAssert.True(a >= DevProfiler.stSlots + 100, "листья посчитаны и когда стек не поместился");
		DevProfiler.Reset
	END TestProcStackFull;

	(* --- выгрузка --- *)

	PROCEDURE TestProcFolded*;
		VAR res, i, pos: INTEGER; f: Libc.PtrFILE; buf: ARRAY 4096 OF SHORTCHAR; rn: LONGINT;
			s: ARRAY 4096 OF CHAR; name: ARRAY 64 OF CHAR; u: ARRAY 64 OF SHORTCHAR;
	BEGIN
		Setup;
		Begin(8);
		Outer(300);
		DevProfiler.Stop;
		name := "/tmp/dev_devproflin.folded";
		DevProfiler__Lin.WriteFolded(name, res);
		UnitAssert.EqualInt(0, res, "файл записан");
		u := "/tmp/dev_devproflin.folded";
		f := Libc.fopen(S.VAL(Libc.PtrSTR, S.ADR(u)), "r");
		UnitAssert.True(f # 0, "файл читается");
		IF f # 0 THEN
			rn := Libc.fread(S.ADR(buf), 1, LEN(buf) - 1, f); buf[SHORT(rn)] := 0X;
			i := Libc.fclose(f);
			s := buf$;
			UnitAssert.True(rn > 0, "файл не пуст");
			Strings.Find(s, me + ".Outer;" + me + ".Mid;" + me + ".Hot ", 0, pos);
			UnitAssert.True(pos >= 0, "в файле есть строка «Outer;Mid;Hot N»")
		END;
		i := Libc.remove(S.VAL(Libc.PtrSTR, S.ADR(u)));
		DevProfiler.Reset
	END TestProcFolded;

	(* --- нити --- *)

	PROCEDURE TestProcThreadsTable*;
		(* таблица нитей: до первой выборки пуста; ThreadSamples вне границ — 0 *)
		VAR inM, outM: INTEGER;
	BEGIN
		Setup;
		Begin(4);
		Outer(200);
		DevProfiler.Stop;
		DevProfiler.Samples(inM, outM);
		UnitAssert.EqualInt(1, DevProfiler__Lin.Threads(), "одна нить — одна строка таблицы");
		UnitAssert.EqualInt(inM + outM, DevProfiler__Lin.ThreadSamples(0), "выборки единственной нити — все выборки");
		UnitAssert.EqualInt(0, DevProfiler__Lin.ThreadSamples(5), "вне таблицы — 0");
		DevProfiler.Reset
	END TestProcThreadsTable;

END Dev_devProfLin.

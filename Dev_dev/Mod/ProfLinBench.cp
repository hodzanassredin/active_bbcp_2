MODULE Dev_devProfLinBench;
(** Накладные расходы выборочного профилировщика Linux (ADR 0086): одна и та же арифметика без профилировщика и с ним
	при периоде 1000, 250 и 100 мкс (ядро округляет период до своего тика), глубина стека 16 и 1. Печатает минимум
	из 7 прогонов по 300 мс, мс, и число выборок. Запуск: echo 'Dev_devProfLinBench.Run' | tools/run64.sh *)

	IMPORT Console, Strings, Libc := LinLibc, DevProfiler, DevProfiler__Lin;

	VAR sink: LONGINT;

	PROCEDURE NowNs (): LONGINT;
		VAR tp: Libc.timespec_t; res: INTEGER;
	BEGIN
		res := Libc.clock_gettime(Libc.CLOCK_MONOTONIC, tp);
		RETURN tp.tv_sec * 1000000000 + tp.tv_nsec
	END NowNs;

	PROCEDURE Work (n: INTEGER);
		VAR i, j: INTEGER; x: LONGINT;
	BEGIN
		x := 1;
		FOR j := 1 TO n DO FOR i := 1 TO 1000000 DO x := x * 3 + i END END;
		sink := x
	END Work;

	PROCEDURE Num (x: LONGINT);
		VAR s: ARRAY 24 OF CHAR;
	BEGIN Strings.IntToString(x, s); Console.WriteStr(s)
	END Num;

	PROCEDURE One (us, depth: INTEGER);
		VAR rep: INTEGER; t0, best: LONGINT; a, b, smp: INTEGER;
	BEGIN
		best := MAX(LONGINT); smp := 0;
		FOR rep := 1 TO 7 DO
			IF us > 0 THEN
				DevProfiler.SetModuleList("Dev_devProfLinBench");
				DevProfiler.SetStackDepth(depth);
				DevProfiler__Lin.SetPeriod(us);
				DevProfiler.Start
			END;
			t0 := NowNs();
			Work(150);
			t0 := NowNs() - t0;
			IF us > 0 THEN DevProfiler.Stop; DevProfiler.Samples(a, b); smp := a + b; DevProfiler.Reset END;
			IF t0 < best THEN best := t0 END
		END;
		Console.WriteStr("BENCH profiler period-us "); Num(us); Console.WriteStr(" depth "); Num(depth);
		Console.WriteStr(" ms "); Num(best DIV 1000000); Console.WriteStr(" samples "); Num(smp); Console.WriteLn
	END One;

	PROCEDURE Run*;
	BEGIN
		One(0, 0); One(1000, 1); One(1000, 16); One(250, 16); One(100, 16); One(0, 0)
	END Run;

END Dev_devProfLinBench.

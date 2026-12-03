MODULE Actor_devVProfBenchSamp;
(** Включает выборочный профилировщик Linux на время замера Actor_devVProfBench (ADR 0080); грузится по BENCH_SAMP=1. *)
	IMPORT DevProfiler, DevProfiler__Lin, Console, Strings, Bench := Actor_devVProfBench;

	PROCEDURE On (on: BOOLEAN);
		VAR a, b: INTEGER; s: ARRAY 24 OF CHAR;
	BEGIN
		IF on THEN
			DevProfiler.SetModuleList("ActorV Actor_devVProfBench");
			DevProfiler.SetStackDepth(16);
			DevProfiler__Lin.SetPeriod(1000);
			DevProfiler.Start
		ELSE
			DevProfiler.Stop;
			DevProfiler.Samples(a, b);
			Console.WriteStr("BENCH   samples "); Strings.IntToString(a + b, s); Console.WriteStr(s);
			Console.WriteStr(" stacks "); Strings.IntToString(DevProfiler.StackCount(), s); Console.WriteStr(s);
			Console.WriteStr(" threads "); Strings.IntToString(DevProfiler__Lin.Threads(), s); Console.WriteStr(s);
			Console.WriteStr(" overlaps "); Strings.IntToString(SHORT(DevProfiler__Lin.Lost()), s); Console.WriteStr(s);
			Console.WriteLn;
			DevProfiler.Reset
		END
	END On;

BEGIN
	Bench.hookSamp := On
END Actor_devVProfBenchSamp.

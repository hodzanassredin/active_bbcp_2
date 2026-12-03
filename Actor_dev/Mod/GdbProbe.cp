MODULE Actor_devGdbProbe;
(** ОПЫТНЫЙ МОДУЛЬ, не тест и не библиотека: цели для отладки BlackBox отладчиком ОС (docs/debugging-gdb.md).
	Каждая команда доводит процесс до известной точки; tools/gdb-probe.sh проверяет по ним gdb-скрипт
	tools/gdb/bb.py.
	  Actor_devGdbProbe.Nil — чтение по NIL в процедуре Deep2 (SIGSEGV, трап 203);
	  Actor_devGdbProbe.Halt — HALT(77) в Deep2 (SIGILL, трап 77);
	  Actor_devGdbProbe.Div — деление на нуль в Deep2 (SIGFPE, трап 139);
	  Actor_devGdbProbe.Spin — вечный цикл с паузами в Deep2 (прервать Ctrl-C: SIGINT);
	  Actor_devGdbProbe.Workers — N рабочих нитей исполнителя ActorV (--THREADS=N, 2), актор на рабочей нити
	  падает в Crash (трап под надзором), затем вечное ожидание — нити видны в info threads. *)

	IMPORT Kernel, Console, Dialog, Libc := LinLibc, Thr := LinThreads, ActorV;

	TYPE
		Boom = RECORD (ActorV.Msg) x: INTEGER END;
		Echo = RECORD (ActorV.State) n: INTEGER END;

	VAR
		nilp: POINTER TO RECORD x: INTEGER END;
		zero: INTEGER;
		mode: INTEGER;

	PROCEDURE Deep2;
		VAR x, y: INTEGER; r: INTEGER;
	BEGIN
		CASE mode OF
		| 0: x := nilp.x
		| 1: HALT(77)
		| 2: y := 1; x := y DIV zero
		| 3: LOOP r := Thr.usleep(10000) END
		END
	END Deep2;

	PROCEDURE Deep1;
	BEGIN
		Deep2
	END Deep1;

	PROCEDURE Go (m: INTEGER);
	BEGIN
		mode := m; zero := 0; nilp := NIL;
		Console.WriteStr("Actor_devGdbProbe: start"); Console.WriteLn;
		Deep1
	END Go;

	PROCEDURE Nil*; BEGIN Go(0) END Nil;
	PROCEDURE Halt*; BEGIN Go(1) END Halt;
	PROCEDURE Div*; BEGIN Go(2) END Div;
	PROCEDURE Spin*; BEGIN Go(3) END Spin;

	PROCEDURE Crash;
	BEGIN
		HALT(78)
	END Crash;

	PROCEDURE (VAR s: Echo) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: Boom DO
			IF m.x = 1 THEN Crash ELSE INC(s.n) END
		ELSE
		END
	END Receive;

	PROCEDURE Workers*;
		VAR n, res, r, i: INTEGER; k: ActorV.Kind; sample: Echo; a, none: ActorV.Ref; m: Boom; ok: BOOLEAN; s: ARRAY 16 OF CHAR;
	BEGIN
		n := 2; Dialog.GetPar("THREADS", s, res);
		IF res = 0 THEN
			n := 0; i := 0;
			WHILE (s[i] >= "0") & (s[i] <= "9") DO n := n * 10 + ORD(s[i]) - ORD("0"); INC(i) END
		END;
		IF n < 1 THEN n := 2 END;
		ActorV.RegisterKind(sample, k, res); ASSERT(res = ActorV.ok, 100);
		IF ~ActorV.StartWorkers(n) THEN Console.WriteStr("Actor_devGdbProbe: нет рабочих нитей"); Console.WriteLn; RETURN END;
		ActorV.Clear(none); ok := ActorV.Spawn(k, none, a);
		m.x := 0; ok := ActorV.Tell(a, m);
		m.x := 1; ok := ActorV.Tell(a, m);
		IF ActorV.Quiesce(5000) THEN END;
		Console.WriteStr("Actor_devGdbProbe: workers ready"); Console.WriteLn;
		LOOP r := Thr.usleep(10000) END
	END Workers;

END Actor_devGdbProbe.

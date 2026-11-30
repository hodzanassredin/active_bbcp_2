MODULE Obx_devAntsGui;
(** Проверка окна ObxAntsView в живом BlackBox: tools/test-ants-gui.sh.

	Команда Run (хук --BB_RUN) вызывает те же команды, что ссылки
	страницы примера, и ждёт, пока окно покажет результат: три узла со
	всеми муравьями, вступление двух узлов с переездом стад, убийство
	и выход узла. Итог — строка «ObxAntsGui: ok=1» и выход из процесса.
	В строке каждого шага — число кадров окна и среднее время кадра с
	прошлого шага.

	Параметры: --ANTS и --HERDS — числа муравьёв и стад (60 и 60);
	--SHOTS=<каталог> — после каждого шага снять экран в
	<каталог>/<шаг>.xwd (xwd -root; нужен DISPLAY), а когда окно покажет
	первый переезд стада к первому новому узлу — ещё и
	node-added-moving.xwd; --HOLD=<мс> — выдержка перед снимком. Мышь не
	эмулируется. *)

	IMPORT Kernel, Services, Dialog, Console, Strings, AsyncComputon, ObxAntsView;

	CONST
		stepLimit = 60000;	(* мс на один шаг сценария *)
		settleMs = 1500;	(* переездов нет дольше — стада разошлись *)

	TYPE
		Script = POINTER TO RECORD (Services.Action) END;

	VAR
		phase, ants, hold: INTEGER;
		since, doneAt, framesAt, drawAt, lineAt: LONGINT; midShot: BOOLEAN;
		movesBefore, movesSeen: INTEGER; movesAt: LONGINT;	(* movesAt — когда число переездов менялось в последний раз *)
		shots: ARRAY 256 OF CHAR;
		waitShot, shotDone: BOOLEAN; shotName: ARRAY 32 OF CHAR; pause: INTEGER;

	PROCEDURE Total (): INTEGER;
		VAR s, n: INTEGER;
	BEGIN
		n := 0;
		FOR s := 0 TO 7 DO INC(n, ObxAntsView.Count(s)) END;
		RETURN n
	END Total;

	PROCEDURE Line (IN text: ARRAY OF CHAR);
		VAR s, d: ARRAY 256 OF CHAR; i: INTEGER;
	BEGIN
		s := "ObxAntsGui: " + text + ":";
		FOR i := 0 TO 7 DO
			IF ObxAntsView.Count(i) > 0 THEN
				Strings.IntToString(i, d); s := s + " N" + d;
				Strings.IntToString(ObxAntsView.Count(i), d); s := s + "=" + d
			END
		END;
		Strings.IntToString(ObxAntsView.moves, d); s := s + " moves=" + d;
		Strings.IntToString(ObxAntsView.food, d); s := s + " food=" + d;
		(* кадры с прошлой строки: сколько в секунду и сколько миллисекунд на кадр *)
		IF (ObxAntsView.frames > framesAt) & (Services.Ticks() > lineAt) THEN
			Strings.IntToString((ObxAntsView.frames - framesAt) * 1000 DIV (Services.Ticks() - lineAt), d);
			s := s + " fps=" + d;
			Strings.IntToString((ObxAntsView.drawMs - drawAt) DIV (ObxAntsView.frames - framesAt), d);
			s := s + " frame_ms=" + d
		END;
		framesAt := ObxAntsView.frames; drawAt := ObxAntsView.drawMs; lineAt := Services.Ticks();
		Console.WriteStr(s); Console.WriteLn
	END Line;

	PROCEDURE Shot (IN name: ARRAY OF CHAR);
		VAR pid: INTEGER; lf: ARRAY 2 OF CHAR;
	BEGIN
		IF shots = "" THEN RETURN END;
		lf[0] := 0AX; lf[1] := 0X;
		AsyncComputon.Launch("/usr/bin/xwd", "-root" + lf + "-silent" + lf + "-out" + lf + shots + "/" + name + ".xwd",
			"", "", pid)
	END Shot;

	PROCEDURE Call (IN cmd: ARRAY OF CHAR);
		VAR res: INTEGER;
	BEGIN
		Dialog.Call(cmd, "", res);
		IF res # 0 THEN Console.WriteStr("ObxAntsGui: ok=0 command failed " + cmd); Console.WriteLn; Kernel.Quit(1) END
	END Call;

	PROCEDURE Fail (IN what: ARRAY OF CHAR);
	BEGIN
		Line("timeout " + what);
		Call("ObxAntsView.Stop");
		Console.WriteStr("ObxAntsGui: ok=0"); Console.WriteLn;
		Kernel.Quit(1)
	END Fail;

	PROCEDURE Next (IN name: ARRAY OF CHAR);
	(* Шаг пройден: выдержка, снимок, следующий шаг. *)
	BEGIN
		Line(name);
		waitShot := TRUE; shotDone := FALSE; shotName := name$; doneAt := Services.Ticks()
	END Next;

	PROCEDURE (a: Script) Do;
		VAR now: LONGINT; n: INTEGER;
	BEGIN
		now := Services.Ticks();
		IF waitShot THEN
			IF (now - doneAt >= hold) & ~shotDone THEN Shot(shotName); shotDone := TRUE END;
			IF now - doneAt >= hold + pause THEN	(* снимок успевает до следующей команды *)
				waitShot := FALSE; INC(phase); since := now;
				CASE phase OF
				| 1: movesBefore := ObxAntsView.moves; Call("ObxAntsView.AddNode"); midShot := FALSE
				| 2: movesBefore := ObxAntsView.moves; Call("ObxAntsView.AddNode"); midShot := FALSE
				| 3: Call("ObxAntsView.KillNode")
				| 4: Call("ObxAntsView.RemoveNode")
				| 5: Call("ObxAntsView.Stop")
				ELSE
				END
			END
		ELSE
			n := ObxAntsView.Nodes();
			IF ObxAntsView.moves # movesSeen THEN movesSeen := ObxAntsView.moves; movesAt := now END;
			CASE phase OF
			| 0: IF (n = 3) & (Total() = ants) THEN Next("three-nodes") END
			| 1:
				IF ~midShot & (ObxAntsView.moves - movesBefore > 0) THEN	(* стада в полёте *)
					midShot := TRUE; Shot("node-added-moving")
				END;
				IF (n = 4) & (Total() = ants) & (ObxAntsView.Herds(3) > 0)
					& (ObxAntsView.moves - movesBefore >= ObxAntsView.Herds(3)) & (now - movesAt > settleMs) THEN
					Next("node-added")
				END
			| 2: IF (n = 5) & (Total() = ants) & (ObxAntsView.Herds(4) > 0)
					& (ObxAntsView.moves - movesBefore >= ObxAntsView.Herds(4)) & (now - movesAt > settleMs) THEN
					Next("second-node-added")
				END
			| 3: IF (n = 4) & (Total() = ants) & (ObxAntsView.Count(4) = 0) & (now - movesAt > settleMs) THEN Next("node-killed") END
			| 4: IF (n = 3) & (Total() = ants) & (ObxAntsView.Count(3) = 0) & (now - movesAt > settleMs) THEN Next("node-left") END
			| 5: IF (n = 0) & (now - since > 2500) THEN
					Line("stopped");
					Console.WriteStr("ObxAntsGui: ok=1"); Console.WriteLn; Kernel.Quit(0)
				END
			END;
			IF now - since > stepLimit THEN Fail("in phase") END
		END;
		Services.DoLater(a, Services.Ticks() + 100)
	END Do;

	PROCEDURE Run*;
	(** Сценарий окна; вызывается хуком --BB_RUN до главного цикла. *)
		VAR a: Script; s: ARRAY 32 OF CHAR; res: INTEGER;
	BEGIN
		Dialog.GetPar("SHOTS", shots, res); IF res # 0 THEN shots := "" END;
		Dialog.GetPar("HOLD", s, res); hold := 0;
		IF res = 0 THEN Strings.StringToInt(s, hold, res); IF res # 0 THEN hold := 0 END END;
		Dialog.GetPar("ANTS", s, res); ants := 60;
		IF res = 0 THEN Strings.StringToInt(s, ants, res); IF res # 0 THEN ants := 60 END END;
		Dialog.GetPar("PAGE", s, res);
		IF res = 0 THEN Call("StdCmds.OpenDoc('Obx/Docu/ru/Ants.odc')") END;
		pause := 0; IF shots # "" THEN pause := 1200 END;
		phase := 0; waitShot := FALSE; midShot := TRUE; since := Services.Ticks();
		framesAt := 0; drawAt := 0; lineAt := since; movesSeen := 0; movesAt := since;
		Call("ObxAntsView.Start");
		NEW(a); Services.DoLater(a, Services.Ticks() + 100)
	END Run;

END Obx_devAntsGui.

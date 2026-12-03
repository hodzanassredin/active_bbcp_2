MODULE Obx_devTrafficGui;
(** Проверка окна ObxTrafficView в живом BlackBox: tools/test-life-gui.sh.

	Команда Run (хук --BB_RUN) вызывает ObxTrafficView.Start и ждёт, пока
	окно нарисует кадры и мир пройдёт шаги (2000 машин, 5 с замера кадров/с). Итог — строка «ObxTrafficGui: ok=1» и выход из процесса. Мышь
	не эмулируется. *)

	IMPORT Kernel, Services, Dialog, Console, Strings, ObxTrafficView;

	CONST
		needSteps = 60; needFrames = 10; limitMs = 60000;
		windowMs = 5000;	(* окно замера кадров/с *)
		minFpsX10 = 350;	(* порог: 35 кадров/с (после ADR 0069 исполнитель держит около 60) *)

	TYPE
		Script = POINTER TO RECORD (Services.Action) END;

	VAR
		since: LONGINT; first: LONGINT; t0: LONGINT; frames0: INTEGER;

	PROCEDURE Say (IN what: ARRAY OF CHAR; x: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, d); Console.WriteStr("ObxTrafficGui: " + what + "="); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE (a: Script) Do;
		VAR now: LONGINT; res, fps: INTEGER;
	BEGIN
		now := Services.Ticks();
		IF (t0 = 0) & (ObxTrafficView.frames >= needFrames) THEN t0 := now; frames0 := ObxTrafficView.frames END;
		IF (t0 # 0) & (now - t0 >= windowMs) & (ObxTrafficView.Steps() >= needSteps) THEN
			fps := (ObxTrafficView.frames - frames0) * 10000 DIV SHORT(now - t0);
			Say("steps", ObxTrafficView.Steps()); Say("frames", ObxTrafficView.frames);
			Say("threads", ObxTrafficView.Threads());
			Say("fps_x10", fps);
			Dialog.Call("ObxTrafficView.Stop", "", res);
			IF fps < minFpsX10 THEN Console.WriteStr("ObxTrafficGui: ok=0 slow")
			ELSE Console.WriteStr("ObxTrafficGui: ok=1")
			END;
			Console.WriteLn; Kernel.Quit(0)
		ELSIF now - since > limitMs THEN
			Say("steps", ObxTrafficView.Steps()); Say("frames", ObxTrafficView.frames);
			Console.WriteStr("ObxTrafficGui: ok=0 timeout"); Console.WriteLn; Kernel.Quit(1)
		ELSE Services.DoLater(a, now + 100)
		END
	END Do;

	PROCEDURE Run*;
		VAR a: Script; res: INTEGER;
	BEGIN
		t0 := 0;
		Dialog.Call("ObxTrafficView.Start", "", res);
		IF res # 0 THEN Console.WriteStr("ObxTrafficGui: ok=0 command failed"); Console.WriteLn; Kernel.Quit(1) END;
		since := Services.Ticks(); first := 0;
		NEW(a); Services.DoLater(a, Services.Ticks() + 100)
	END Run;

END Obx_devTrafficGui.

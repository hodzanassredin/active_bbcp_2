MODULE Obx_devLifeGui;
(** Проверка окна ObxLifeView в живом BlackBox: tools/test-life-gui.sh.

	Команда Run (хук --BB_RUN) вызывает ObxLifeView.Start и ждёт, пока
	окно нарисует кадры и мир пройдёт шаги; число частиц в окне не
	меняется. Итог — строка «ObxLifeGui: ok=1» и выход из процесса. Мышь
	не эмулируется. *)

	IMPORT Kernel, Services, Dialog, Console, Strings, ObxLifeView;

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
		Strings.IntToString(x, d); Console.WriteStr("ObxLifeGui: " + what + "="); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE (a: Script) Do;
		VAR now: LONGINT; res, fps: INTEGER;
	BEGIN
		now := Services.Ticks();
		IF first = 0 THEN first := ObxLifeView.total END;
		IF (t0 = 0) & (ObxLifeView.frames >= needFrames) THEN t0 := now; frames0 := ObxLifeView.frames END;
		IF (t0 # 0) & (now - t0 >= windowMs) & (ObxLifeView.step >= needSteps) THEN
			fps := (ObxLifeView.frames - frames0) * 10000 DIV SHORT(now - t0);
			Say("steps", ObxLifeView.step); Say("frames", ObxLifeView.frames); Say("particles", ObxLifeView.total);
			Say("fps_x10", fps);
			Dialog.Call("ObxLifeView.Stop", "", res);
			IF ObxLifeView.total # first THEN
				Console.WriteStr("ObxLifeGui: ok=0 particles lost")
			ELSIF fps < minFpsX10 THEN Console.WriteStr("ObxLifeGui: ok=0 slow")
			ELSE Console.WriteStr("ObxLifeGui: ok=1")
			END;
			Console.WriteLn; Kernel.Quit(0)
		ELSIF now - since > limitMs THEN
			Say("steps", ObxLifeView.step); Say("frames", ObxLifeView.frames);
			Console.WriteStr("ObxLifeGui: ok=0 timeout"); Console.WriteLn; Kernel.Quit(1)
		ELSE Services.DoLater(a, now + 100)
		END
	END Do;

	PROCEDURE Run*;
		VAR a: Script; res: INTEGER;
	BEGIN
		t0 := 0;
		Dialog.Call("ObxLifeView.Start", "", res);
		IF res # 0 THEN Console.WriteStr("ObxLifeGui: ok=0 command failed"); Console.WriteLn; Kernel.Quit(1) END;
		since := Services.Ticks(); first := 0;
		NEW(a); Services.DoLater(a, Services.Ticks() + 100)
	END Run;

END Obx_devLifeGui.

MODULE Obx_devLifeGui;
(** Проверка окна ObxLifeView в живом BlackBox: tools/test-life-gui.sh.

	Команда Run (хук --BB_RUN) вызывает ObxLifeView.Start и ждёт, пока
	окно нарисует кадры и мир пройдёт шаги; число частиц в окне не
	меняется. Итог — строка «ObxLifeGui: ok=1» и выход из процесса. Мышь
	не эмулируется. *)

	IMPORT Kernel, Services, Dialog, Console, Strings, ObxLifeView;

	CONST
		needSteps = 60; needFrames = 10; limitMs = 60000;

	TYPE
		Script = POINTER TO RECORD (Services.Action) END;

	VAR
		since: LONGINT; first: LONGINT;

	PROCEDURE Say (IN what: ARRAY OF CHAR; x: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, d); Console.WriteStr("ObxLifeGui: " + what + "="); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE (a: Script) Do;
		VAR now: LONGINT; res: INTEGER;
	BEGIN
		now := Services.Ticks();
		IF first = 0 THEN first := ObxLifeView.total END;
		IF (ObxLifeView.step >= needSteps) & (ObxLifeView.frames >= needFrames) THEN
			Say("steps", ObxLifeView.step); Say("frames", ObxLifeView.frames); Say("particles", ObxLifeView.total);
			Dialog.Call("ObxLifeView.Stop", "", res);
			IF ObxLifeView.total = first THEN
				Console.WriteStr("ObxLifeGui: ok=1")
			ELSE Console.WriteStr("ObxLifeGui: ok=0 particles lost")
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
		Dialog.Call("ObxLifeView.Start", "", res);
		IF res # 0 THEN Console.WriteStr("ObxLifeGui: ok=0 command failed"); Console.WriteLn; Kernel.Quit(1) END;
		since := Services.Ticks(); first := 0;
		NEW(a); Services.DoLater(a, Services.Ticks() + 100)
	END Run;

END Obx_devLifeGui.

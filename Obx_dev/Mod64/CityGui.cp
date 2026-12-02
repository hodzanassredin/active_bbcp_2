MODULE Obx_devCityGui;
(** Проверка окна ObxCityView в живом BlackBox: tools/test-city-gui.sh.

	Команда Run (хук --BB_RUN) вызывает ObxCityView.Start и ждёт, пока
	окно нарисует кадры и мир пройдёт двое суток; затем команда
	ObxCityView.CloseSchools закрывает школы, мир идёт ещё трое суток, и
	проверяется, что в школы после закрытия никто не пришёл, а число
	жителей в окне не менялось. Итог — строка «ObxCityGui: ok=1» и выход
	из процесса. Мышь не эмулируется.

	Команда RunMap — то же в режиме «карта» (ObxCityView.StartMap, Калуга, Obx/Rsrc/City/kaluga.cmap):
	окно рисует кадры карты, школы закрываются, в школы после закрытия никто не приходит. *)

	IMPORT Kernel, Services, Dialog, Console, Strings, ObxCity, ObxCityView;

	CONST
		needHours = 48; moreHours = 72; needFrames = 10; limitMs = 240000;
		windowMs = 5000;	(* окно замера кадров/с *)
		minFpsX10 = 350;	(* порог: 35 кадров/с (после ADR 0069 исполнитель держит около 60) *)
		minFpsMapX10 = 80;	(* карта: 325 тысяч жителей и до 12 тысяч точек на кадр, около 12 кадров/с; порог 8 *)

	TYPE
		Script = POINTER TO RECORD (Services.Action) END;

	VAR
		minFps: INTEGER; since: LONGINT; first: INTEGER; phase: INTEGER; closedAt, schoolBefore: LONGINT;
		t0: LONGINT; frames0: INTEGER;

	PROCEDURE Say (IN what: ARRAY OF CHAR; x: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, d); Console.WriteStr("ObxCityGui: " + what + "="); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE Finish (ok: BOOLEAN; IN why: ARRAY OF CHAR);
		VAR res, fps: INTEGER; now: LONGINT;
	BEGIN
		now := Services.Ticks();
		IF t0 # 0 THEN fps := (ObxCityView.frames - frames0) * 10000 DIV SHORT(now - t0) ELSE fps := 0 END;
		Say("hours", ObxCityView.hour); Say("frames", ObxCityView.frames); Say("residents", ObxCityView.total);
		Say("fps_x10", fps);
		Say("school_arrivals_after_closing", ObxCity.arrivals[ObxCity.kSchool] - schoolBefore);
		Dialog.Call("ObxCityView.Stop", "", res);
		IF ok & (fps < minFps) THEN Console.WriteStr("ObxCityGui: ok=0 slow"); ok := FALSE
		ELSIF ok THEN Console.WriteStr("ObxCityGui: ok=1")
		ELSE Console.WriteStr("ObxCityGui: ok=0 " + why)
		END;
		Console.WriteLn;
		IF ok THEN Kernel.Quit(0) ELSE Kernel.Quit(1) END
	END Finish;

	PROCEDURE (a: Script) Do;
		VAR now: LONGINT; res: INTEGER;
	BEGIN
		now := Services.Ticks();
		IF first = 0 THEN first := ObxCityView.total END;
		IF (t0 = 0) & (ObxCityView.frames >= needFrames) THEN t0 := now; frames0 := ObxCityView.frames END;
		IF now - since > limitMs THEN Finish(FALSE, "timeout")
		ELSIF phase = 0 THEN
			IF (ObxCityView.hour >= needHours) & (ObxCityView.frames >= needFrames) THEN
				IF ObxCity.arrivals[ObxCity.kSchool] = 0 THEN Finish(FALSE, "nobody went to school") END;
				Dialog.Call("ObxCityView.CloseSchools", "", res);
				phase := 1
			END;
			Services.DoLater(a, now + 100)
		ELSIF phase = 1 THEN
			(* Закрытие вступает на границе часа (Launch): отсчёт приходов — с этого часа. *)
			IF ObxCity.kSchool IN ObxCity.closed THEN
				schoolBefore := ObxCity.arrivals[ObxCity.kSchool]; closedAt := ObxCityView.hour; phase := 2
			END;
			Services.DoLater(a, now + 100)
		ELSIF (ObxCityView.hour >= closedAt + moreHours) & (now - t0 >= windowMs) THEN
			IF ~(ObxCity.kSchool IN ObxCity.closed) THEN Finish(FALSE, "schools not closed")
			ELSIF ObxCity.arrivals[ObxCity.kSchool] # schoolBefore THEN Finish(FALSE, "arrivals at closed schools")
			ELSIF ObxCityView.total # first THEN Finish(FALSE, "residents lost")
			ELSE Finish(TRUE, "")
			END
		ELSE Services.DoLater(a, now + 100)
		END
	END Do;

	PROCEDURE Go (IN start: ARRAY OF CHAR; fpsLimit: INTEGER);
		VAR a: Script; res: INTEGER;
	BEGIN
		Dialog.Call(start, "", res);
		IF res # 0 THEN Console.WriteStr("ObxCityGui: ok=0 command failed"); Console.WriteLn; Kernel.Quit(1) END;
		minFps := fpsLimit; since := Services.Ticks(); first := 0; phase := 0; t0 := 0;
		NEW(a); Services.DoLater(a, Services.Ticks() + 100)
	END Go;

	PROCEDURE Run*;
	BEGIN
		Go("ObxCityView.Start", minFpsX10)
	END Run;

	PROCEDURE RunMap*;
	BEGIN
		Go("ObxCityView.StartMap", minFpsMapX10)
	END RunMap;

END Obx_devCityGui.

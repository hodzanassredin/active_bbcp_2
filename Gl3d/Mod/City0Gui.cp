MODULE Gl3dCity0Gui;
(**
	Демо «город» (Gl3dCity0) в GUI-версии BlackBox на 60 кадрах/с, без заморозки GTK. Решение (docs/gl3d.md, раздел 6):
	кадр — действие Services.Action в главном цикле BlackBox (там же живут события GTK, перерисовка окон, трапы), а
	скорость задают две существующие ручки, которых хватает без правок ядра:
	  1. Loop.quantum (экспорт Loop) — «не чаще раза в quantum мс»; по умолчанию 50 (Dialog.idlePeriod) — отсюда ~20 кадров/с;
	     на время показа ставится 1;
	  2. таймер GLib (LinGtk2GLib.g_timeout_add, период 4 мс): главный цикл ждёт события GTK блокирующе (LinInit.FetchEvent →
	     g_main_context_iteration(TRUE)), таймер будит его, не отдавая нить надолго.
	Кадр: glSwapWindow при включённой вертикальной синхронизации ждёт обновления экрана, поэтому цикл идёт со скоростью
	экрана; ограничитель (limiter) пропускает кадр, если с прошлого прошло меньше 16 мс (на 144 Гц тоже 60 кадров/с),
	а шаг камеры берётся по настоящему времени кадра.
	Команды (все — на главной нити GUI-процесса; запуск без окна просмотра — tools/test-gl3d-gui.sh):
	  Gl3dCity0Gui.Run       — показ до Esc или закрытия окна SDL (60 кадров/с);
	  Gl3dCity0Gui.Baseline  — замер 5 с «как в пробе»: quantum 50, без таймера (≈20 кадров/с);
	  Gl3dCity0Gui.Fast      — замер 5 с: quantum 1, таймер 4 мс, без ограничителя (со скоростью экрана);
	  Gl3dCity0Gui.Fast60    — замер 5 с: то же с ограничителем 16 мс.
	Замер печатает в консоль процесса строку «Gl3dCity0Gui: …» и завершает процесс (Kernel.Quit).
**)

	IMPORT SYSTEM, Kernel, Services, Console, Strings, Loop, GLib := LinGtk2GLib, Win := Gl3dWin, City := Gl3dCity0;

	CONST
		Period = 4;	(* мс, период будильника GLib *)
		MeasureMs = 5000;

	TYPE
		Frame = POINTER TO RECORD (Services.Action) END;

	VAR
		armed, wantFast: BOOLEAN;
		timerOn: BOOLEAN; ticks: LONGINT;
		savedQuantum: LONGINT;
		limiter, measure: BOOLEAN; name: ARRAY 64 OF CHAR;
		lastT, startT, endT, inStep: LONGINT; frames, slow: INTEGER; worst: LONGINT; allocs0: LONGINT;

	PROCEDURE [ccall] Tick (data: GLib.gpointer): GLib.gboolean;
	BEGIN
		INC(ticks);
		IF timerOn THEN RETURN 1 ELSE RETURN 0 END	(* 0 — GLib снимает таймер *)
	END Tick;

	PROCEDURE Num (x: LONGINT; VAR s: ARRAY OF CHAR);
		VAR t: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, t); s := s + t
	END Num;

	PROCEDURE Tenths (ms: REAL; VAR s: ARRAY OF CHAR);
	(* ms с одним знаком после запятой *)
		VAR v: LONGINT;
	BEGIN
		v := ENTIER(ms * 10 + 0.5); Num(v DIV 10, s); s := s + "."; Num(v MOD 10, s)
	END Tenths;

	PROCEDURE Finish;
		VAR s: ARRAY 256 OF CHAR; total: REAL; a: LONGINT;
	BEGIN
		timerOn := FALSE; IF armed THEN Loop.quantum := savedQuantum END;
		total := Win.Ms(Win.Ticks() - startT);
		a := Kernel.AllocCount() - allocs0;
		IF measure THEN
			s := "Gl3dCity0Gui: " + name + ", кадров "; Num(frames, s); s := s + ", кадр/с "; Tenths(frames * 1000 / total, s);
			s := s + ", средний кадр "; Tenths(total / frames, s); s := s + " мс, наибольший "; Tenths(Win.Ms(worst), s);
			s := s + " мс, кадров дольше 25 мс "; Num(slow, s); s := s + ", тиков GTK-таймера в с "; Tenths(ticks * 1000 / total, s);
			s := s + ", из них в Step "; Tenths(Win.Ms(inStep) / frames, s); s := s + ", выделений куча/кадр "; Tenths(a / frames, s);
			Console.WriteStr(s); Console.WriteLn
		END;
		City.Close;
		IF measure THEN Kernel.Quit(0) END
	END Finish;

	PROCEDURE (a: Frame) Do;
		VAR now, d: LONGINT; dt: REAL; res: INTEGER;
	BEGIN
		IF ~armed THEN
			(* Первое выполнение — уже внутри цикла: при запуске через --BB_RUN LinInit после команды сам ставит
			   Loop.quantum := Dialog.idlePeriod (50), поэтому настраивать скорость раньше нельзя. *)
			armed := TRUE; savedQuantum := Loop.quantum;
			IF wantFast THEN Loop.quantum := 1; timerOn := TRUE; res := GLib.g_timeout_add(Period, Tick, 0) END;
			startT := Win.Ticks(); lastT := startT; ticks := 0; allocs0 := Kernel.AllocCount()
		END;
		now := Win.Ticks();
		IF limiter & (Win.Ms(now - lastT) < 16.0) THEN Services.DoLater(a, Services.now); RETURN END;
		dt := Win.Ms(now - lastT) / 1000; d := now - lastT; lastT := now;
		IF frames > 0 THEN
			IF d > worst THEN worst := d END;
			IF Win.Ms(d) > 25 THEN INC(slow) END
		END;
		d := Win.Ticks(); City.Step(dt, TRUE); inStep := inStep + (Win.Ticks() - d);
		INC(frames);
		IF Win.quit OR measure & (Win.Ms(Win.Ticks() - startT) >= MeasureMs) THEN Finish
		ELSE Services.DoLater(a, Services.now)
		END
	END Do;

	PROCEDURE Start (IN title: ARRAY OF CHAR; fast, lim, meas: BOOLEAN);
		VAR f: Frame;
	BEGIN
		measure := meas; limiter := lim; name := title$; frames := 0; slow := 0; worst := 0; ticks := 0; inStep := 0;
		IF ~City.Open("Gl3dCity0 (GUI)", TRUE) THEN
			Console.WriteStr("Gl3dCity0Gui: нет окна SDL/OpenGL"); Console.WriteLn;
			IF meas THEN Kernel.Quit(1) END; RETURN
		END;
		IF meas THEN City.StartPath ELSE Win.Relative(TRUE) END;
		wantFast := fast; armed := FALSE;
		allocs0 := Kernel.AllocCount();
		startT := Win.Ticks(); lastT := startT;
		NEW(f); Services.DoLater(f, Services.now)
	END Start;

	PROCEDURE Run*; BEGIN Start("run", TRUE, TRUE, FALSE) END Run;
	PROCEDURE Baseline*; BEGIN Start("Baseline (quantum 50)", FALSE, FALSE, TRUE) END Baseline;
	PROCEDURE Fast*; BEGIN Start("Fast (quantum 1, таймер 4 мс)", TRUE, FALSE, TRUE) END Fast;
	PROCEDURE Fast60*; BEGIN Start("Fast60 (quantum 1, таймер 4 мс, 16 мс)", TRUE, TRUE, TRUE) END Fast60;

END Gl3dCity0Gui.

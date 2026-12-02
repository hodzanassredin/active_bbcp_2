MODULE Gl3dCity0Gui;
(**
	Демо «город» (Gl3dCity0) в GUI-версии BlackBox на 60 кадрах/с, без заморозки GTK. Кадр — письмо «Кадр» актору ActorV:
	актор делает шаг модели с отрисовкой OpenGL (City.Step) и заказывает следующий кадр таймером ActorV.After на остаток
	16 мс. Исполнитель ActorV сам будит главный цикл точно по сроку (ADR 0069: одноразовый таймер GLib в LinPace и снижение
	Loop.quantum на время работы исполнителя), поэтому у демо нет ни своих действий Services, ни правок Loop.quantum, ни своего
	таймера GLib — раньше они здесь были (docs/gl3d.md, раздел 6, «до»). Рисует та же нить, что исполняет актор, — главная
	нить цикла GTK.
	Кадр: glSwapWindow при включённой вертикальной синхронизации ждёт обновления экрана, поэтому цикл идёт со скоростью
	экрана; пауза до следующего кадра — 16 мс минус время, уже потраченное на кадр (на 144 Гц тоже 60 кадров/с), а шаг
	камеры берётся по настоящему времени кадра.
	Команды (все — на главной нити GUI-процесса; запуск без окна просмотра — tools/test-gl3d-gui.sh):
	  Gl3dCity0Gui.Run       — показ до Esc или закрытия окна SDL (60 кадров/с);
	  Gl3dCity0Gui.Fast      — замер 5 с: паузы между кадрами нет (со скоростью экрана);
	  Gl3dCity0Gui.Fast60    — замер 5 с: кадр раз в 16 мс.
	Замер печатает в консоль процесса строку «Gl3dCity0Gui: …» и завершает процесс (Kernel.Quit).
**)

	IMPORT SYSTEM, Kernel, Console, Strings, ActorV, Win := Gl3dWin, City := Gl3dCity0;

	CONST
		FrameMs = 16;
		MeasureMs = 5000;

	TYPE
		Frame = RECORD (ActorV.Msg) pad: INTEGER END;
		Painter = RECORD (ActorV.State) pad: INTEGER END;

	VAR
		kind: ActorV.Kind; me: ActorV.Ref;
		limiter, measure: BOOLEAN; name: ARRAY 64 OF CHAR;
		lastT, startT, inStep: LONGINT; frames, slow: INTEGER; worst: LONGINT; allocs0: LONGINT;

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
		total := Win.Ms(Win.Ticks() - startT);
		a := Kernel.AllocCount() - allocs0;
		IF measure THEN
			s := "Gl3dCity0Gui: " + name + ", кадров "; Num(frames, s); s := s + ", кадр/с "; Tenths(frames * 1000 / total, s);
			s := s + ", средний кадр "; Tenths(total / frames, s); s := s + " мс, наибольший "; Tenths(Win.Ms(worst), s);
			s := s + " мс, кадров дольше 25 мс "; Num(slow, s);
			s := s + ", из них в Step "; Tenths(Win.Ms(inStep) / frames, s); s := s + ", выделений куча/кадр "; Tenths(a / frames, s);
			Console.WriteStr(s); Console.WriteLn
		END;
		City.Close;
		IF measure THEN Kernel.Quit(0) END
	END Finish;

	PROCEDURE (VAR s: Painter) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR now, d: LONGINT; dt: REAL; id, wait: INTEGER; f: Frame; ok: BOOLEAN;
	BEGIN
		WITH m: Frame DO
			now := Win.Ticks();
			dt := Win.Ms(now - lastT) / 1000; d := now - lastT; lastT := now;
			IF frames > 0 THEN
				IF d > worst THEN worst := d END;
				IF Win.Ms(d) > 25 THEN INC(slow) END
			END;
			d := Win.Ticks(); City.Step(dt, TRUE); inStep := inStep + (Win.Ticks() - d);
			INC(frames);
			IF Win.quit OR measure & (Win.Ms(Win.Ticks() - startT) >= MeasureMs) THEN Finish
			ELSE
				(* до следующего кадра — остаток 16 мс от начала этого *)
				IF limiter THEN wait := FrameMs - SHORT(ENTIER(Win.Ms(Win.Ticks() - now))); IF wait < 0 THEN wait := 0 END
				ELSE wait := 0
				END;
				f.pad := 0; ok := ActorV.After(self, wait, f, id)
			END
		ELSE
		END
	END Receive;

	PROCEDURE Start (IN title: ARRAY OF CHAR; lim, meas: BOOLEAN);
		VAR f: Frame; s: Painter; res, id: INTEGER; ok: BOOLEAN; none: ActorV.Ref;
	BEGIN
		measure := meas; limiter := lim; name := title$; frames := 0; slow := 0; worst := 0; inStep := 0;
		IF ~City.Open("Gl3dCity0 (GUI)", TRUE) THEN
			Console.WriteStr("Gl3dCity0Gui: нет окна SDL/OpenGL"); Console.WriteLn;
			IF meas THEN Kernel.Quit(1) END; RETURN
		END;
		IF meas THEN City.StartPath ELSE Win.Relative(TRUE) END;
		IF kind = NIL THEN
			ActorV.RegisterKind(s, kind, res); ASSERT(res = ActorV.ok, 100);
			ActorV.RegisterMsg(f, res); ASSERT(res = ActorV.ok, 101)
		END;
		IF ~ActorV.Alive(me) THEN ActorV.Clear(none); ok := ActorV.Spawn(kind, none, me); ASSERT(ok, 102) END;
		ActorV.Attach;
		allocs0 := Kernel.AllocCount();	(* после заведения вида и актора: считаем только кадры *)
		startT := Win.Ticks(); lastT := startT;
		f.pad := 0; ok := ActorV.After(me, 0, f, id)
	END Start;

	PROCEDURE Run*; BEGIN Start("run", TRUE, FALSE) END Run;
	PROCEDURE Fast*; BEGIN Start("Fast (без паузы между кадрами)", FALSE, TRUE) END Fast;
	PROCEDURE Fast60*; BEGIN Start("Fast60 (кадр раз в 16 мс)", TRUE, TRUE) END Fast60;

END Gl3dCity0Gui.

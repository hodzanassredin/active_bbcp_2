MODULE Gl3dTrafficGui;
(**
	3D-вид «Машины-акторы на дорогах» (Gl3dTraffic) в GUI-версии BlackBox на 60 кадрах/с, как Gl3dCity0Gui (ADR 0069): кадр —
	письмо «Кадр» актору ActorV с таймером After на остаток 16 мс; шаги мира (ObxTraffic) считают акторы в том же исполнителе
	между кадрами (шаг заказывается из кадра, когда мир затих). Свои действия Services, правки Loop.quantum и таймеры GLib не нужны.
	Команды (главная нить GUI-процесса; запуск без окна просмотра — tools/test-traffic3d.sh):
	  Gl3dTrafficGui.Run     — просмотр до F10 или закрытия окна (5000 машин, --CARS);
	  Gl3dTrafficGui.Residents — то же с жителями города (ObxTrafficCity, ADR 0076): едут по расписанию дом-работа-дом, пассивные
			лежат в хранилище; на HUD счётчики жителей и машин; параметры CARS (пул машин, 8000), HALF (полуширина куска карты, м; 0 — весь город), DAYS (30);
	  Gl3dTrafficGui.Fast60  — замер 8 с: кадр раз в 16 мс; печатает кадр/с, шагов мира в секунду, машин, выделения кучи на кадр.
**)

	IMPORT Kernel, Console, Strings, ActorV, Win := Gl3dWin, View := Gl3dTraffic, City := ObxCity, T := ObxTraffic, TC := ObxTrafficCity, Dialog;

	CONST
		FrameMs = 16;
		MeasureMs = 8000;

	TYPE
		Frame = RECORD (ActorV.Msg) pad: INTEGER END;
		Painter = RECORD (ActorV.State) pad: INTEGER END;

	VAR
		kind: ActorV.Kind; me: ActorV.Ref;
		measure: BOOLEAN;
		lastT, startT: LONGINT; frames, slow: INTEGER; worst: LONGINT; allocs0: LONGINT; tick0: INTEGER;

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
		VAR s: ARRAY 320 OF CHAR; total: REAL; a: LONGINT;
	BEGIN
		total := Win.Ms(Win.Ticks() - startT);
		a := Kernel.AllocCount() - allocs0;
		IF measure THEN
			s := "Gl3dTrafficGui: Fast60, машин "; Num(T.nc, s); s := s + ", на дорогах "; Num(T.onRoad, s);
			s := s + ", кадров "; Num(frames, s); s := s + ", кадр/с "; Tenths(frames * 1000 / total, s);
			s := s + ", средний кадр "; Tenths(total / frames, s); s := s + " мс, наибольший "; Tenths(Win.Ms(worst), s);
			s := s + " мс, кадров дольше 25 мс "; Num(slow, s);
			s := s + ", шагов мира/с "; Tenths((T.tick - tick0) * 1000 / total, s);
			s := s + ", наездов "; Num(T.collisions, s);
			s := s + ", выделений куча/кадр "; Tenths(a / frames, s);
			Console.WriteStr(s); Console.WriteLn
		END;
		View.Close; IF T.residents # NIL THEN TC.Close; City.Close({}) END;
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
			View.Step(dt, TRUE, TRUE);
			INC(frames);
			IF Win.quit OR measure & (Win.Ms(Win.Ticks() - startT) >= MeasureMs) THEN Finish
			ELSE
				wait := FrameMs - SHORT(ENTIER(Win.Ms(Win.Ticks() - now))); IF wait < 0 THEN wait := 0 END;
				f.pad := 0; ok := ActorV.After(self, wait, f, id)
			END
		ELSE
		END
	END Receive;

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res); IF res # 0 THEN RETURN def END;
		Strings.StringToInt(s, x, res); IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE Start (meas, residents: BOOLEAN);
		VAR f: Frame; s: Painter; res, id, cars: INTEGER; ok: BOOLEAN; none: ActorV.Ref;
	BEGIN
		measure := meas; frames := 0; slow := 0; worst := 0;
		cars := GetInt("CARS", 5000); IF cars < 1 THEN cars := 1 ELSIF cars > 20000 THEN cars := 20000 END;
		IF residents THEN
			cars := GetInt("CARS", 8000); IF cars < 1 THEN cars := 1 ELSIF cars > 20000 THEN cars := 20000 END;
			TC.Open(1, 5, cars, 2, GetInt("DAYS", 30), GetInt("HALF", 0), res); ASSERT(res = 0, 98)
		ELSE T.Init(cars, 1, res); ASSERT(res = 0, 99)
		END;
		IF ~View.Open("Gl3dTraffic (GUI)", TRUE) THEN
			Console.WriteStr("Gl3dTrafficGui: нет окна SDL/OpenGL"); Console.WriteLn;
			IF meas THEN Kernel.Quit(1) END; RETURN
		END;
		IF meas THEN View.SetView(FALSE); View.SetSpeed(3) END;
		IF kind = NIL THEN
			ActorV.RegisterKind(s, kind, res); ASSERT(res = ActorV.ok, 100);
			ActorV.RegisterMsg(f, res); ASSERT(res = ActorV.ok, 101)
		END;
		IF ~ActorV.Alive(me) THEN ActorV.Clear(none); ok := ActorV.Spawn(kind, none, me); ASSERT(ok, 102) END;
		ActorV.Attach;
		allocs0 := Kernel.AllocCount();
		tick0 := T.tick; startT := Win.Ticks(); lastT := startT;
		f.pad := 0; ok := ActorV.After(me, 0, f, id)
	END Start;

	PROCEDURE Run*; BEGIN Start(FALSE, FALSE) END Run;
	PROCEDURE Residents*; BEGIN Start(FALSE, TRUE) END Residents;
	PROCEDURE Fast60*; BEGIN Start(TRUE, FALSE) END Fast60;
	PROCEDURE FastResidents*; BEGIN Start(TRUE, TRUE) END FastResidents;

END Gl3dTrafficGui.

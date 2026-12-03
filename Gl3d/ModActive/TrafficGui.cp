MODULE Gl3dTrafficGui;
(**
	3D-вид «Машины-акторы на дорогах» (Gl3dTraffic) в GUI-версии BlackBox на 60 кадрах/с, как Gl3dCity0Gui (ADR 0069): кадр —
	письмо «Кадр» актору ActorV с таймером After на остаток 16 мс; шаги мира (ObxTraffic) считают акторы в том же исполнителе
	между кадрами (шаг заказывается из кадра, когда мир затих). Свои действия Services, правки Loop.quantum и таймеры GLib не нужны.
	Команды (главная нить GUI-процесса; запуск без окна просмотра — tools/test-traffic3d.sh):
	  Gl3dTrafficGui.Run     — просмотр до F10 или закрытия окна (5000 машин, --CARS);
	  Gl3dTrafficGui.Residents — то же с жителями города (ObxTrafficCity, ADR 0076): едут по расписанию дом-работа-дом, пассивные
			лежат в хранилище; на HUD счётчики жителей и машин; параметры CARS (пул машин, 8000), HALF (полуширина куска карты, м; 0 — весь город), DAYS (30);
	  Автобусы и пешеходы (ADR 0078): в Run и Residents включены, параметр BUSES=0 выключает (автобусы ходят по маршрутам OpenStreetMap; пешеходы и выбор вида
			поездки — только с жителями); WALK, BUS, CAR — доли видов поездки (веса, 600 300 500), WALKMAX — предел пешей поездки, м (1200);
	  Gl3dTrafficGui.FastTransit — замер 8 с с жителями, автобусами и пешеходами (CARS, HALF); печатает «Transit, автобусов …»;
	  параметр HIDPI=1 — поверхность GL в физических пикселях (резко на HiDPI), по умолчанию 0;
	  Gl3dTrafficGui.Fast60  — замер 8 с: кадр раз в 16 мс; печатает кадр/с, шагов мира в секунду, машин, выделения кучи на кадр.
**)

	IMPORT Kernel, Console, Strings, ActorV, Win := Gl3dWin, View := Gl3dTraffic, City := ObxCity, T := ObxTraffic, TC := ObxTrafficCity, Ped := ObxTrafficPed, Dialog;

	CONST
		FrameMs = 16;
		SimBudgetMs = 10;
		MeasureMs = 8000;

	TYPE
		Frame = RECORD (ActorV.Msg) pad: INTEGER END;
		Painter = RECORD (ActorV.State) pad: INTEGER END;

	VAR
		kind: ActorV.Kind; me: ActorV.Ref;
		measure: BOOLEAN;
		lastDraw, lastSim, startT: LONGINT; stepsInFrame: INTEGER; frames, slow: INTEGER; worst: LONGINT; allocs0: LONGINT; tick0: INTEGER;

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
			s := s + ", окно "; Num(Win.winWidth, s); s := s + "x"; Num(Win.winHeight, s);
			s := s + ", поверхность "; Num(Win.width, s); s := s + "x"; Num(Win.height, s); s := s + ", масштаб "; Num(Win.scale, s);
			Console.WriteStr(s); Console.WriteLn
		END;
		IF measure & (T.nb > 0) THEN
			s := "Gl3dTrafficGui: Transit, автобусов "; Num(T.nb, s); s := s + ", остановок "; Num(T.busStops, s);
			s := s + ", посадок "; Num(T.boardings, s); s := s + ", высадок "; Num(T.alightings, s);
			s := s + ", пешком начато "; Num(Ped.started, s); s := s + ", пришло "; Num(Ped.arrived, s);
			s := s + ", автобусов нарисовано "; Num(View.nBusDrawn, s); s := s + ", столбов "; Num(View.nPostDrawn, s);
			Console.WriteStr(s); Console.WriteLn
		END;
		IF T.residents # NIL THEN
			IF measure THEN
				s := "Gl3dTrafficGui: Residents, часов "; Num(TC.hours, s); s := s + ", поездок заказано "; Num(TC.ordered, s);
				s := s + ", приехало "; Num(TC.arrived, s); s := s + ", в пути "; Num(TC.inFlight, s);
				Console.WriteStr(s); Console.WriteLn
			END;
			TC.Close; City.Close({})
		END;
		View.Close;
		IF measure THEN Kernel.Quit(0) END
	END Finish;

	PROCEDURE (VAR s: Painter) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	(* Письмо «Кадр» приходит чаще кадров: рисуем не чаще раза в FrameMs, между кадрами заказываем шаги мира (по одному за письмо,
		пока не вышел бюджет SimBudgetMs после кадра; первый шаг после кадра — всегда). Исполнитель считает шаг между письмами,
		поэтому за кадр их набегает много (x60 и x600 достижимы на малом мире). *)
		VAR now, d: LONGINT; dt: REAL; id, wait, sinceDraw, toDraw: INTEGER; f: Frame; ok, launched: BOOLEAN;
	BEGIN
		WITH m: Frame DO
			now := Win.Ticks();
			sinceDraw := SHORT(ENTIER(Win.Ms(now - lastDraw)));
			IF sinceDraw >= FrameMs THEN
				dt := Win.Ms(now - lastDraw) / 1000; d := now - lastDraw; lastDraw := now;
				IF frames > 0 THEN
					IF d > worst THEN worst := d END;
					IF Win.Ms(d) > 25 THEN INC(slow) END
				END;
				View.Step(dt, TRUE, FALSE);
				INC(frames); stepsInFrame := 0; sinceDraw := 0
			END;
			launched := View.Sim(Win.Ms(now - lastSim) / 1000, (stepsInFrame = 0) OR (sinceDraw < SimBudgetMs));
			lastSim := now;
			IF launched THEN INC(stepsInFrame) END;
			IF Win.quit OR measure & (Win.Ms(Win.Ticks() - startT) >= MeasureMs) THEN Finish
			ELSE
				toDraw := FrameMs - SHORT(ENTIER(Win.Ms(Win.Ticks() - lastDraw)));
				IF toDraw < 0 THEN toDraw := 0 END;
				IF launched THEN wait := MIN(toDraw, 1) ELSE wait := MIN(toDraw, View.WaitMs()) END;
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

	PROCEDURE Start (meas, residents, transit: BOOLEAN; level: INTEGER);
		VAR f: Frame; s: Painter; res, id, cars: INTEGER; ok: BOOLEAN; none: ActorV.Ref;
	BEGIN
		Win.HiDpi(GetInt("HIDPI", 0) # 0);	(* поверхность GL в физических пикселях (по умолчанию выкл.) *)
		measure := meas; frames := 0; slow := 0; worst := 0;
		cars := GetInt("CARS", 5000); IF cars < 1 THEN cars := 1 ELSIF cars > 20000 THEN cars := 20000 END;
		IF residents THEN
			cars := GetInt("CARS", 8000); IF cars < 1 THEN cars := 1 ELSIF cars > 20000 THEN cars := 20000 END;
			TC.Transit(transit); TC.SetShares(GetInt("WALK", 600), GetInt("BUS", 300), GetInt("CAR", 500), GetInt("WALKMAX", 1200));
			TC.Open(1, 5, cars, 2, GetInt("DAYS", 30), GetInt("HALF", 0), res); ASSERT(res = 0, 98);
			IF meas THEN TC.Prepare(8, 8)	(* 07:59:58: через 2 с модельного граница часа и утренние поездки *)
			ELSIF GetInt("START", 7) > 0 THEN TC.Prepare(GetInt("START", 7), 0)
			END
		ELSE T.SetBuses(transit); T.Init(cars, 1, res); ASSERT(res = 0, 99)
		END;
		IF ~View.Open("Gl3dTraffic (GUI)", TRUE) THEN
			Console.WriteStr("Gl3dTrafficGui: нет окна SDL/OpenGL (драйвер GL не создаёт контекст? запуск через tools/traffic-gui.sh берёт программный Mesa)"); Console.WriteLn;
			IF meas THEN Kernel.Quit(1) END; RETURN
		END;
		IF meas THEN View.SetView(FALSE); View.SetSpeed(level) ELSE View.Sound END;
		IF kind = NIL THEN
			ActorV.RegisterKind(s, kind, res); ASSERT(res = ActorV.ok, 100);
			ActorV.RegisterMsg(f, res); ASSERT(res = ActorV.ok, 101)
		END;
		IF ~ActorV.Alive(me) THEN ActorV.Clear(none); ok := ActorV.Spawn(kind, none, me); ASSERT(ok, 102) END;
		ActorV.Attach;
		allocs0 := Kernel.AllocCount();
		tick0 := T.tick; startT := Win.Ticks(); lastDraw := startT; lastSim := startT; stepsInFrame := 0;
		f.pad := 0; ok := ActorV.After(me, 0, f, id)
	END Start;

	PROCEDURE Run*; BEGIN Start(FALSE, FALSE, GetInt("BUSES", 1) # 0, 1) END Run;
	PROCEDURE Residents*; BEGIN Start(FALSE, TRUE, GetInt("BUSES", 1) # 0, 1) END Residents;
	PROCEDURE Fast60*; BEGIN Start(TRUE, FALSE, GetInt("BUSES", 0) # 0, 3) END Fast60;
	PROCEDURE FastPace*; BEGIN Start(TRUE, FALSE, FALSE, 1) END FastPace;	(* x1: за 8 с реального 8 +- 0,5 с модельного, шагов мира 4/с *)
	PROCEDURE FastResidents*; BEGIN Start(TRUE, TRUE, GetInt("BUSES", 0) # 0, 3) END FastResidents;
	PROCEDURE FastTransit*; BEGIN Start(TRUE, TRUE, TRUE, 3) END FastTransit;	(* жители, автобусы и пешеходы в окне: граница часа письмами, пешеходы и автобусы на кадрах *)

END Gl3dTrafficGui.

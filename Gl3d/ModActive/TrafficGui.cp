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
	  параметр THREADS=n — шаг мира на n рабочих нитях ActorV, кадр его не ждёт (ADR 0138; с жителями — ADR 0148); POP — жителей в процентах от карты (100);
	  CARS — до Gl3dTraffic.MaxCars;
	  параметр DIAG=1 — раз в секунду строка «Gl3dTrafficGui: diag, …» в консоль: опросов, кадров, наибольший кадр и опрос (мс), событий SDL,
			Bind (кадров, где текущим был чужой контекст GTK4, ADR 0156), шаг мира, машин;
	  параметр HIDPI=1 — поверхность GL в физических пикселях (резко на HiDPI), по умолчанию 0;
	  Gl3dTrafficGui.Fast60  — замер 8 с: кадр раз в 16 мс; печатает кадр/с, шагов мира в секунду, машин, выделения кучи на кадр.
**)

	IMPORT Kernel, Services, Console, Log, Strings, ActorV, Win := Gl3dWin, View := Gl3dTraffic, City := ObxCity, T := ObxTraffic, TC := ObxTrafficCity, Ped := ObxTrafficPed, Dialog;

	CONST
		FrameMs = 16;
		SimBudgetMs = 10;
		MeasureMs = 8000;

	TYPE
		Frame = RECORD (ActorV.Msg) pad: INTEGER END;
		Painter = RECORD (ActorV.State) pad: INTEGER END;
		Poller = POINTER TO RECORD (Services.Action) chain: INTEGER END;	(* опрос главного цикла: мир на нитях *)

	VAR
		kind: ActorV.Kind; me: ActorV.Ref;
		measure: BOOLEAN;
		chain: INTEGER; poller: Poller;
		diag: BOOLEAN; pulses, dFrames: INTEGER; diagT, pulseMax, stepMax: LONGINT;	(* журнал DIAG=1: раз в секунду в консоль *)
		lastDraw, lastSim, startT: LONGINT; stepsInFrame: INTEGER; frames, slow: INTEGER; worst: LONGINT; allocs0, allocsStart: LONGINT; tick0: INTEGER;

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
		VAR s: ARRAY 320 OF CHAR; total: REAL; a: LONGINT; ok: BOOLEAN;
	BEGIN
		total := Win.Ms(Win.Ticks() - startT);
		a := Kernel.AllocCount() - allocs0;
		IF measure THEN
			s := "Gl3dTrafficGui: Fast60, машин "; Num(T.nc, s); s := s + ", на дорогах "; Num(T.onRoad, s);
			s := s + ", кадров "; Num(frames, s); s := s + ", кадр/с "; Tenths(frames * 1000 / total, s);
			s := s + ", средний кадр "; Tenths(total / frames, s); s := s + " мс, наибольший "; Tenths(Win.Ms(worst), s);
			s := s + " мс, кадров дольше 25 мс "; Num(slow, s);
			s := s + ", шагов мира/с "; Tenths((T.tick - tick0) * 1000 / total, s); s := s + ", нитей "; Num(View.threads, s); s := s + " (рабочих "; Num(ActorV.Workers(), s); s := s + ")";
			s := s + ", наездов "; Num(T.collisions, s);
			s := s + ", выделений куча/кадр "; Tenths(a / frames, s); s := s + ", до первого кадра "; Num(allocsStart, s);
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
		IF View.threads > 0 THEN WHILE ~T.Idle() DO END; ok := View.StartThreads(0) END;	(* нити — до закрытия города *)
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

	PROCEDURE Diag (now: LONGINT);
	(* DIAG=1: раз в секунду строка в консоль — опросов Pulse, кадров, наибольший опрос и кадр (мс), событий SDL, шаг мира. *)
		VAR s: ARRAY 256 OF CHAR; d: LONGINT;
	BEGIN
		INC(pulses); d := Win.Ticks() - now; IF d > pulseMax THEN pulseMax := d END;
		IF Win.Ms(now - diagT) >= 1000 THEN
			s := "Gl3dTrafficGui: diag, опросов "; Num(pulses, s); s := s + ", кадров "; Num(frames - dFrames, s);
			s := s + ", кадр до "; Tenths(Win.Ms(stepMax), s); s := s + " мс, опрос до "; Tenths(Win.Ms(pulseMax), s);
			s := s + " мс, событий SDL "; Num(Win.events, s); s := s + ", Bind "; Num(Win.binds, s); s := s + ", шаг мира "; Num(T.tick, s);
			s := s + ", idle "; IF T.Idle() THEN s := s + "1" ELSE s := s + "0" END;
			s := s + ", машин "; Num(T.nc, s); s := s + ", нитей "; Num(ActorV.Workers(), s);
			Console.WriteStr(s); Console.WriteLn;
			diagT := now; pulses := 0; dFrames := frames; pulseMax := 0; stepMax := 0
		END
	END Diag;

	PROCEDURE Pulse (): INTEGER;
	(* Один опрос: рисуем не чаще раза в FrameMs, между кадрами заказываем шаги мира (по одному за опрос, пока не вышел бюджет
		SimBudgetMs после кадра; первый шаг после кадра — всегда). Итог — через сколько мс опросить снова; -1 — конец (окно закрыто
		или замер вышел). Последовательно исполнитель считает шаг между письмами; на нитях (THREADS) шаг считают нити, а кадр его
		не ждёт (Gl3dTraffic.StartThreads). *)
		VAR now, d: LONGINT; dt: REAL; wait, sinceDraw, toDraw: INTEGER; launched: BOOLEAN;
	BEGIN
		now := Win.Ticks();
		sinceDraw := SHORT(ENTIER(Win.Ms(now - lastDraw)));
		IF sinceDraw >= FrameMs THEN
			dt := Win.Ms(now - lastDraw) / 1000; d := now - lastDraw; lastDraw := now;
			IF frames = 0 THEN	(* выделения до первого кадра (запуск окна) — отдельно от кадров *)
				allocsStart := Kernel.AllocCount() - allocs0; allocs0 := Kernel.AllocCount()
			ELSE
				IF d > worst THEN worst := d END;
				IF Win.Ms(d) > 25 THEN INC(slow) END
			END;
			View.Step(dt, TRUE, FALSE);
			IF Win.Ticks() - now > stepMax THEN stepMax := Win.Ticks() - now END;
			INC(frames); stepsInFrame := 0; sinceDraw := 0
		END;
		launched := View.Sim(Win.Ms(now - lastSim) / 1000, (stepsInFrame = 0) OR (sinceDraw < SimBudgetMs));
		lastSim := now;
		IF launched THEN INC(stepsInFrame) END;
		IF diag THEN Diag(now) END;
		IF Win.quit OR measure & (Win.Ms(Win.Ticks() - startT) >= MeasureMs) THEN Finish; RETURN -1 END;
		toDraw := FrameMs - SHORT(ENTIER(Win.Ms(Win.Ticks() - lastDraw)));
		IF toDraw < 0 THEN toDraw := 0 END;
		IF launched OR (View.threads > 0) THEN wait := MIN(toDraw, 1) ELSE wait := MIN(toDraw, View.WaitMs()) END;
		RETURN wait
	END Pulse;

	PROCEDURE (VAR s: Painter) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	(* Письмо «Кадр» приходит чаще кадров (последовательный режим): опрос Pulse и таймер After на его срок. *)
		VAR id, wait: INTEGER; f: Frame; ok: BOOLEAN;
	BEGIN
		WITH m: Frame DO
			wait := Pulse();
			IF wait >= 0 THEN f.pad := 0; ok := ActorV.After(self, wait, f, id) END
		ELSE
		END
	END Receive;

	PROCEDURE (p: Poller) Do;
	(* Шаг мира на нитях (THREADS): ActorV.Run и Attach в этом режиме нельзя, кадр опрашивает главный цикл (ActorV.Poll). Нити
		не запустились снова после границы (View.threads = 0, ADR 0160) — опрос кончен, кадр снова письмами исполнителя (Attach). *)
		VAR wait, id: INTEGER; f: Frame; ok: BOOLEAN;
	BEGIN
		IF p.chain = chain THEN
			wait := Pulse();
			IF wait < 0 THEN ActorV.PollEnd
			ELSIF View.threads > 0 THEN ActorV.Poll(p, wait)
			ELSE
				ActorV.PollEnd; INC(chain); ActorV.Attach;
				f.pad := 0; ok := ActorV.After(me, wait, f, id)
			END
		END
	END Do;

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res); IF res # 0 THEN RETURN def END;
		Strings.StringToInt(s, x, res); IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE Started (VAR threads: INTEGER);
	(* THREADS: нити шага мира. Итог — в Log (окно Log в GUI-процессе, ADR 0160) и в консоль: сколько рабочих нитей или отказ
		с причиной; отказ — threads := 0, шаг последовательный. *)
		VAR s: ARRAY 200 OF CHAR;
	BEGIN
		IF View.StartThreads(threads) THEN
			s := "Gl3dTrafficGui: рабочих нитей "; Num(ActorV.Workers(), s)
		ELSE
			s := "Gl3dTrafficGui: THREADS не включены, шаг последовательный: ";
			IF Kernel.ThisThread() = 0 THEN s := s + "проверка нити выключена (платформа без нитей)"
			ELSE s := s + "ActorV.StartWorkers = FALSE (Kernel.AllowThreads или запуск нити ОС)"
			END;
			threads := 0
		END;
		Log.String(s); Log.Ln; Console.WriteStr(s); Console.WriteLn
	END Started;

	PROCEDURE Start (meas, residents, transit: BOOLEAN; level: INTEGER);
		VAR f: Frame; s: Painter; res, id, cars, threads: INTEGER; s0: ARRAY 80 OF CHAR; ok: BOOLEAN; none: ActorV.Ref;
	BEGIN
		Win.HiDpi(GetInt("HIDPI", 0) # 0);	(* поверхность GL в физических пикселях (по умолчанию выкл.) *)
		measure := meas; frames := 0; slow := 0; worst := 0;
		IF ActorV.Workers() > 0 THEN ok := View.StartThreads(0) END;	(* нити с прошлого запуска — стоп до Init *)
		cars := GetInt("CARS", 5000); IF cars < 1 THEN cars := 1 ELSIF cars > View.MaxCars THEN cars := View.MaxCars END;
		IF residents THEN
			cars := GetInt("CARS", 8000); IF cars < 1 THEN cars := 1 ELSIF cars > View.MaxCars THEN cars := View.MaxCars END;
			TC.SetPopScale(GetInt("POP", 100));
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
		threads := GetInt("THREADS", 0);
		IF threads > 0 THEN Started(threads) END;
		diag := GetInt("DIAG", 0) # 0; pulses := 0; dFrames := 0; pulseMax := 0; stepMax := 0;
		IF diag THEN s0 := "Gl3dTrafficGui: diag, старт, нитей "; Num(threads, s0); Console.WriteStr(s0); Console.WriteLn END;
		allocs0 := Kernel.AllocCount();
		tick0 := T.tick; startT := Win.Ticks(); lastDraw := startT; lastSim := startT; stepsInFrame := 0; diagT := startT;
		INC(chain);
		IF threads > 0 THEN NEW(poller); poller.chain := chain; ActorV.Poll(poller, 0); RETURN END;
		ActorV.Attach;
		f.pad := 0; ok := ActorV.After(me, 0, f, id)
	END Start;

	PROCEDURE Run*; BEGIN Start(FALSE, FALSE, GetInt("BUSES", 1) # 0, 1) END Run;
	PROCEDURE Residents*; BEGIN Start(FALSE, TRUE, GetInt("BUSES", 1) # 0, 1) END Residents;
	PROCEDURE Fast60*; BEGIN Start(TRUE, FALSE, GetInt("BUSES", 0) # 0, 3) END Fast60;
	PROCEDURE FastPace*; BEGIN Start(TRUE, FALSE, FALSE, 1) END FastPace;	(* x1: за 8 с реального 8 +- 0,5 с модельного, шагов мира 4/с *)
	PROCEDURE FastResidents*; BEGIN Start(TRUE, TRUE, GetInt("BUSES", 0) # 0, 3) END FastResidents;
	PROCEDURE FastTransit*; BEGIN Start(TRUE, TRUE, TRUE, 3) END FastTransit;	(* жители, автобусы и пешеходы в окне: граница часа письмами, пешеходы и автобусы на кадрах *)

END Gl3dTrafficGui.

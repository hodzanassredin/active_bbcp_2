MODULE ObxTrafficView;
(** Плоский вид демо «Машины-акторы на дорогах» (ADR 0071): окно BlackBox, граф дорог Калуги и машины точками.
	Мир ObxTraffic (машины, светофоры, часы — акторы ActorV) считается в процессе окна. Кадр — актор ActorV и его
	таймер (как у ObxLifeView, ADR 0069): письмо «Кадр» приходит через frameMs мс; если мир затих, актор заказывает
	следующий шаг (ObxTraffic.Launch) и перерисовывает окно.

	Что видно. Север вверху. Дороги: серые тонкие линии по классам (магистрали толще); участок с машинами окрашен по
	средней скорости потока к пределу скорости — зелёный (свободно), жёлтый, красный (пробка, меньше 30 %).
	Машины — точки того же цвета по скорости. Светофоры — белые точки на перекрёстках. Строка состояния: модельное время,
	машин на дорогах и в гаражах, средняя скорость, шагов в секунду, поездок, наездов (должно быть 0).

	Команды:
		ObxTrafficView.Start	5000 машин, зерно 1;
		ObxTrafficView.Stop	остановить счёт (окно остаётся).
	Параметры командной строки BlackBox: --CARS машин (до 20000), --SEED зерно — для команды Start;
	--THREADS n — шаги мира считают n рабочих нитей ActorV (ADR 0079), окно опрашивает главный цикл (ActorV.Poll):
	шаг — параллельная половина на нитях и переходы по номерам в Idle; планы маршрутов считаются на нитях
	(по умолчанию; хеш мира не золотой, но не зависит от числа нитей), --PLANS 0 — планы в последовательной половине. *)

	IMPORT Services, Dialog, Strings, Views, Ports, Properties, Fonts, ActorV, Map := ObxTrafficMap, T := ObxTraffic;

	CONST
		frameMs = 16;

	TYPE
		View = POINTER TO RECORD (Views.View) END;
		Beat = RECORD (ActorV.Msg) chain, pad: INTEGER END;
		Painter = RECORD (ActorV.State) pad: INTEGER END;
		Poller = POINTER TO RECORD (Services.Action) chain: INTEGER END;	(* опрос главного цикла: мир на нитях (ADR 0079) *)

	VAR
		view: View; kind: ActorV.Kind; painter: ActorV.Ref; chain: INTEGER;
		running: BOOLEAN; cars, seed, threads: INTEGER;
		poller: Poller;
		frames-: INTEGER;	(** кадров нарисовано *)
		rate: INTEGER; rateAt: LONGINT; rateStep: INTEGER;
		draw: POINTER TO ARRAY OF BOOLEAN;	(* рисовать участок: одна линия на двусторонней дороге *)
		grey: ARRAY 7 OF Ports.Color;
		ramp: ARRAY 11 OF Ports.Color;	(* цвет по доле скорости: 0 красный .. 10 зелёный *)

	PROCEDURE Marks;
	(* Какие участки рисовать: один из двух встречных. *)
		VAR e, f, g: INTEGER; rev: BOOLEAN;
	BEGIN
		NEW(draw, Map.ne);
		FOR e := 0 TO Map.ne - 1 DO
			rev := FALSE;
			FOR f := Map.first[Map.eto[e]] TO Map.first[Map.eto[e] + 1] - 1 DO IF Map.eto[f] = Map.efrom[e] THEN rev := TRUE END END;
			draw[e] := ~rev OR (Map.efrom[e] < Map.eto[e])
		END
	END Marks;

	PROCEDURE Ratio (e: INTEGER): INTEGER;
	(* Средняя скорость потока на участке к пределу, 0..10; -1 — машин нет. *)
		VAR v, lim: INTEGER;
	BEGIN
		IF T.eN[e] = 0 THEN RETURN -1 END;
		v := T.eV[e] DIV T.eN[e]; lim := Map.espeed[e] * 277;
		v := SHORT(LONG(v) * 10 DIV lim); IF v > 10 THEN v := 10 END;
		RETURN v
	END Ratio;

	PROCEDURE (v: View) Restore* (f: Views.Frame; l, t, r, b: INTEGER);
		VAR w, h, u, statusH, ox, oy, pw, ph, e, k, x0, y0, x1, y1, i, c, d, nb: INTEGER; line, num: ARRAY 160 OF CHAR;
			font: Fonts.Font; sx, sy: LONGINT; col: Ports.Color; px, py, dx, dy: REAL;
	BEGIN
		v.context.GetSize(w, h);
		u := Ports.mm; statusH := 8 * u; font := Fonts.dir.Default();
		f.DrawRect(0, 0, w, h, Ports.fill, Ports.RGBColor(14, 16, 22));
		IF Map.nn = 0 THEN RETURN END;
		ox := 0; oy := statusH; pw := w; ph := h - statusH;
		IF LONG(pw) * Map.mapH > LONG(ph) * Map.mapW THEN pw := SHORT(LONG(ph) * Map.mapW DIV Map.mapH) ELSE ph := SHORT(LONG(pw) * Map.mapH DIV Map.mapW) END;
		FOR k := 0 TO 1 DO	(* сначала серые, потом окрашенные: цветные поверх *)
			FOR e := 0 TO Map.ne - 1 DO
				IF draw[e] THEN
					c := Ratio(e);
					IF (k = 0) & (c < 0) THEN col := grey[Map.ecls[e]]
					ELSIF (k = 1) & (c >= 0) THEN col := ramp[c]
					ELSE col := -1
					END;
					IF col # -1 THEN
						x0 := ox + SHORT(LONG(Map.nx[Map.efrom[e]]) * pw DIV Map.mapW); y0 := oy + SHORT((Map.mapH - LONG(Map.ny[Map.efrom[e]])) * ph DIV Map.mapH);
						IF Map.ecls[e] < 5 THEN nb := Map.ebn[e] ELSE nb := 0 END;	(* мелкие улицы — прямой линией: вдвое меньше вызовов рисования *)
						FOR i := 0 TO nb DO
							IF i < nb THEN
								x1 := ox + SHORT(LONG(Map.bx[Map.ebf[e] + i]) * pw DIV Map.mapW); y1 := oy + SHORT((Map.mapH - LONG(Map.by[Map.ebf[e] + i])) * ph DIV Map.mapH)
							ELSE
								x1 := ox + SHORT(LONG(Map.nx[Map.eto[e]]) * pw DIV Map.mapW); y1 := oy + SHORT((Map.mapH - LONG(Map.ny[Map.eto[e]])) * ph DIV Map.mapH)
							END;
							f.DrawLine(x0, y0, x1, y1, (1 + (6 - Map.ecls[e]) DIV 3 * k) * Ports.point, col);
							x0 := x1; y0 := y1
						END
					END
				END
			END
		END;
		d := 2 * Ports.point;
		FOR i := 0 TO T.nc - 1 DO
			IF T.cEdge[i] >= 0 THEN
				T.CarPos(i, px, py, dx, dy);
				c := SHORT(LONG(T.cSpd[i]) * 10 DIV (Map.espeed[T.cEdge[i]] * 277)); IF c > 10 THEN c := 10 END;
				x0 := ox + SHORT(ENTIER(px * pw / Map.mapW)); y0 := oy + SHORT(ENTIER((Map.mapH - py) * ph / Map.mapH));
				f.DrawRect(x0, y0, x0 + d, y0 + d, Ports.fill, ramp[c])
			END
		END;
		line := "время "; Strings.IntToString(T.tick * T.dtMs DIV 1000, num); line := line + num;
		line := line + " с, на дорогах "; Strings.IntToString(T.onRoad, num); line := line + num;
		line := line + " из "; Strings.IntToString(T.nc, num); line := line + num;
		line := line + ", средняя скорость "; Strings.IntToString(T.MeanSpeed() * 36 DIV 10000, num); line := line + num;
		line := line + " км/ч, шагов/с "; Strings.IntToString(rate, num); line := line + num;
		line := line + ", поездок "; Strings.IntToString(T.trips, num); line := line + num;
		line := line + ", наездов "; Strings.IntToString(T.collisions, num); line := line + num;
		f.DrawString(3 * u, 6 * u, Ports.white, line, font);
		f.DrawString(3 * u, h - u, Ports.RGBColor(150, 155, 165), "© OpenStreetMap contributors, ODbL", font);
		INC(frames)
	END Restore;

	PROCEDURE (v: View) HandlePropMsg- (VAR msg: Properties.Message);
	BEGIN
		WITH msg: Properties.SizePref DO
			IF (msg.w = Views.undefined) OR (msg.h = Views.undefined) THEN msg.w := 200 * Ports.mm; msg.h := 170 * Ports.mm END
		| msg: Properties.ResizePref DO msg.horFitToWin := TRUE; msg.verFitToWin := TRUE
		ELSE
		END
	END HandlePropMsg;

	PROCEDURE Pulse (): BOOLEAN;
	(* Один опрос окна (главная нить): шаг мира заказан, когда мир затих, и окно перерисовано. Пост: окно живо. *)
		VAR now: LONGINT; ok: BOOLEAN;
	BEGIN
		IF (view = NIL) OR (view.context = NIL) THEN running := FALSE; RETURN FALSE END;
		IF running & T.Idle() THEN
			now := Services.Ticks();
			IF now - rateAt >= 1000 THEN rate := SHORT((T.tick - rateStep) * 1000 DIV (now - rateAt)); rateAt := now; rateStep := T.tick END;
			IF threads > 0 THEN Views.Update(view, Views.keepFrames); T.Launch	(* на нитях сначала рисуем: пока нити молчат, мир не пишется *)
			ELSE T.Launch; Views.Update(view, Views.keepFrames)
			END
		ELSIF ~running & (threads > 0) & T.Idle() THEN
			ok := T.StartThreads(0); threads := 0	(* счёт остановлен, мир затих: нити больше не нужны *)
		END;
		RETURN TRUE
	END Pulse;

	PROCEDURE Tick (IN self: ActorV.Ref);
		VAR id: INTEGER; ok: BOOLEAN; b: Beat;
	BEGIN
		IF Pulse() THEN b.chain := chain; b.pad := 0; ok := ActorV.After(self, frameMs, b, id) END
	END Tick;

	PROCEDURE (p: Poller) Do;
	BEGIN
		IF p.chain = chain THEN
			IF Pulse() THEN ActorV.Poll(p, frameMs) ELSE ActorV.PollEnd END
		END
	END Do;

	PROCEDURE (VAR s: Painter) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: Beat DO IF m.chain = chain THEN Tick(self) END
		ELSE
		END
	END Receive;

	PROCEDURE StartChain;
		VAR b: Beat; id, res: INTEGER; ok: BOOLEAN; none: ActorV.Ref; s: Painter;
	BEGIN
		IF kind = NIL THEN
			ActorV.RegisterKind(s, kind, res); ASSERT(res = ActorV.ok, 100);
			ActorV.RegisterMsg(b, res); ASSERT(res = ActorV.ok, 101)
		END;
		IF ~ActorV.Alive(painter) THEN ActorV.Clear(none); ok := ActorV.Spawn(kind, none, painter); ASSERT(ok, 102) END;
		INC(chain); b.chain := chain; b.pad := 0;
		IF threads > 0 THEN	(* акторы на нитях, окно опрашивает главный цикл *)
			NEW(poller); poller.chain := chain; ActorV.Poll(poller, frameMs); RETURN
		END;
		ActorV.Attach;
		ok := ActorV.After(painter, frameMs, b, id)
	END StartChain;

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res); IF res # 0 THEN RETURN def END;
		Strings.StringToInt(s, x, res); IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE Start*;
		VAR res: INTEGER; ok: BOOLEAN;
	BEGIN
		cars := GetInt("CARS", 5000); seed := GetInt("SEED", 1);
		IF cars < 1 THEN cars := 1 ELSIF cars > 20000 THEN cars := 20000 END;
		IF ActorV.Workers() > 0 THEN ok := T.StartThreads(0) END;	(* Init идёт в Run: нити с прошлого запуска — стоп *)
		T.Init(cars, seed, res); ASSERT(res = 0, 100);
		threads := GetInt("THREADS", 0);
		IF threads > 0 THEN
			T.SetParPlans(GetInt("PLANS", 1) # 0);	(* планы маршрутов на нитях — по умолчанию включены (ADR 0079); --PLANS 0 — точный хеш *)
			IF ~T.StartThreads(threads) THEN threads := 0 END
		END;
		Marks;
		rate := 0; rateAt := Services.Ticks(); rateStep := 0; running := TRUE;
		IF (view = NIL) OR (view.context = NIL) THEN NEW(view); Views.OpenAux(view, "ObxTraffic") END;
		StartChain
	END Start;

	PROCEDURE Stop*;
	BEGIN
		running := FALSE
	END Stop;

	PROCEDURE Threads* (): INTEGER;
	(** Рабочих нитей, на которых идёт счёт (0 — последовательно). *)
	BEGIN
		RETURN threads
	END Threads;

	PROCEDURE Steps* (): INTEGER;
	(** Шагов мира сделано (для проверки окна). *)
	BEGIN
		RETURN T.tick
	END Steps;

BEGIN
	grey[0] := Ports.RGBColor(120, 120, 130); grey[1] := Ports.RGBColor(110, 110, 120); grey[2] := Ports.RGBColor(95, 95, 108);
	grey[3] := Ports.RGBColor(80, 80, 92); grey[4] := Ports.RGBColor(66, 66, 78); grey[5] := Ports.RGBColor(52, 52, 62); grey[6] := Ports.RGBColor(44, 44, 54);
	ramp[0] := Ports.RGBColor(230, 40, 40); ramp[1] := Ports.RGBColor(235, 70, 40); ramp[2] := Ports.RGBColor(240, 110, 40);
	ramp[3] := Ports.RGBColor(245, 160, 40); ramp[4] := Ports.RGBColor(245, 205, 50); ramp[5] := Ports.RGBColor(220, 225, 60);
	ramp[6] := Ports.RGBColor(180, 225, 70); ramp[7] := Ports.RGBColor(130, 225, 80); ramp[8] := Ports.RGBColor(90, 225, 100);
	ramp[9] := Ports.RGBColor(60, 220, 110); ramp[10] := Ports.RGBColor(50, 215, 125)
END ObxTrafficView.

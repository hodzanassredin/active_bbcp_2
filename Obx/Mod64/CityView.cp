MODULE ObxCityView;
(** Окно «Город и эпидемия»: мир ObxCity (виртуальные акторы — жители, места,
	районы) считается в процессе окна, раз в кадр окно рисует карту районов и
	кривую S, E, I, R внизу. Район закрашен тем краснее, чем больше доля
	болеющих сейчас (E + I) среди его жителей: красный при 30 % и больше, к концу
	вспышки район снова тёмный; точки — выборка жителей там, где
	они сейчас: днём они стягиваются в районы работы и школ, ночью возвращаются
	домой; цвет точки — состояние (зелёный S, жёлтый E, красный I, синий R).
	Кадр — актор ActorV и его таймер (ActorV.After, 16 мс): каждый кадр актор,
	если мир стоит на границе часа, заказывает следующий час (ObxCity.Launch),
	читает счётчики и перерисовывает окно; считают дирижёр часов и акторы мира в
	том же исполнителе ActorV порциями по несколько мс между событиями GTK
	(ADR 0069), своих действий Services и правок Loop.quantum у окна нет; сверху — сутки и час, число жителей и болеющих сейчас, закрыты ли
	школы и работы, и легенда цветов S, E, I, R; под картой — подпись цвета
	района, у осей графика — «сутки» и «% жителей».

	Команды:
		ObxCityView.Start	город 8 x 8 районов по 312 жителей, зерно 2, 120 суток;
		ObxCityView.Stop	остановить счёт (окно остаётся);
		ObxCityView.CloseSchools	закрыть школы: школьники остаются дома;
		ObxCityView.CloseWork	закрыть работы: работающие остаются дома;
		ObxCityView.OpenAll	открыть всё.

	Параметры командной строки BlackBox: --SIDE районов по стороне, --PD жителей
	в районе (кратно 24), --SEED зерно, --CASES заразных в начале, --DAYS суток
	ряда — для команды Start.

	Режим «карта» (команда StartMap): город — карта OpenStreetMap (--MAP файл,
	по умолчанию Калуга; --SEED, --CASES заразных в начале, по умолчанию 1/400
	жителей, --DAYS суток ряда, по умолчанию 200). Районы — ячейки сетки 1 км,
	закрашены по доле болеющих сейчас (красный при 10 % и больше); точки — здания
	(жилые окрашены цветом своего района, школы и магазины и работы — приглушённо);
	внизу карты — атрибуция «© OpenStreetMap contributors, ODbL». Кривая и
	легенда — как в синтетическом городе. *)

	IMPORT Dialog, Strings, Views, Ports, Properties, Fonts, ActorV, ObxCity, Map := ObxCityMap;

	CONST
		frameMs = 16;	(* между кадрами: около 60 в секунду *)
		maxDots = 6000;	(* точек жителей на карте *)
		heatSynth = 300; heatMap = 100;	(* доля болеющих сейчас в тысячных, при которой район красный до предела *)
		maxMapDots = 9000;	(* точек зданий на карте *)

	TYPE
		View = POINTER TO RECORD (Views.View) END;
		Beat = RECORD (ActorV.Msg) chain, pad: INTEGER END;	(* письмо «Кадр»; chain — поколение цепочки кадров *)
		Painter = RECORD (ActorV.State) pad: INTEGER END;

	VAR
		view: View; kind: ActorV.Kind; painter: ActorV.Ref; chain: INTEGER;
		running: BOOLEAN;
		side, pd, seed, cases, days: INTEGER;
		hour-: INTEGER;	(** модельный час мира *)
		frames-: INTEGER;	(** кадров нарисовано *)
		infected-: INTEGER;	(** заразных и скрытых сейчас: E + I *)
		total-: INTEGER;	(** жителей: S + E + I + R, не меняется *)
		color: ARRAY 4 OF Ports.Color;
		heatMax: INTEGER;	(* heatSynth или heatMap *)

	PROCEDURE Heat (share: INTEGER): Ports.Color;
	(* Цвет района по доле болеющих сейчас (E + I) в тысячных: от тёмно-синего при нуле
		к насыщенному красному при heatMax и выше. На карте — шкала точек зданий: синий, жёлтый, красный. *)
		VAR t, f, k: INTEGER;
	BEGIN
		t := share; IF t > heatMax THEN t := heatMax END;
		IF ObxCity.mapMode THEN
			f := t * 100 DIV heatMax;
			IF f < 50 THEN RETURN Ports.RGBColor(50 + 190 * f DIV 50, 90 + 110 * f DIV 50, 170 - 110 * f DIV 50)
			ELSE k := f - 50; RETURN Ports.RGBColor(240 - 5 * k DIV 50, 200 - 155 * k DIV 50, 60 - 15 * k DIV 50)
			END
		END;
		RETURN Ports.RGBColor(24 + t * 196 DIV heatMax, 30 + t * 8 DIV heatMax, 48 - t * 20 DIV heatMax)
	END Heat;

	PROCEDURE Dim (c: Ports.Color): Ports.Color;
	(* Цвет района на карте: тусклый оттенок шкалы поверх фона, чтобы точки зданий читались. *)
	BEGIN
		RETURN Ports.RGBColor(12 + (c MOD 256 - 12) * 30 DIV 100, 14 + (c DIV 256 MOD 256 - 14) * 30 DIV 100,
			22 + (c DIV 65536 MOD 256 - 22) * 30 DIV 100)
	END Dim;

	PROCEDURE DrawMap (f: Views.Frame; ox, oy, pw, ph, u: INTEGER);
	(* Карта OpenStreetMap в прямоугольнике pw x ph с левым верхним углом (ox, oy): районы по доле болеющих,
		точки зданий, атрибуция. Север вверху. *)
		VAR d, gx, gy, x, y, x1, y1, share, s, e, inf, rr, i, step, dot, k: INTEGER; w, h, cellM: LONGINT; font: Fonts.Font;
			dc: ARRAY 4096 OF Ports.Color; col: Ports.Color;
	BEGIN
		w := Map.mapW; h := Map.mapH; cellM := Map.defGrid;
		FOR d := 0 TO ObxCity.nd - 1 DO	(* районы: цвет по доле болеющих сейчас; пустые — не рисуем *)
			IF Map.distPop[d] > 0 THEN
				ObxCity.DistCounts(d, s, e, inf, rr);
				share := (e + inf) * 1000 DIV Map.distPop[d];
				IF d < LEN(dc) THEN dc[d] := Heat(share) END;
				gx := d MOD Map.gridW; gy := d DIV Map.gridW;
				x := ox + SHORT(LONG(gx) * cellM * pw DIV w); x1 := ox + SHORT(LONG(gx + 1) * cellM * pw DIV w);
				y := oy + SHORT((h - LONG(gy + 1) * cellM) * ph DIV h); y1 := oy + SHORT((h - LONG(gy) * cellM) * ph DIV h);
				IF y < oy THEN y := oy END;
				f.DrawRect(x + Ports.point, y + Ports.point, x1, y1, Ports.fill, Dim(Heat(share)))
			ELSIF d < LEN(dc) THEN dc[d] := Ports.RGBColor(40, 44, 58)
			END
		END;
		step := Map.nb DIV maxMapDots; IF step < 1 THEN step := 1 END;
		dot := 2 * Ports.point;
		i := 0;
		WHILE i < Map.nb DO
			k := Map.bkind[i];
			IF (k = Map.kSchool) OR (i MOD step = 0) THEN
				IF k = Map.kRes THEN
					IF Map.bdist[i] < LEN(dc) THEN col := dc[Map.bdist[i]] ELSE col := Ports.RGBColor(120, 130, 150) END
				ELSIF k = Map.kSchool THEN col := Ports.RGBColor(120, 220, 255)
				ELSIF k = Map.kShop THEN col := Ports.RGBColor(150, 140, 90)
				ELSE col := Ports.RGBColor(110, 118, 135)
				END;
				x := ox + SHORT(LONG(Map.bx[i]) * pw DIV w); y := oy + SHORT((h - Map.by[i]) * ph DIV h);
				f.DrawRect(x, y, x + dot, y + dot, Ports.fill, col)
			END;
			INC(i)
		END;
		font := Fonts.dir.Default();
		f.DrawRect(ox, oy + ph - 5 * u, ox + 62 * u, oy + ph, Ports.fill, Ports.RGBColor(12, 14, 22));
		f.DrawString(ox + u, oy + ph - u, Ports.RGBColor(200, 205, 215), "© OpenStreetMap contributors, ODbL", font)
	END DrawMap;

	PROCEDURE (v: View) Restore* (f: Views.Frame; l, t, r, b: INTEGER);
		VAR w, h, u, statusH, chartH, mapSide, ox, oy, cell, gap, dot, d, i, step, x, y, k, s, e, inf, rr, share,
			cx0, cx1, cy0, cy1, n, px, py, day, tick, sq, rowH, bx, bw, bh, dayStep: INTEGER;
			line, num: ARRAY 160 OF CHAR; font: Fonts.Font;
	BEGIN
		v.context.GetSize(w, h);
		u := Ports.mm; rowH := 6 * u; statusH := 3 * rowH + 2 * u; font := Fonts.dir.Default();
		IF w > 1000 * u THEN w := 1000 * u END;	(* до первой подгонки окно может быть огромным *)
		IF h > 1000 * u THEN h := 1000 * u END;
		f.DrawRect(0, 0, w, h, Ports.fill, Ports.RGBColor(12, 14, 22));
		IF (ObxCity.now >= 0) & (w > 60 * u) & (h > 90 * u) THEN
			chartH := h * 40 DIV 100;
			mapSide := h - statusH - chartH - 8 * u; IF mapSide > w THEN mapSide := w END;
			ox := (w - mapSide) DIV 2; oy := statusH;
			IF side > 0 THEN cell := mapSide DIV side ELSE cell := 1 END;
			gap := Ports.point; dot := 2 * Ports.point;
			IF ObxCity.mapMode THEN	(* карта: по ширине окна или по высоте, как позволяет отношение сторон *)
				bw := w; bh := SHORT(LONG(bw) * Map.mapH DIV Map.mapW);
				IF bh > mapSide THEN bh := mapSide; bw := SHORT(LONG(bh) * Map.mapW DIV Map.mapH) END;
				mapSide := bh; ox := (w - bw) DIV 2;
				DrawMap(f, ox, oy, bw, bh, u)
			ELSE
			FOR d := 0 TO ObxCity.nd - 1 DO	(* район: цвет по доле болеющих сейчас *)
				ObxCity.DistCounts(d, s, e, inf, rr);
				share := (e + inf) * 1000 DIV ObxCity.pd;
				x := ox + d MOD side * cell; y := oy + d DIV side * cell;
				f.DrawRect(x + gap, y + gap, x + cell - gap, y + cell - gap, Ports.fill, Heat(share))
			END;
			step := ObxCity.pop DIV maxDots; IF step < 1 THEN step := 1 END;
			i := 0;
			WHILE i < ObxCity.pop DO	(* жители там, где они сейчас; положение в районе — по номеру *)
				d := ObxCity.shownDist[i];
				x := ox + d MOD side * cell + 2 * gap + SHORT(LONG(i * 7919 MOD 1013) * (cell - 4 * gap - dot) DIV 1013);
				y := oy + d DIV side * cell + 2 * gap + SHORT(LONG(i * 6007 MOD 1009) * (cell - 4 * gap - dot) DIV 1009);
				f.DrawRect(x, y, x + dot, y + dot, Ports.fill, color[ObxCity.shownState[i]]);
				INC(i, step)
			END
			END;
			cx0 := 8 * u; cx1 := w - 4 * u; sq := 3 * u;	(* подпись цвета карты: градиент от 0 до heatMax *)
			y := oy + mapSide + 5 * u;
			IF ObxCity.mapMode THEN
				f.DrawString(3 * u, y, Ports.RGBColor(210, 218, 232), "район 1 км: доля болеющих сейчас", font)
			ELSE f.DrawString(3 * u, y, Ports.RGBColor(210, 218, 232), "район: доля болеющих сейчас", font)
			END;
			bx := w * 11 DIV 20; bw := w DIV 5; bh := 3 * u;
			FOR i := 0 TO 39 DO	(* 40 полос: единицы Ports мелкие, по одной на точку не рисуем *)
				f.DrawRect(bx + i * bw DIV 40, y - bh, bx + (i + 1) * bw DIV 40, y, Ports.fill, Heat(i * heatMax DIV 39))
			END;
			f.DrawString(bx - 8 * u, y, Ports.RGBColor(160, 170, 190), "0%", font);
			Strings.IntToString(heatMax DIV 10, num); num := num + "% и больше";
			f.DrawString(bx + bw + u, y, Ports.RGBColor(160, 170, 190), num, font);
			cy0 := oy + mapSide + 14 * u; cy1 := h - 6 * u;
			f.DrawRect(cx0, cy0, cx1, cy1, Ports.fill, Ports.RGBColor(20, 24, 36));
			f.DrawRect(cx0, cy0, cx1, cy1, 0, Ports.RGBColor(90, 100, 120));
			n := days * 24 - 1;
			dayStep := 10; IF days > 120 THEN dayStep := 20 END; IF days > 240 THEN dayStep := 50 END;
			day := 10;
			WHILE day < days DO	(* сетка и подписи суток *)
				x := cx0 + SHORT(LONG(day * 24) * (cx1 - cx0) DIV n);
				f.DrawLine(x, cy0, x, cy1, 0, Ports.RGBColor(50, 56, 72));
				Strings.IntToString(day, num); f.DrawString(x - u, cy1 + 4 * u, Ports.RGBColor(160, 170, 190), num, font);
				INC(day, dayStep)
			END;
			f.DrawString(u, cy0 - 2 * u, Ports.RGBColor(210, 218, 232), "% жителей", font);
			f.DrawString(u, cy1 + 4 * u, Ports.RGBColor(210, 218, 232), "сутки", font);
			FOR tick := 0 TO 2 DO
				y := cy1 - tick * (cy1 - cy0) DIV 2;
				f.DrawLine(cx0, y, cx1, y, 0, Ports.RGBColor(50, 56, 72));
				Strings.IntToString(tick * 50, num); num := num + "%"; f.DrawString(u, y + u, Ports.RGBColor(160, 170, 190), num, font)
			END;
			FOR k := 0 TO 3 DO
				px := -1; py := 0;
				FOR i := 0 TO ObxCity.now BY 3 DO
					x := cx0 + SHORT(LONG(i) * (cx1 - cx0) DIV n);
					CASE k OF
						0: s := ObxCity.serS[i]
					| 1: s := ObxCity.serE[i]
					| 2: s := ObxCity.serI[i]
					| 3: s := ObxCity.serR[i]
					END;
					y := cy1 - SHORT(LONG(s) * (cy1 - cy0) DIV ObxCity.pop);
					IF px >= 0 THEN f.DrawLine(px, py, x, y, (1 + k DIV 2) * Ports.point, color[k]) END;
					px := x; py := y
				END
			END;
			line := "сутки "; Strings.IntToString(hour DIV 24, num); line := line + num;
			line := line + ", час "; Strings.IntToString(hour MOD 24, num); line := line + num;
			line := line + "  |  жителей "; Strings.IntToString(total, num); line := line + num;
			line := line + "  |  болеют сейчас (E+I): "; Strings.IntToString(infected, num); line := line + num;
			IF ObxCity.kSchool IN ObxCity.closed THEN line := line + "; школы закрыты" END;
			IF ObxCity.kWork IN ObxCity.closed THEN line := line + "; работы закрыты" END;
			f.DrawString(3 * u, rowH, Ports.white, line, font);
			FOR k := 0 TO 3 DO	(* легенда: цвет точек и кривых *)
				x := 3 * u + k MOD 2 * (w DIV 2); y := (2 + k DIV 2) * rowH;
				f.DrawRect(x, y - sq, x + sq, y, Ports.fill, color[k]);
				CASE k OF
					0: line := "здоров (S)"
				| 1: line := "заражён, ещё не заразен (E)"
				| 2: line := "болен, заразен (I)"
				| 3: line := "переболел (R)"
				END;
				f.DrawString(x + sq + u, y, Ports.RGBColor(210, 218, 232), line, font)
			END
		END;
		INC(frames)
	END Restore;

	PROCEDURE (v: View) HandlePropMsg- (VAR msg: Properties.Message);
	BEGIN
		WITH msg: Properties.SizePref DO
			IF (msg.w = Views.undefined) OR (msg.h = Views.undefined) THEN
				msg.w := 170 * Ports.mm; msg.h := 220 * Ports.mm
			END
		| msg: Properties.ResizePref DO
			msg.horFitToWin := TRUE; msg.verFitToWin := TRUE
		ELSE
		END
	END HandlePropMsg;

	PROCEDURE Tick (IN self: ActorV.Ref);
	(* Кадр: если мир стоит на границе часа — заказать следующий час (ObxCity.Launch; считают дирижёр и
	   акторы мира в исполнителе между событиями GTK), прочитать счётчики, перерисовать окно, заказать кадр. *)
		VAR s, e, i, r, id: INTEGER; b: Beat; ok: BOOLEAN;
	BEGIN
		IF running & ObxCity.Idle() THEN
			IF ObxCity.now + 1 < days * 24 THEN ObxCity.Launch(ObxCity.now + 1) ELSE running := FALSE END
		END;
		hour := ObxCity.now;
		ObxCity.Counts(s, e, i, r);
		infected := e + i; total := s + e + i + r;
		IF (view # NIL) & (view.context # NIL) THEN
			Views.Update(view, Views.keepFrames);
			b.chain := chain; b.pad := 0; ok := ActorV.After(self, frameMs, b, id)
		ELSE running := FALSE
		END
	END Tick;

	PROCEDURE (VAR s: Painter) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: Beat DO
			IF m.chain = chain THEN Tick(self) END	(* письмо прежней цепочки (Start заново) гаснет *)
		ELSE
		END
	END Receive;

	PROCEDURE StartChain;
	(* Одна цепочка кадров: новое поколение, прежняя гаснет на ближайшем письме. *)
		VAR b: Beat; id, res: INTEGER; ok: BOOLEAN; none: ActorV.Ref; s: Painter;
	BEGIN
		IF kind = NIL THEN
			ActorV.RegisterKind(s, kind, res); ASSERT(res = ActorV.ok, 100);
			ActorV.RegisterMsg(b, res); ASSERT(res = ActorV.ok, 101)
		END;
		IF ~ActorV.Alive(painter) THEN ActorV.Clear(none); ok := ActorV.Spawn(kind, none, painter); ASSERT(ok, 102) END;
		INC(chain); b.chain := chain; b.pad := 0;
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
	(** Новый город и окно. *)
		VAR res, n: INTEGER;
	BEGIN
		side := GetInt("SIDE", 8); pd := GetInt("PD", 312); seed := GetInt("SEED", 2); days := GetInt("DAYS", 120);
		IF side < 2 THEN side := 2 ELSIF side > 16 THEN side := 16 END;
		pd := pd DIV 24 * 24; IF pd < 24 THEN pd := 24 ELSIF pd > 4800 THEN pd := 4800 END;
		IF days < 5 THEN days := 5 ELSIF days > ObxCity.maxDays THEN days := ObxCity.maxDays END;
		cases := GetInt("CASES", side * side * pd DIV 400); IF cases < 1 THEN cases := 1 END;
		ObxCity.Init(side, pd, seed, cases, 2, days, res); ASSERT(res = 0, 100);
		heatMax := heatSynth;
		n := ObxCity.Run(0); hour := 0; frames := 0;
		running := TRUE;
		IF (view = NIL) OR (view.context = NIL) THEN NEW(view); Views.OpenAux(view, "ObxCity") END;
		StartChain
	END Start;

	PROCEDURE StartMap*;
	(** Новый город по карте OpenStreetMap (по умолчанию Калуга) и окно. *)
		VAR res, n, at: INTEGER; path: ARRAY 512 OF CHAR;
	BEGIN
		Dialog.GetPar("MAP", path, res); IF (res # 0) OR (path = "") THEN path := Map.defPath END;
		seed := GetInt("SEED", 2); days := GetInt("DAYS", 200); cases := GetInt("CASES", -25); at := GetInt("AT", -2);
		IF days < 5 THEN days := 5 ELSIF days > ObxCity.maxDays THEN days := ObxCity.maxDays END;
		ObxCity.OpenMap(path, seed, cases, at, 2, days, res); ASSERT(res = 0, 100);
		heatMax := heatMap;
		n := ObxCity.Run(0); hour := 0; frames := 0;
		running := TRUE;
		IF (view = NIL) OR (view.context = NIL) THEN NEW(view); Views.OpenAux(view, "ObxCity") END;
		StartChain
	END StartMap;

	PROCEDURE Stop*;
	BEGIN
		running := FALSE
	END Stop;

	PROCEDURE CloseSchools*;
	(** Школы закрыты: школьники остаются дома. *)
	BEGIN
		IF ObxCity.now >= 0 THEN ObxCity.Close(ObxCity.Closing() + {ObxCity.kSchool}) END
	END CloseSchools;

	PROCEDURE CloseWork*;
	(** Работы закрыты: работающие остаются дома. *)
	BEGIN
		IF ObxCity.now >= 0 THEN ObxCity.Close(ObxCity.Closing() + {ObxCity.kWork}) END
	END CloseWork;

	PROCEDURE OpenAll*;
	BEGIN
		IF ObxCity.now >= 0 THEN ObxCity.Close({}) END
	END OpenAll;

BEGIN
	heatMax := heatSynth;
	color[0] := Ports.RGBColor(70, 210, 110); color[1] := Ports.RGBColor(255, 200, 60);
	color[2] := Ports.RGBColor(255, 70, 70); color[3] := Ports.RGBColor(90, 150, 255)
END ObxCityView.

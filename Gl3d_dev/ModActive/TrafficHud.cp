MODULE Gl3d_devTrafficHud;
(** Консольный прогон окна жителей без окна: путь Gl3dTrafficGui.Residents (автобусы и пешеходы, Prepare(START), шаги из Gl3dTraffic.Sim
	на нитях) и раз в STEP модельных минут — строки табло (Gl3dTraffic.HudLines) и сверка сумм в консоль. Параметры командной строки: CARS (8000),
	HALF (0 — весь город), THREADS (8), START (7), HOURS (3), STEP (10). Проверка сумм табло на полном городе (docs/traffic.md).
	Jam — трасса затора по минутам (ADR 0215). *)

	IMPORT Console, Strings, ActorV, Map := ObxTrafficMap, T := ObxTraffic, Ped := ObxTrafficPed, View := Gl3dTraffic, City := ObxCity, TC := ObxTrafficCity;

	VAR
		lBase, lHead, lTail, lTailLen, lCars: POINTER TO ARRAY OF INTEGER;	(* Jam: по полосам *)
		lDead: POINTER TO ARRAY OF BOOLEAN; ev, ec, pE, pP: POINTER TO ARRAY OF INTEGER; nLine: INTEGER;
		nL: INTEGER;

	PROCEDURE Line (IN s: ARRAY OF CHAR);
	BEGIN
		Console.WriteStr(s); Console.WriteLn
	END Line;

	PROCEDURE Time;
		VAR sec: INTEGER; s: ARRAY 16 OF CHAR;
	BEGIN
		sec := (T.startTod + T.tick DIV 4) MOD 86400;
		s := "== 00:00:00"; s[3] := CHR(48 + sec DIV 36000); s[4] := CHR(48 + sec DIV 3600 MOD 10);
		s[6] := CHR(48 + sec DIV 60 MOD 60 DIV 10); s[7] := CHR(48 + sec DIV 60 MOD 10); s[9] := CHR(48 + sec MOD 60 DIV 10); s[10] := CHR(48 + sec MOD 10);
		Line(s)
	END Time;

	PROCEDURE Sums;
	(* Сверка сумм табло: жители и машины. *)
		VAR c: T.Census; drv, st, bg, pk, parts: INTEGER; s: ARRAY 400 OF CHAR; num: ARRAY 24 OF CHAR;
	BEGIN
		T.residents(c); T.Fleet(drv, st, bg, pk);
		parts := c.asleep + c.home + c.work + c.school + c.shop + c.walk + c.waitBus + c.onBus + c.waitCar + c.inCar;
		s := "СВЕРКА жители "; Strings.IntToString(parts, num); s := s + num; s := s + " из "; Strings.IntToString(c.total, num); s := s + num;
		s := s + ", машины "; Strings.IntToString(drv + st + bg + pk, num); s := s + num; s := s + " из "; Strings.IntToString(T.nPriv, num); s := s + num;
		s := s + ", в машине - с жителем "; Strings.IntToString(c.inCar - drv - st, num); s := s + num;
		s := s + ", пешком - (идут + дошли + приехали) "; Strings.IntToString(c.walk - Ped.active - TC.fnCount - T.Arrivals(), num); s := s + num;
		s := s + ", автобусом "; Strings.IntToString(TC.byBus, num); s := s + num; s := s + " из "; Strings.IntToString(TC.ordered, num); s := s + num;
		IF (parts = c.total) & (drv + st + bg + pk = T.nPriv) & (c.inCar = drv + st) & (bg = 0) THEN s := s + " ОК" ELSE s := s + " НЕ СХОДИТСЯ" END;
		Line(s)
	END Sums;


	PROCEDURE Num (VAR s: ARRAY OF CHAR; IN name: ARRAY OF CHAR; x: INTEGER);
		VAR num: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, num); s := s + " " + name + "=" + num
	END Num;

	PROCEDURE Full (e: INTEGER): BOOLEAN;
	(* Участок e не примет машину (как ObxTraffic.Admit): за хвостом каждой полосы нет места на машину с зазором. *)
		VAR l, bt, bl: INTEGER;
	BEGIN
		bt := -1; bl := 0;
		FOR l := lBase[e] TO lBase[e] + Map.elanes[e] - 1 DO
			IF lTail[l] > bt THEN bt := lTail[l]; bl := l END
		END;
		RETURN bt < lTailLen[bl] + 2000
	END Full;

	PROCEDURE Grp (e: INTEGER): INTEGER;
	(* Группа подходов участка, как ObxTraffic.egrp: по последнему отрезку. *)
		VAR px, py, dx, dy: INTEGER;
	BEGIN
		IF Map.ebn[e] > 0 THEN px := Map.bx[Map.ebf[e] + Map.ebn[e] - 1]; py := Map.by[Map.ebf[e] + Map.ebn[e] - 1]
		ELSE px := Map.nx[Map.efrom[e]]; py := Map.ny[Map.efrom[e]]
		END;
		dx := ABS(Map.nx[Map.eto[e]] - px); dy := ABS(Map.ny[Map.eto[e]] - py);
		IF dx >= dy THEN RETURN 0 ELSE RETURN 1 END
	END Grp;

	PROCEDURE JamLine (dep, arr: INTEGER);
	(* Строка трассы затора: машины на дороге, скорость, участки с нулевой скоростью, головы полос у конца участка (красный / нет места),
		мёртвые полосы — наибольшее множество полос, голова которых ждёт место на участке, все полосы которого в этом же множестве (цикл ожидания
		и всё, что в него упирается). *)
		VAR i, e, l, node, n, nMov, sumV, nEdges, nZero, hRed, hFull, hOther, dead, deadCars, deadEdges, garWait, drv, st, bg, pk, ne, k, frozen: INTEGER;
			ch: BOOLEAN; s: ARRAY 400 OF CHAR;
	BEGIN
		FOR e := 0 TO Map.ne - 1 DO ev[e] := 0; ec[e] := 0 END;
		FOR l := 0 TO nL - 1 DO lHead[l] := -1; lTail[l] := MAX(INTEGER); lTailLen[l] := 4500; lCars[l] := 0; lDead[l] := FALSE END;
		n := 0; nMov := 0; sumV := 0;
		FOR i := 0 TO T.nc - 1 DO
			e := T.cEdge[i];
			IF (e >= 0) & (T.cMode[i] = 0) THEN
				INC(n); INC(sumV, T.cSpd[i] DIV 10); IF T.cSpd[i] > 0 THEN INC(nMov) END;
				INC(ec[e]); INC(ev[e], T.cSpd[i] DIV 10);
				l := T.cLane[i]; INC(lCars[l]);
				IF (lHead[l] < 0) OR (T.cPos[i] > T.cPos[lHead[l]]) THEN lHead[l] := i END;
				IF T.cPos[i] < lTail[l] THEN lTail[l] := T.cPos[i]; IF i >= T.nPriv THEN lTailLen[l] := 12000 ELSE lTailLen[l] := 4500 END END
			ELSIF e >= 0 THEN INC(n); INC(sumV, T.cSpd[i] DIV 10); IF T.cSpd[i] > 0 THEN INC(nMov) END; INC(ec[e]); INC(ev[e], T.cSpd[i] DIV 10)
			END
		END;
		nEdges := 0; nZero := 0;
		FOR e := 0 TO Map.ne - 1 DO IF ec[e] > 0 THEN INC(nEdges); IF ev[e] = 0 THEN INC(nZero) END END END;
		hRed := 0; hFull := 0; hOther := 0;
		FOR l := 0 TO nL - 1 DO
			i := lHead[l];
			IF (i >= 0) & (T.cSpd[i] = 0) THEN	(* голова стоит: у конца участка или за хвостом следующего (лидер снимка) *)
				e := T.cEdge[i]; node := Map.eto[e];
				IF (Map.sig[node] = 1) & (T.lightG[node] # Grp(e)) THEN INC(hRed)
				ELSIF (T.cNext[i] >= 0) & Full(T.cNext[i]) THEN INC(hFull); lDead[l] := TRUE
				ELSE INC(hOther)
				END
			END
		END;
		REPEAT	(* наибольшая неподвижная точка: полоса мертва, если все полосы участка, которого она ждёт, мертвы *)
			ch := FALSE;
			FOR l := 0 TO nL - 1 DO
				IF lDead[l] THEN
					ne := T.cNext[lHead[l]];
					FOR k := lBase[ne] TO lBase[ne] + Map.elanes[ne] - 1 DO
						IF lDead[l] & ~lDead[k] THEN lDead[l] := FALSE; ch := TRUE END
					END
				END
			END
		UNTIL ~ch;
		dead := 0; deadCars := 0; deadEdges := 0;
		FOR l := 0 TO nL - 1 DO IF lDead[l] THEN INC(dead); INC(deadCars, lCars[l]) END END;
		FOR e := 0 TO Map.ne - 1 DO
			k := 0; FOR l := lBase[e] TO lBase[e] + Map.elanes[e] - 1 DO IF lDead[l] THEN INC(k) END END;
			IF k > 0 THEN INC(deadEdges) END
		END;
		frozen := -1;
		IF nLine MOD 10 = 0 THEN	(* раз в 10 минут: машины на том же месте, что 10 минут назад *)
			IF nLine > 0 THEN frozen := 0; FOR i := 0 TO T.nc - 1 DO IF (T.cEdge[i] >= 0) & (T.cEdge[i] = pE[i]) & (T.cPos[i] = pP[i]) THEN INC(frozen) END END END;
			FOR i := 0 TO T.nc - 1 DO pE[i] := T.cEdge[i]; pP[i] := T.cPos[i] END
		END;
		INC(nLine);
		T.Fleet(drv, st, bg, pk);
		s := "JAM"; Num(s, "road", n); Num(s, "dep", dep); Num(s, "arr", arr); Num(s, "moving", nMov);
		IF n > 0 THEN Num(s, "v_kmh10", sumV * 36 DIV 100 DIV n) ELSE Num(s, "v_kmh10", 0) END;
		Num(s, "edges", nEdges); IF nEdges > 0 THEN Num(s, "zero_pm", nZero * 1000 DIV nEdges) ELSE Num(s, "zero_pm", 0) END;
		Num(s, "headRed", hRed); Num(s, "headFull", hFull); Num(s, "headOther", hOther);
		Num(s, "deadLanes", dead); Num(s, "deadEdges", deadEdges); Num(s, "deadCars", deadCars); Num(s, "garageWait", st); Num(s, "forced", T.forced); IF frozen >= 0 THEN Num(s, "frozen10", frozen) END;
		Line(s)
	END JamLine;


	PROCEDURE Jam*;
	(** Трасса затора (разбор ADR 0215): путь Probe, каждую модельную минуту строка JAM (машины на дороге, выехало и приехало за минуту, едущих,
		средняя скорость в десятых км/ч, участков с машинами и доля участков с нулевой скоростью в промилле, головы полос у стоп-линии:
		красный / нет места на следующем участке / прочее, мёртвые полосы, участки и машины в цикле ожидания, ждут выезда из гаража) и раз в STEP минут — табло.
		Параметры: CARS, HALF, THREADS, START, HOURS, STEP, POP (100), MESO (0; 1 — мезо вне зоны 1600 м вокруг центра карты, как окно). *)
		VAR res, threads, start, hours, step, next, nextMin, last, i, e, tr0, rd0, dep, arr: INTEGER; s, num: ARRAY 64 OF CHAR; h: View.HudText;
	BEGIN
		TC.SetPopScale(View.Par("POP", 100)); TC.Transit(TRUE); TC.SetShares(View.Par("WALK", 600), View.Par("BUS", 300), View.Par("CAR", 500), 1200);
		TC.Open(1, 5, View.Par("CARS", 8000), 2, 30, View.Par("HALF", 0), res);
		IF res # 0 THEN Strings.IntToString(res, num); s := "Gl3d_devTrafficHud: Open, код "; s := s + num; Line(s); RETURN END;
		NEW(lBase, Map.ne); nL := 0;
		FOR e := 0 TO Map.ne - 1 DO lBase[e] := nL; INC(nL, Map.elanes[e]) END;
		NEW(ev, Map.ne); NEW(ec, Map.ne); NEW(pE, T.nc); NEW(pP, T.nc); nLine := 0; NEW(lHead, nL); NEW(lTail, nL); NEW(lTailLen, nL); NEW(lCars, nL); NEW(lDead, nL);
		IF View.Par("MESO", 0) = 1 THEN T.SetMeso(TRUE); T.SetZone(1600) END;
		start := View.Par("START", 7); hours := View.Par("HOURS", 3); step := View.Par("STEP", 30) * 240;
		TC.Prepare(start, 0);
		threads := View.Par("THREADS", 8);
		IF (threads > 0) & ~View.StartThreads(threads) THEN Line("Gl3d_devTrafficHud: нити не запущены") END;
		View.SetSpeed(3);
		next := T.tick; nextMin := T.tick; last := T.tick + hours * 14400; tr0 := T.trips; rd0 := T.onRoad;
		WHILE T.tick < last DO
			IF View.Sim(0.25, TRUE) THEN END;
			IF T.Idle() & (T.tick >= nextMin) THEN
				Time; arr := T.trips - tr0; dep := T.onRoad - rd0 + arr; tr0 := T.trips; rd0 := T.onRoad;
				JamLine(dep, arr); nextMin := nextMin + 240;
				IF T.tick >= next THEN View.HudRefresh; View.HudLines(h); FOR i := 0 TO h.n - 1 DO Line(h.s[i]) END; next := next + step END
			END
		END;
		WHILE ~T.Idle() DO END;
		IF threads > 0 THEN IF View.StartThreads(0) THEN END END;
		TC.Close; City.Close({}); TC.Transit(FALSE)
	END Jam;

	PROCEDURE Probe*;
		VAR res, threads, start, hours, step, next, last, i: INTEGER; s, num: ARRAY 64 OF CHAR; h: View.HudText;
	BEGIN
		TC.SetPopScale(100); TC.Transit(TRUE); TC.SetShares(600, 300, 500, 1200);
		TC.Open(1, 5, View.Par("CARS", 8000), 2, 30, View.Par("HALF", 0), res);
		IF res # 0 THEN Strings.IntToString(res, num); s := "Gl3d_devTrafficHud: Open, код "; s := s + num; Line(s); RETURN END;
		start := View.Par("START", 7); hours := View.Par("HOURS", 3); step := View.Par("STEP", 10) * 240;
		TC.Prepare(start, 0);
		threads := View.Par("THREADS", 8);
		IF (threads > 0) & ~View.StartThreads(threads) THEN Line("Gl3d_devTrafficHud: нити не запущены") END;
		View.SetSpeed(3);
		next := T.tick; last := T.tick + hours * 14400;
		WHILE T.tick < last DO
			IF View.Sim(0.25, TRUE) THEN END;
			IF T.Idle() & (T.tick >= next) THEN
				View.HudRefresh; View.HudLines(h); Time;
				FOR i := 0 TO h.n - 1 DO Line(h.s[i]) END;
				Sums; Line("--");
				next := next + step
			END
		END;
		WHILE ~T.Idle() DO END;
		IF threads > 0 THEN IF View.StartThreads(0) THEN END END;
		TC.Close; City.Close({}); TC.Transit(FALSE)
	END Probe;

END Gl3d_devTrafficHud.

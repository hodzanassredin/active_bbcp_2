MODULE ObxTrafficCity;
(** Жители города едут по расписанию (ADR 0076). ObxCity держит жителей (виртуальные акторы ActorVGrain): пока житель дома или
	на работе, он пассивен и лежит в хранилище (MemStore или FileStore, куски по ADR 0058/0059), к сроку ноги его будит
	напоминание ActorVRemind. Нога между разными местами — поездка: житель зовёт Travel этого модуля, поездка берёт свободную
	машину пула ObxTraffic и идёт по графу дорог в двух моделях (IDM у камеры, мезо вне её; ADR 0075), маршрут — A* по загрузке
	участков. Приехавшая машина говорит NextArrival, житель получает Arrived и приходит в место назначения; машина свободна.

	Час города t идёт так: ObxCity.BeginHour (напоминания будят жителей, поездки встают в ячейки минут часа со случайным
	выездом внутри часа), затем 60 минут по 240 шагов ObxTraffic (в начале минуты поездки минуты берут свободные машины, в
	конце забираются прибытия), затем ObxCity.EndHour (заражения в местах, выгрузка, ряды). Пока на дорогах никого нет и поездок
	нет, час пропускается целиком (FastForward). Нет свободной машины — поездка ждёт в очереди (waited).

	Место жителя — здание карты (ObxCityMap.bx, by); перекрёсток графа — ближайший к зданию (сетка 250 м). Карта города и граф
	дорог в одной проекции с одним началом (юго-запад рамки), поэтому координаты сравнимы без пересчёта; вырезка карты (Crop)
	сдвигает начало — сдвиг учитывается.

	Пока житель в пути, он числится на прежнем месте (заражает и заражается там, если час кончился раньше приезда); при
	приезде в течение часа место сменится до итога часа.

	Не публичный интерфейс ядра: модуль примера. *)

	IMPORT Math, Services, ActorV, VG := ActorVGrain, City := ObxCity, CMap := ObxCityMap, T := ObxTraffic, Map := ObxTrafficMap, Bus := ObxTrafficBus, Ped := ObxTrafficPed;

	CONST
		ok* = 0;
		hourTicks = 14400; minTicks = 240; cell = 250;
		mCar* = 0; mWalk* = 1; mBus* = 2;	(** вид поездки **)
		finCap = 262144; busRadius = 600; defCarFixed = 420;
		mutWholeBoundary* = 0;	(** порча: граница часа на нитях — целиком в одном вызове Advance, как до ADR 0178 (кадр ждёт итога часа) **)
		mutPlannedInTrip* = 1;	(** порча: в пути на табло — с заказа поездки в начале часа, а не с выхода (как до ADR 0214) **)
		mutBusFaster* = 2;	(** порча: автобус — только если быстрее машины (как до ADR 0214) **)
		defBusSlack = 200;	(* автобус доступен, если его время не больше машины x defBusSlack / 100 (ADR 0214) *)
		sliceMs = 4;	(* граница часа на нитях: работы на один вызов Advance, мс (ADR 0178) *)
		pieceN = 512;	(* кусок начала часа: напоминаний или писем *)
		pieceCells = 4096;	(* кусок итога часа: ячеек прохода выгрузки *)

	TYPE
		Ints = POINTER TO ARRAY OF INTEGER;

	VAR
		offX, offY, gw, gh, nPlaces, nCars, tCap, tFreeHead, qHead, qCount, nFree, inBuckets: INTEGER;
		nodeOf, cellStart, cellNodes: Ints;
		tWho, tFrom, tTo, tDep, tNext: Ints; bucket: ARRAY 60 OF INTEGER;
		tKind: Ints;	(* вид места, откуда поездка (ObxCity.KindOfCode): табло, ADR 0214 *)
		carKind: Ints;	(* по машине: вид места, откуда едет житель (поездка взята машиной) *)
		fnKind: Ints;	(* кольцо приехавших пешком и автобусом: вид места, откуда шли *)
		outOf: ARRAY 4 OF INTEGER;	(* вышли из места этого вида и не пришли (в пути) *)
		carTrips-: INTEGER;	(** поездок, взятых машиной и не приехавших: жители в машине (едет или выезжает) **)
		tMode, tStage, tLine, tSi, tSj, tStA, tStB: Ints;	(* вид поездки; этап (0 пешком до цели / до остановки, 1 ждёт автобус, 2 в автобусе, 3 пешком от остановки); маршрут, места остановок, перекрёстки остановок *)
		fnWho: Ints; fnHead: INTEGER; fnCount-: INTEGER;	(** fnCount: дошедших пешком и автобусом, ждущих границы минуты (Drain) **)	(* закончившие поездку пешком и автобусом: кольцо, разбирается на границе минуты *)
		wantTransit, modesOn-, busOn: BOOLEAN;
		popScale-: INTEGER;	(* вместимость зданий, проценты от карты (SetPopScale) *)
		wPm, bPm, cPm, walkMax, carFixed, busSlack: INTEGER;	(* ...; время «дойти до машины и припарковаться», с (принято 420) *)	(* доли видов поездки (веса среди доступных) и предел пешей поездки, м *)
		byCar-, byWalk-, byBus-, busFallback-: INTEGER;	(** поездок по видам; автобусных, у которых не нашёлся пеший путь (стали машиной) **)
		queue, freeCars: Ints;
		ordered-, arrived-, waited-, inFlight-, peakRoad-, hours-, skipped-: INTEGER;
		(** заказано поездок; приехало; ждали свободной машины; поездок не кончено (с заказа в начале часа, вместе с ещё не вышедшими; жители в пути — Stats); наибольшее число машин на дорогах в конце минуты;
			часов проведено; часов пропущено целиком (дорога пуста) **)
		ready, hourOpen: BOOLEAN; openHour: INTEGER;
		hPhase, hNew: INTEGER;	(* граница часа кусками на нитях: 0 — нет, 1 — итог часа, 2 — начало часа hNew *)
		mutations*: SET;

	(* --- ближайший перекрёсток --------------------------------------------------------------- *)

	PROCEDURE CellOf (x, y: INTEGER): INTEGER;
		VAR cx, cy: INTEGER;
	BEGIN
		cx := x DIV cell; cy := y DIV cell;
		IF cx < 0 THEN cx := 0 ELSIF cx >= gw THEN cx := gw - 1 END;
		IF cy < 0 THEN cy := 0 ELSIF cy >= gh THEN cy := gh - 1 END;
		RETURN cy * gw + cx
	END CellOf;

	PROCEDURE BuildGrid;
		VAR i, c: INTEGER; fill: Ints;
	BEGIN
		gw := Map.mapW DIV cell + 1; gh := Map.mapH DIV cell + 1;
		NEW(cellStart, gw * gh + 1); NEW(cellNodes, Map.nn); NEW(fill, gw * gh);
		FOR i := 0 TO gw * gh DO cellStart[i] := 0 END;
		FOR i := 0 TO Map.nn - 1 DO
			c := CellOf(Map.nx[i], Map.ny[i]); INC(cellStart[c + 1])
		END;
		FOR i := 1 TO gw * gh DO INC(cellStart[i], cellStart[i - 1]) END;
		FOR i := 0 TO gw * gh - 1 DO fill[i] := cellStart[i] END;
		FOR i := 0 TO Map.nn - 1 DO
			c := CellOf(Map.nx[i], Map.ny[i]); cellNodes[fill[c]] := i; INC(fill[c])
		END
	END BuildGrid;

	PROCEDURE Nearest (x, y: INTEGER): INTEGER;
	(* Ближайший к (x, y), м, перекрёсток графа: кольца ячеек, пока найденный не ближе края следующего кольца. *)
		VAR cx, cy, r, i, j, c, k, best: INTEGER; d, bd, lim: LONGINT; dx, dy: INTEGER;
	BEGIN
		cx := x DIV cell; cy := y DIV cell;
		IF cx < 0 THEN cx := 0 ELSIF cx >= gw THEN cx := gw - 1 END;
		IF cy < 0 THEN cy := 0 ELSIF cy >= gh THEN cy := gh - 1 END;
		best := -1; bd := 0; r := 0;
		WHILE r <= gw + gh DO
			FOR j := cy - r TO cy + r DO
				FOR i := cx - r TO cx + r DO
					IF (j >= 0) & (j < gh) & (i >= 0) & (i < gw) & ((ABS(j - cy) = r) OR (ABS(i - cx) = r)) THEN
						c := j * gw + i;
						FOR k := cellStart[c] TO cellStart[c + 1] - 1 DO
							dx := Map.nx[cellNodes[k]] - x; dy := Map.ny[cellNodes[k]] - y;
							d := LONG(dx) * dx + LONG(dy) * dy;
							IF (best < 0) OR (d < bd) OR ((d = bd) & (cellNodes[k] < best)) THEN best := cellNodes[k]; bd := d END
						END
					END
				END
			END;
			IF best >= 0 THEN
				lim := LONG(r) * cell;
				IF bd <= lim * lim THEN RETURN best END
			END;
			INC(r)
		END;
		RETURN best
	END Nearest;

	PROCEDURE NodeOfPlace (u: INTEGER): INTEGER;
		VAR b: INTEGER;
	BEGIN
		IF nodeOf[u] < 0 THEN
			b := CMap.ubld[u];
			nodeOf[u] := Nearest(CMap.bx[b] + offX, CMap.by[b] + offY)
		END;
		RETURN nodeOf[u]
	END NodeOfPlace;

	(* --- поездки ------------------------------------------------------------------------------ *)

	PROCEDURE Grow;
		VAR n, i: INTEGER; a, b, c, d, e, f0, f1, f2, f3, f4, f5, f6, f7: Ints;
	BEGIN
		n := tCap * 2; IF n < 1024 THEN n := 1024 END;
		NEW(a, n); NEW(b, n); NEW(c, n); NEW(d, n); NEW(e, n); NEW(f0, n); NEW(f1, n); NEW(f2, n); NEW(f3, n); NEW(f4, n); NEW(f5, n); NEW(f6, n); NEW(f7, n);
		FOR i := 0 TO tCap - 1 DO
			a[i] := tWho[i]; b[i] := tFrom[i]; c[i] := tTo[i]; d[i] := tDep[i]; e[i] := tNext[i];
			f0[i] := tMode[i]; f1[i] := tStage[i]; f2[i] := tLine[i]; f3[i] := tSi[i]; f4[i] := tSj[i]; f5[i] := tStA[i]; f6[i] := tStB[i]; f7[i] := tKind[i]
		END;
		FOR i := tCap TO n - 2 DO e[i] := i + 1 END;
		e[n - 1] := tFreeHead; tFreeHead := tCap;
		tWho := a; tFrom := b; tTo := c; tDep := d; tNext := e; tCap := n;
		tMode := f0; tStage := f1; tLine := f2; tSi := f3; tSj := f4; tStA := f5; tStB := f6; tKind := f7
	END Grow;

	PROCEDURE NewTrip (): INTEGER;
		VAR k: INTEGER;
	BEGIN
		IF tFreeHead < 0 THEN Grow END;
		k := tFreeHead; tFreeHead := tNext[k];
		RETURN k
	END NewTrip;

	PROCEDURE Enqueue (k: INTEGER);
		VAR n, i: INTEGER; q: Ints;
	BEGIN
		IF qCount = LEN(queue^) THEN
			n := LEN(queue^) * 2; NEW(q, n);
			FOR i := 0 TO qCount - 1 DO q[i] := queue[(qHead + i) MOD LEN(queue^)] END;
			queue := q; qHead := 0
		END;
		queue[(qHead + qCount) MOD LEN(queue^)] := k; INC(qCount)
	END Enqueue;

	PROCEDURE Choose (who, hour, a, b: INTEGER; OUT line, si, sj: INTEGER): INTEGER;
	(* Вид поездки (ADR 0078, 0214): среди доступных вариантов бросок по весам. Пешком — если прямая между перекрёстками не длиннее walkMax; автобусом — если
		есть маршрут с остановками в busRadius м от обоих концов и его время (пешком, ожидание, езда) не больше времени машины x busSlack / 100 (машина:
		carFixed на дойти и припарковаться + прямая x 1,3 при 8 м/с; до ADR 0214 — только если быстрее машины: автобус выбирала 1 поездка из
		тысяч); машиной — всегда. *)
		VAR dx, dy, d, wW, bW, cW, tot, r, secs, carSecs: INTEGER; fl: REAL;
	BEGIN
		line := -1; si := 0; sj := 0;
		dx := Map.nx[b] - Map.nx[a]; dy := Map.ny[b] - Map.ny[a];
		fl := Math.Sqrt(dx * 1.0 * dx + dy * 1.0 * dy); d := SHORT(ENTIER(fl));
		wW := 0; bW := 0; cW := cPm;
		IF d <= walkMax THEN wW := wPm END;
		IF busOn & Bus.Ride(Map.nx[a], Map.ny[a], Map.nx[b], Map.ny[b], busRadius, line, si, sj, secs) THEN
			carSecs := carFixed + d * 13 DIV 10 DIV 8;
			IF mutBusFaster IN mutations THEN
				IF secs < carSecs THEN bW := bPm END
			ELSIF secs <= carSecs * busSlack DIV 100 THEN bW := bPm
			END
		END;
		tot := wW + bW + cW;
		IF tot <= 0 THEN RETURN mCar END;
		r := City.Roll(who, hour, 62) MOD tot;
		IF r < wW THEN RETURN mWalk END;
		IF r < wW + bW THEN RETURN mBus END;
		RETURN mCar
	END Choose;

	PROCEDURE Hook (who, from, to, hour: INTEGER): BOOLEAN;
	(* ObxCity.Travel: поездка встаёт в ячейку минуты со случайным выездом внутри часа. *)
		VAR a, b, k, dep, minute, mode, ln, si, sj: INTEGER;
	BEGIN
		a := NodeOfPlace(from); b := NodeOfPlace(to);
		IF a = b THEN RETURN FALSE END;
		mode := mCar; ln := -1; si := 0; sj := 0;
		IF modesOn THEN mode := Choose(who, hour, a, b, ln, si, sj) END;
		k := NewTrip();
		dep := hour * hourTicks + City.Roll(who, hour, 61) MOD hourTicks;
		tWho[k] := who; tFrom[k] := a; tTo[k] := b; tDep[k] := dep;
		tMode[k] := mode; tStage[k] := 0; tLine[k] := ln; tSi[k] := si; tSj[k] := sj; tKind[k] := City.KindOfCode(from);
		IF mutPlannedInTrip IN mutations THEN INC(outOf[tKind[k]]) END;
		IF mode = mBus THEN tStA[k] := Bus.sNode[Bus.lFirst[ln] + si]; tStB[k] := Bus.sNode[Bus.lFirst[ln] + sj] END;
		minute := (dep MOD hourTicks) DIV minTicks;
		tNext[k] := bucket[minute]; bucket[minute] := k; INC(inBuckets); INC(inFlight);
		RETURN TRUE
	END Hook;

	PROCEDURE FreeTrip (k: INTEGER);
	BEGIN
		tNext[k] := tFreeHead; tFreeHead := k
	END FreeTrip;

	PROCEDURE Finish (k: INTEGER);
	(* Поездка пешком или автобусом кончилась: житель в кольцо приехавших, запись свободна. *)
		VAR r: INTEGER;
	BEGIN
		ASSERT(fnCount < finCap, 107);
		r := (fnHead + fnCount) MOD finCap; fnWho[r] := tWho[k]; fnKind[r] := tKind[k]; INC(fnCount);
		FreeTrip(k)
	END Finish;

	PROCEDURE StartOnFoot (k: INTEGER);
	(* Срок поездки пешком или автобусом: пеший путь до цели или до остановки отправления. Пути нет — поездка машиной. *)
		VAR to: INTEGER; good: BOOLEAN;
	BEGIN
		IF tMode[k] = mWalk THEN to := tTo[k] ELSE to := tStA[k] END;
		good := Ped.Start(tWho[k], k, tFrom[k], to, T.tick + 1);
		IF good THEN
			INC(ordered); tStage[k] := 0;
			IF tMode[k] = mWalk THEN INC(byWalk) ELSE INC(byBus) END
		ELSE
			IF tMode[k] = mBus THEN INC(busFallback) END;
			tMode[k] := mCar; Enqueue(k)
		END
	END StartOnFoot;

	PROCEDURE WalkArrived (k, n: INTEGER);
	(* Пешеход метки k дошёл: до цели — конец; до остановки — встаёт в очередь на автобус; от остановки назначения — конец. *)
	BEGIN
		IF (tMode[k] = mBus) & (tStage[k] = 0) THEN
			T.WaitAt(tWho[k], k, tLine[k], tSi[k], tSj[k]); tStage[k] := 1
		ELSE Finish(k)
		END
	END WalkArrived;

	PROCEDURE RideDone (k, n: INTEGER);
	(* Вышел из автобуса на остановке назначения: пешком до места. Пути нет — считается приехавшим. *)
	BEGIN
		tStage[k] := 3;
		IF ~Ped.Start(tWho[k], k, tStB[k], tTo[k], n + 1) THEN Finish(k) END
	END RideDone;

	PROCEDURE Pulse (n: INTEGER);
	(* ObxTraffic.pulse, каждый такт: пешеходы идут, дошедшие и вышедшие из автобусов получают следующий этап. *)
		VAR who, tag, node: INTEGER;
	BEGIN
		Ped.Step(n);
		WHILE Ped.NextArrived(who, tag) DO WalkArrived(tag, n) END;
		WHILE T.NextRider(who, tag, node) DO RideDone(tag, n) END
	END Pulse;

	PROCEDURE Dispatch (minute: INTEGER);
	(* Поездки минуты — в очередь на машину. *)
		VAR k, nx: INTEGER;
	BEGIN
		k := bucket[minute]; bucket[minute] := -1;
		WHILE k >= 0 DO
			nx := tNext[k]; DEC(inBuckets);
			IF ~(mutPlannedInTrip IN mutations) THEN INC(outOf[tKind[k]]) END;	(* житель вышел из места: в пути *)
			IF tMode[k] = mCar THEN Enqueue(k) ELSE StartOnFoot(k) END;
			k := nx
		END
	END Dispatch;

	PROCEDURE Assign;
	(* Свободные машины — поездкам по очереди. *)
		VAR k, car, dep: INTEGER; good: BOOLEAN;
	BEGIN
		WHILE (qCount > 0) & (nFree > 0) DO
			k := queue[qHead]; qHead := (qHead + 1) MOD LEN(queue^); DEC(qCount);
			DEC(nFree); car := freeCars[nFree];
			dep := tDep[k];
			IF dep <= T.tick THEN
				IF dep < T.tick - minTicks THEN INC(waited) END;
				dep := T.tick + 1
			END;
			good := T.OrderFor(car, tWho[k], tFrom[k], tTo[k], dep); ASSERT(good, 100);
			INC(ordered); INC(byCar); carKind[car] := tKind[k]; INC(carTrips);
			tNext[k] := tFreeHead; tFreeHead := k
		END
	END Assign;

	PROCEDURE Drain;
	(* Прибытия: машина свободна, житель приходит в место назначения. *)
		VAR car, who, n: INTEGER;
	BEGIN
		n := 0;
		WHILE T.NextArrival(car, who) DO
			freeCars[nFree] := car; INC(nFree); DEC(outOf[carKind[car]]); DEC(carTrips);
			City.Arrived(who); INC(arrived); DEC(inFlight); INC(n)
		END;
		WHILE fnCount > 0 DO
			DEC(outOf[fnKind[fnHead]]); City.Arrived(fnWho[fnHead]); fnHead := (fnHead + 1) MOD finCap; DEC(fnCount); INC(arrived); DEC(inFlight); INC(n)
		END;
		IF n > 0 THEN n := City.Deliver() END
	END Drain;

	(* --- часы --------------------------------------------------------------------------------- *)

	PROCEDURE Hour* (t: INTEGER);
	(** Час города t: BeginHour, 60 минут движения, EndHour. Пред: t = ObxCity.now + 1; мир на границе часа (шаг ObxTraffic = t * 14400). *)
		VAR m, k: INTEGER;
	BEGIN
		ASSERT(ready, 20); ASSERT(T.tick = t * hourTicks, 21);
		City.BeginHour(t);
		m := 0;
		WHILE m < 60 DO
			Dispatch(m); Assign;
			IF (inFlight = 0) & (qCount = 0) & (inBuckets = 0) & T.FastForward((t + 1) * hourTicks) THEN
				IF m = 0 THEN INC(skipped) END;
				m := 60
			ELSE
				FOR k := 1 TO minTicks DO T.Step END;
				IF T.onRoad > peakRoad THEN peakRoad := T.onRoad END;
				Drain;
				INC(m)
			END
		END;
		City.EndHour(t); INC(hours)
	END Hour;

	(* --- мир ---------------------------------------------------------------------------------- *)

	PROCEDURE Stats (VAR c: T.Census);
	(* Для табло (ADR 0214): где жители сейчас. Место — по ObxCity.atKind (житель в поездке числится на прежнем месте до прихода) без
		вышедших из мест этого вида (outOf: с выхода в минуту выезда до прихода; поездки, заказанные в начале часа на позже, — ещё в
		месте). В пути: ждут машину — очередь; в машине — поездки, взятые машиной, без приехавших (= машины с жителем, ObxTraffic.Fleet);
		ждут автобус и в автобусе — ObxTraffic; пешком — остальные вышедшие (идут, вышли из автобуса, дошли или приехали и ждут границы минуты). Спят — дома с 23:00 до 07:00 по часам мира.
		Сумма частей — City.pop по построению. Выгружены на диск — пассивные акторы жителей (не место). *)
		VAR out, hr: INTEGER;
	BEGIN
		c.total := City.pop;
		c.home := City.atKind[City.kHome] - outOf[City.kHome]; c.work := City.atKind[City.kWork] - outOf[City.kWork];
		c.school := City.atKind[City.kSchool] - outOf[City.kSchool]; c.shop := City.atKind[City.kShop] - outOf[City.kShop];
		hr := (T.startTod + T.tick DIV 4) MOD 86400 DIV 3600;
		IF (hr >= 23) OR (hr < 7) THEN c.asleep := c.home; c.home := 0 ELSE c.asleep := 0 END;
		out := outOf[0] + outOf[1] + outOf[2] + outOf[3];
		c.waitCar := qCount; c.inCar := carTrips - T.Arrivals(); c.waitBus := T.waiting; c.onBus := T.onboard;
		c.walk := out - c.waitCar - c.inCar - c.waitBus - c.onBus;
		c.stored := City.pop - VG.CountActive(City.persons)
	END Stats;

	PROCEDURE Boundary*;
	(** Работа на границе минуты и часа перед шагом мира: на границе часа — итог прошлого часа и BeginHour, на границе минуты —
		прибытия, заказы и свободные машины. Пред: T.Idle(). **)
		VAR k, h, m: INTEGER;
	BEGIN
		ASSERT(ready, 20);
		k := T.tick;
		IF k MOD minTicks = 0 THEN
			h := k DIV hourTicks; m := (k MOD hourTicks) DIV minTicks;
			Drain;
			IF (m = 0) & (h < City.days * 24) THEN
				IF hourOpen THEN City.EndHour(City.now); INC(hours) END;
				City.BeginHour(h); hourOpen := TRUE
			END;
			Dispatch(m); Assign
		END
	END Boundary;

	PROCEDURE DrainSoft;
	(* Прибытия без разбора писем: из обработчика ActorV.Run звать нельзя, письма Done разберёт исполнитель. *)
		VAR car, who: INTEGER;
	BEGIN
		WHILE T.NextArrival(car, who) DO
			freeCars[nFree] := car; INC(nFree); DEC(outOf[carKind[car]]); DEC(carTrips);
			City.Arrived(who); INC(arrived); DEC(inFlight)
		END;
		WHILE fnCount > 0 DO
			DEC(outOf[fnKind[fnHead]]); City.Arrived(fnWho[fnHead]); fnHead := (fnHead + 1) MOD finCap; DEC(fnCount); INC(arrived); DEC(inFlight)
		END
	END DrainSoft;

	PROCEDURE HourPieces (): BOOLEAN;
	(* Граница часа на нитях кусками (ADR 0178): итог часа (City.EndHourMore — выгрузка простоявших по pieceCells ячеек), затем
		начало часа (City.BeginHourMore — напоминания и разбор писем по pieceN), пока не выйдет sliceMs. Мир между вызовами стоит
		(нити на паузе, шаг не заказан), писем жителям никто не шлёт, кадр только читает — поэтому итог не зависит от того, сколько
		кусков пришлось на вызов: тот же, что у Boundary целиком. Пост: TRUE — граница часа пройдена. *)
		VAR t0: LONGINT;
	BEGIN
		t0 := Services.Ticks();
		LOOP
			IF hPhase = 1 THEN
				IF City.EndHourMore(pieceCells) THEN INC(hours); City.BeginHourStart(hNew); hPhase := 2 END
			ELSIF City.BeginHourMore(pieceN) THEN hourOpen := TRUE; hPhase := 0; RETURN TRUE
			END;
			IF Services.Ticks() - t0 >= sliceMs THEN RETURN FALSE END
		END
	END HourPieces;

	PROCEDURE AdvancePar (): BOOLEAN;
	(* Advance при шаге на нитях (ADR 0148, 0178). Работа города на границе минуты и часа идёт письмами жителям (Arrived, BeginHour,
		EndHour), обработчики жителей зовут Hook и хранилища без замков, а порядок их писем даёт порядок поездок — поэтому она
		идёт последовательно: мир затих (Idle), нити на паузе (PauseThreads), Boundary с разбором писем ActorV.Run, нити снова
		(ResumeThreads). Граница часа (сотни тысяч напоминаний и писем жителей, до 1,5 с) идёт кусками по sliceMs на вызов
		(HourPieces): пока она не кончилась, нити на паузе, шаг не заказан (FALSE), кадр рисует стоящий мир; исполнитель-действие
		ActorV снят (Detach), иначе главный цикл разбирал бы письма между кусками порциями по времени и порядок писем зависел бы
		от часов. Без прибытий и без границы часа нити не останавливаются: Dispatch и Assign писем жителям не шлют, а машина
		на нитях принимает поездку сразу (T.OrderFor без письма). Хеш не зависит от числа нитей и от того, сколько кусков пришлось на вызов. *)
		VAR k, h, m: INTEGER; ok: BOOLEAN;
	BEGIN
		k := T.tick;
		IF hPhase # 0 THEN
			IF ~HourPieces() THEN RETURN FALSE END;
			Dispatch(0); Assign; openHour := City.now;
			ActorV.Attach; ok := T.ResumeThreads()
		ELSIF k MOD minTicks = 0 THEN
			h := k DIV hourTicks; m := (k MOD hourTicks) DIV minTicks;
			IF (m = 0) & (h < City.days * 24) & ~(mutWholeBoundary IN mutations) THEN
				T.PauseThreads; ActorV.Detach;	(* исполнитель-действие (ObxTraffic.Init: Attach) не разбирает письма между кусками *)
				Drain; hNew := h;
				IF hourOpen THEN City.EndHourStart(City.now); hPhase := 1 ELSE City.BeginHourStart(h); hPhase := 2 END;
				IF ~HourPieces() THEN RETURN FALSE END;
				Dispatch(0); Assign; openHour := City.now;
				ActorV.Attach; ok := T.ResumeThreads()
			ELSIF (m = 0) & (h < City.days * 24) OR (T.Arrivals() > 0) OR (fnCount > 0) THEN
				T.PauseThreads;
				Boundary; IF hourOpen THEN openHour := City.now END;
				ok := T.ResumeThreads()
			ELSE Dispatch(m); Assign
			END
		END;
		T.Launch;
		RETURN TRUE
	END AdvancePar;

	PROCEDURE Advance* (): BOOLEAN;
	(** Один шаг мира для окна (письмами, T.Launch; из обработчика кадра, без вложенного ActorV.Run). На нитях (T.StartThreads) —
		граница минуты последовательно на паузе нитей (ADR 0148), граница часа — кусками между кадрами (ADR 0178): пока она идёт,
		шаг не заказывается (FALSE), нити на паузе. Без нитей граница часа идёт письмами дирижёра
		города (City.FinishHour и StartHour): пока он работает, шаг не заказывается (FALSE), часы мира стоят. Граница минуты:
		прибытия, заказы, свободные машины. Пред: T.Idle(). Пост: TRUE — шаг заказан. **)
		VAR k, h, m: INTEGER;
	BEGIN
		ASSERT(ready, 20);
		IF T.Threads() > 0 THEN RETURN AdvancePar() END;
		IF City.Busy() THEN RETURN FALSE END;
		k := T.tick;
		IF k MOD minTicks = 0 THEN
			h := k DIV hourTicks; m := (k MOD hourTicks) DIV minTicks;
			IF (m = 0) & (h < City.days * 24) THEN
				IF hourOpen & (openHour # h) THEN City.FinishHour; hourOpen := FALSE; INC(hours); RETURN FALSE
				ELSIF ~hourOpen THEN City.StartHour(h); hourOpen := TRUE; openHour := h; RETURN FALSE
				END
			END;
			DrainSoft; Dispatch(m); Assign
		END;
		T.Launch;
		RETURN TRUE
	END Advance;

	PROCEDURE SetPopScale* (pct: INTEGER);
	(** Вместимость всех зданий (жильё, работа, школы, магазины) в процентах от файла карты: 200 — вдвое больше жителей
		(ObxCityMap.ScaleCap, ADR 0138). Звать до Open; 100 (по умолчанию) — мир и хеш прежние. **)
	BEGIN
		ASSERT((pct >= 1) & (pct <= 1000), 20);
		popScale := pct
	END SetPopScale;

	PROCEDURE Transit* (on: BOOLEAN);
	(** Пешеходы и автобусы (ADR 0078): включить до Open. Житель выбирает вид поездки (пешком, автобусом, машиной; Choose); автобусы идут по
		маршрутам OpenStreetMap (ObxTraffic.SetBuses), пешеходы — по улицам и тропам (ObxTrafficPed). Выключено (по умолчанию) — все поездки
		машиной, мир и хеш прежние. **)
	BEGIN
		wantTransit := on
	END Transit;

	PROCEDURE SetShares* (walk, bus, car, walkMaxM: INTEGER);
	(** Доли видов поездки: веса среди доступных вариантов (по умолчанию 600, 300, 500) и предел пешей поездки, м (1200). Пешком — только если цель
		ближе предела; автобусом — только если маршрут есть и выигрывает у машины по времени; машина доступна всегда. **)
	BEGIN
		wPm := MAX(0, walk); bPm := MAX(0, bus); cPm := MAX(1, car); walkMax := MAX(0, walkMaxM)
	END SetShares;

	PROCEDURE SetCarFixed* (sec: INTEGER);
	(** Сколько секунд машина добавляет к поездке («дойти до неё и припарковаться»; по умолчанию 420). Больше — автобус выигрывает у машины чаще. **)
	BEGIN
		carFixed := MAX(0, sec)
	END SetCarFixed;

	PROCEDURE SetBusSlack* (pct: INTEGER);
	(** Автобус доступен жителю, если время поездки автобусом (пешком до остановки и от неё, ожидание, езда) не больше времени машины x pct / 100
		(по умолчанию 200, ADR 0214); 100 — только если не медленнее машины. **)
	BEGIN
		busSlack := MAX(0, pct)
	END SetBusSlack;

	PROCEDURE Open* (sd, cases, cars, idleTicks, days, half: INTEGER; OUT res: INTEGER);
	(** Мир: карта города (ObxCityMap.defPath; half > 0 — квадрат 2 * half м вокруг центра тяжести жилых зданий, 0 — весь город), город ObxCity в режиме «карта»
		(cases заразных, ряды на days суток, житель без писем idleTicks часов выгружается), граф дорог ObxTraffic с пулом из cars
		машин и часами с полуночи, поездки жителей через Travel. Хранилище жителей — ObxCity.SetStore до первого Open.
		Пост: res = ok или код ObxCityMap / ActorVGrain / ObxTraffic. **)
		VAR i, cx, cy, pres: INTEGER; sx, sy, sw: LONGINT;
	BEGIN
		ready := FALSE; res := ok;
		CMap.Load(CMap.defPath, res); IF res # CMap.ok THEN RETURN END;
		offX := 0; offY := 0;
		IF half > 0 THEN
			sx := 0; sy := 0; sw := 0;
			FOR i := 0 TO CMap.nb - 1 DO
				IF CMap.bkind[i] = CMap.kRes THEN
					sx := sx + LONG(CMap.bx[i]) * CMap.bcap[i]; sy := sy + LONG(CMap.by[i]) * CMap.bcap[i]; sw := sw + CMap.bcap[i]
				END
			END;
			cx := SHORT(sx DIV sw); cy := SHORT(sy DIV sw);
			offX := MAX(0, cx - half); offY := MAX(0, cy - half);
			CMap.Crop(offX, offY, offX + 2 * half, offY + 2 * half)
		END;
		IF popScale # 100 THEN CMap.ScaleCap(popScale) END;
		CMap.Build(sd, CMap.defGrid, CMap.defCell, CMap.defWorkShare, CMap.defSchoolShare, CMap.defGravA, cases, -2, res);
		IF res # CMap.ok THEN RETURN END;
		City.InitMap(sd, idleTicks, days, City.defR0, City.defHome, City.defWork, City.defSchool, res);
		IF res # VG.ok THEN RETURN END;
		T.SetBuses(wantTransit);
		T.InitExternal(cars, sd, res);
		IF res # T.ok THEN RETURN END;
		T.SetStart(0);
		modesOn := FALSE; busOn := FALSE; T.pulse := NIL;
		IF wantTransit THEN
			Ped.Open(Ped.defPath, pres);
			IF fnWho = NIL THEN NEW(fnWho, finCap); NEW(fnKind, finCap) END;
			fnHead := 0; fnCount := 0; modesOn := TRUE; busOn := T.busesOn; T.pulse := Pulse
		END;
		BuildGrid;
		nPlaces := City.nplaces; NEW(nodeOf, nPlaces); FOR i := 0 TO nPlaces - 1 DO nodeOf[i] := -1 END;
		nCars := cars; NEW(freeCars, cars); NEW(carKind, cars); carTrips := 0; FOR i := 0 TO 3 DO outOf[i] := 0 END; FOR i := 0 TO cars - 1 DO freeCars[i] := i END; nFree := cars;
		tCap := 0; tFreeHead := -1; tWho := NIL; tKind := NIL; Grow;
		NEW(queue, 1024); qHead := 0; qCount := 0;
		FOR i := 0 TO 59 DO bucket[i] := -1 END;
		inBuckets := 0; ordered := 0; arrived := 0; byCar := 0; byWalk := 0; byBus := 0; busFallback := 0; waited := 0; inFlight := 0; peakRoad := 0; hours := 0; skipped := 0;
		City.travel := Hook; T.residents := Stats; T.driver := Advance; T.boundary := Boundary; hourOpen := FALSE; hPhase := 0;
		ready := TRUE
	END Open;

	PROCEDURE Close*;
	(** Жители снова приходят в место сразу (ObxCity.travel = NIL). **)
	BEGIN
		City.travel := NIL; T.residents := NIL; T.driver := NIL; T.boundary := NIL; T.pulse := NIL; modesOn := FALSE; ready := FALSE
	END Close;

	PROCEDURE RunTo* (last: INTEGER);
	(** Часы города до часа last включительно. **)
		VAR t: INTEGER;
	BEGIN
		FOR t := City.now + 1 TO last DO Hour(t) END
	END RunTo;

	PROCEDURE Prepare* (hour, lead: INTEGER);
	(** Окно с жителями стартует не с полуночи: города доведены блокирующе до часа hour - 2, час hour - 1 начат (BeginHour), мир стоит за lead
		шагов до hour:00 (нужно, чтобы машин на дорогах не было — час начала без поездок). Звать после Open и до первого кадра. **)
		VAR ok: BOOLEAN;
	BEGIN
		ASSERT(ready & (hour >= 1) & (lead >= 0) & (lead < hourTicks), 20);
		IF hour >= 2 THEN RunTo(hour - 2) END;
		City.BeginHour(hour - 1); hourOpen := TRUE; openHour := hour - 1;
		ok := T.FastForward(hour * hourTicks - lead); ASSERT(ok, 21)
	END Prepare;


	PROCEDURE Hash* (): LONGINT;
	(** Хеш мира: сверка жителей ObxCity (состояние, место, нога), состояние машин ObxTraffic, счётчики поездок. **)
		VAR total, atPl, badPl: INTEGER; by: ARRAY 4 OF INTEGER; h: LONGINT;
	BEGIN
		City.Audit(total, by, h, atPl, badPl);
		h := ((h MOD 4294967296) * 16777619 + T.Hash()) MOD 4294967296;
		IF modesOn THEN h := (h * 16777619 + Ped.Hash()) MOD 4294967296 END;
		h := (h * 16777619 + ordered) MOD 4294967296;
		RETURN (h * 16777619 + arrived) MOD 2147483648	(* < 2^31: SHORT без ловушки на i386 *)
	END Hash;

BEGIN
	wantTransit := FALSE; modesOn := FALSE; busOn := FALSE; wPm := 600; bPm := 300; cPm := 500; walkMax := 1200; carFixed := defCarFixed; busSlack := defBusSlack; popScale := 100; mutations := {}
END ObxTrafficCity.

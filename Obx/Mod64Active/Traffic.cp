MODULE ObxTraffic;
(** Машины-акторы на графе дорог (ADR 0071). Машина — актор ActorV: состояние (участок, полоса, место на
	участке, скорость, маршрут, поездка) — запись без указателей; письма — записи без указателей (Move, Trip, Birth,
	Phase, Tick, Snap). Светофор — актор с фазами; часы — актор, который каждый шаг (250 мс модельного времени)
	делает три хода: письмо Phase каждому светофору, снимок мира (кто впереди каждой машины), письмо Move каждой машине.

	Следование за лидером — IDM (Intelligent Driver Model): Treiber, Hennecke, Helbing, «Congested traffic states in
	empirical observations and microscopic simulations», Phys. Rev. E 62 (2000) 1805: a = a_max (1 - (v/v0)^4 - (s*/s)^2),
	s* = s0 + v T + v dv / (2 sqrt(a_max b)). Параметры из той же статьи (Table I): T = 1,6 с, a_max = 0,73 м/с2,
	b = 1,67 м/с2, s0 = 2 м; v0 — предел скорости участка, умноженный на личный коэффициент водителя 0,85..1,10;
	длина машины 4,5 м (принято). Счёт в целых (мм, мм/с, мм/с2, тысячные): результат один и тот же на i386 и amd64.

	Что считается. Машины на одной полосе видят лидера; на конце участка лидер — последняя машина следующего участка;
	красный сигнал — неподвижный лидер у стоп-линии (если останавливаться надо тормозом резче 6 м/с2, машина проезжает);
	вход на участок разрешён, если за хвостом полосы есть место на машину и зазор (иначе машина ждёт в конце участка).
	Смена полосы не моделируется; на нерегулируемом перекрёстке потоки разных участков друг друга не замечают
	(одна общая полоса приёма — единственное взаимодействие). Светофор: две группы подходов (запад-восток и север-юг по
	последнему отрезку), зелёная 20 с, затем 4 с красный всем (цикл 48 с, принято); фаза сдвинута на хеш перекрёстка.

	Поездки. Поездка — запись «откуда, куда, когда» (Trip): машина стоит в гараже у перекрёстка до срока, затем выезжает на
	ближайший участок перекрёстка и едет по маршруту (A* из ObxTrafficMap по текущим стоимостям участков). Сейчас
	поездки даёт искусственный генератор (NextTrip), позже их будет присылать житель письмом Trip. Участок хранит
	скользящее среднее времени проезда (стоимость cost в ObxTrafficMap, вес новой выборки 1/16, не меньше времени по пределу
	скорости), его и берёт маршрутизатор; маршрут считается при выезде и в конце усечённого маршрута (до 160 участков),
	на перекрёстке маршрут пересчитывается по свежим временам, если плану больше 60 с.

	Не публичный интерфейс ядра: модуль примера. *)

	IMPORT Math, ActorV, Map := ObxTrafficMap;

	CONST
		ok* = 0; noMap* = 1; noMemory* = 2;	(** результаты Init *)
		dtMs* = 250;	(** шаг модельного времени, мс *)
		startTod* = 27000;	(** время суток модели на шаге 0, секунды: 07:30 *)
		carLen = 4500; s0 = 2000; hdwy = 1600;	(* мм; мм; мс *)
		aMax = 730; bComf = 1670; maxDecel = 9000; redDecel = 6000;	(* мм/с2 *)
		sqrtAB2 = 2208;	(* 2 sqrt(a b) в мм/с2 *)
		maxRoute = 160; replanTicks = 240; lookAhead = 250000; stopLine = 1000;
		cycleMs = 48000; greenMs = 20000; graceMs = 3000;
		far = 1000000000;
		(** порчи (mutations) для проверки тестов *)
		mutNoBrake* = 0;	(** машина не тормозит: только свободная дорога *)
		mutNoAdmit* = 1;	(** вход на участок без проверки места *)
		mutNoLight* = 2;	(** красный сигнал не видят *)

	TYPE
		Ints = POINTER TO ARRAY OF INTEGER;
		Refs = POINTER TO ARRAY OF ActorV.Ref;

		Tick = RECORD (ActorV.Msg) n: INTEGER END;	(* часам: начать шаг n *)
		Snap = RECORD (ActorV.Msg) n: INTEGER END;	(* часам: светофоры обновлены, снимок и Move *)
		Move = RECORD (ActorV.Msg) n: INTEGER END;	(* машине: шаг n *)
		Phase = RECORD (ActorV.Msg) ms: INTEGER END;	(* светофору: модельное время *)
		Birth = RECORD (ActorV.Msg) idx, seed: INTEGER END;	(* машине и светофору: номер при создании *)
		Trip* = RECORD (ActorV.Msg) from*, to*, depart*: INTEGER END;	(** поездка: перекрёсток, перекрёсток, шаг отправления *)

		Car = RECORD (ActorV.State)
			idx, edge, lane, pos, spd, rlen, ri, rng, v0f, enter, tfrom, tto, depart, planned: INTEGER
		END;
		Light = RECORD (ActorV.State) node, off: INTEGER END;
		Clock = RECORD (ActorV.State) pad: INTEGER END;

	VAR
		mutations*: SET;
		kCar, kLight, kClock: ActorV.Kind; clock: ActorV.Ref;
		carRef: Refs; lightRef: Refs; lightNode: Ints;
		nc-, nl-, nLanes: INTEGER;	(** машин, светофоров, полос *)
		tick-: INTEGER;	(** выполнено шагов *)
		trips-, collisions-, onRoad-, crossings-, redRuns-: INTEGER;	(** поездок закончено; пар «машина въехала в лидера» за всё время; машин на дорогах сейчас *)
		cEdge-, cLane-, cPos-, cSpd-, cNext-: Ints;	(** машины: участок (-1 в гараже), полоса, мм от начала, мм/с, следующий участок *)
		lGap, lSpd, lFlag: Ints;
		laneBase, laneStart, laneFill, order, tail, tailSpd, egrp, lightOff: Ints;
		lightG-: Ints;	(** светофор: номер зелёной группы подходов (0 запад-восток, 1 север-юг), -1 — красный всем; по перекрёстку *)
		eN-, eV-: Ints;	(** участок: машин сейчас, сумма скоростей (мм/с) *)
		route: Ints;
		mapReady: BOOLEAN;
		gSeed: INTEGER;
		minGap-: INTEGER;	(** наименьший зазор между машинами за всё время, мм (отрицательный — наезд) *)

	(* --- числа ------------------------------------------------------------------------- *)

	PROCEDURE Next (VAR x: INTEGER): INTEGER;
	(* ПСЧ: линейный конгруэнтный, 31 бит; результат 0..32767 *)
		VAR t: LONGINT;
	BEGIN
		t := LONG(x) * 1103515245 + 12345; x := SHORT(t MOD 2147483648);
		RETURN x DIV 4096 MOD 32768
	END Next;

	PROCEDURE Rand (VAR x: INTEGER; n: INTEGER): INTEGER;
	(* 0 .. n-1, n <= 1 000 000 *)
	BEGIN
		RETURN SHORT((LONG(Next(x)) * 32768 + Next(x)) MOD n)
	END Rand;

	PROCEDURE Lmm (e: INTEGER): INTEGER;
	BEGIN
		RETURN Map.elen[e] * 100
	END Lmm;

	(* --- IDM --------------------------------------------------------------------------- *)

	PROCEDURE Accel (v, v0, gap, dv: INTEGER; lead: BOOLEAN): INTEGER;
	(* Ускорение, мм/с2. dv = v - скорость лидера. *)
		VAR x, x4, a, ss, r, r2: INTEGER;
	BEGIN
		x := SHORT(LONG(v) * 1000 DIV v0); IF x > 1600 THEN x := 1600 END;
		x4 := x * x DIV 1000; x4 := x4 * x4 DIV 1000;
		a := aMax * (1000 - x4) DIV 1000;
		IF a < -bComf THEN a := -bComf END;
		IF lead & ~(mutNoBrake IN mutations) THEN
			ss := s0 + SHORT(LONG(v) * hdwy DIV 1000) + SHORT(LONG(v) * dv DIV sqrtAB2);
			IF ss < s0 THEN ss := s0 END;
			IF gap < 100 THEN gap := 100 END;
			r := SHORT(LONG(ss) * 1000 DIV gap); IF r > 5000 THEN r := 5000 END;
			r2 := r * r DIV 1000;
			a := a - aMax * r2 DIV 1000
		END;
		IF a < -maxDecel THEN a := -maxDecel END;
		RETURN a
	END Accel;

	(* --- выбор полосы и вход ------------------------------------------------------------ *)

	PROCEDURE Admit (e, over: INTEGER; OUT lane: INTEGER): BOOLEAN;
	(* Полоса участка e с наибольшим свободным местом за хвостом; вход на over мм от начала, если машина с зазором помещается. *)
		VAR l, best, bt: INTEGER;
	BEGIN
		best := laneBase[e]; bt := tail[best];
		FOR l := laneBase[e] + 1 TO laneBase[e] + Map.elanes[e] - 1 DO IF tail[l] > bt THEN bt := tail[l]; best := l END END;
		lane := best;
		RETURN (mutNoAdmit IN mutations) OR (bt - over >= carLen + s0)
	END Admit;

	PROCEDURE NextTrip (idx, from: INTEGER; VAR rng: INTEGER; OUT to, delay: INTEGER);
	(* Искусственный генератор поездок: цель — случайный перекрёсток в 1..8 км (до 20 проб), задержка 5..30 с. *)
		VAR k, dx, dy, d: INTEGER;
	BEGIN
		to := from; k := 0;
		WHILE (k < 20) & (to = from) DO
			to := Rand(rng, Map.nn);
			dx := Map.nx[to] - Map.nx[from]; dy := Map.ny[to] - Map.ny[from];
			d := SHORT(ENTIER((dx * 1.0) * dx + (dy * 1.0) * dy) DIV 1000000);	(* км2 *)
			IF (d < 1) OR (d > 64) THEN to := from END;
			INC(k)
		END;
		IF to = from THEN to := (from + 1 + Rand(rng, Map.nn - 1)) MOD Map.nn END;
		delay := (5000 + Rand(rng, 25000)) DIV dtMs
	END NextTrip;

	(* --- машина ------------------------------------------------------------------------ *)

	PROCEDURE Park (VAR s: Car; node: INTEGER; n: INTEGER);
	(* Приехала: в гараж у перекрёстка node, следующая поездка от генератора. *)
		VAR delay: INTEGER;
	BEGIN
		s.edge := -1; s.spd := 0; s.rlen := 0; s.ri := 0; s.tfrom := node;
		NextTrip(s.idx, node, s.rng, s.tto, delay);
		s.depart := n + delay;
		cEdge[s.idx] := -1; cNext[s.idx] := -1; cSpd[s.idx] := 0
	END Park;

	PROCEDURE Tod (tick: INTEGER): INTEGER;
	(* Время суток модели в секундах: старт в startTod (07:30), шаг dtMs. *)
	BEGIN
		RETURN (startTod + tick * dtMs DIV 1000) MOD 86400
	END Tod;

	PROCEDURE Plan (VAR s: Car; from, now: INTEGER): BOOLEAN;
	(* Маршрут from -> s.tto в таблице машины по текущим стоимостям участков. FALSE — пути нет (прежний маршрут цел). *)
		VAR path: ARRAY maxRoute OF INTEGER; i, k: INTEGER;
	BEGIN
		Map.SetTime(Tod(now));
		k := Map.Route(from, s.tto, path, maxRoute);
		IF k = 0 THEN RETURN FALSE END;
		FOR i := 0 TO k - 1 DO route[s.idx * maxRoute + i] := path[i] END;
		s.rlen := k; s.ri := 0; s.planned := now;
		RETURN TRUE
	END Plan;

	PROCEDURE SetNext (VAR s: Car);
	BEGIN
		IF s.ri + 1 < s.rlen THEN cNext[s.idx] := route[s.idx * maxRoute + s.ri + 1] ELSE cNext[s.idx] := -1 END
	END SetNext;

	PROCEDURE Publish (VAR s: Car);
	BEGIN
		cEdge[s.idx] := s.edge; cLane[s.idx] := s.lane; cPos[s.idx] := s.pos; cSpd[s.idx] := s.spd
	END Publish;

	PROCEDURE Depart (VAR s: Car; n: INTEGER);
	(* Срок поездки наступил: маршрут и въезд на первый участок, если есть место. *)
		VAR e, lane: INTEGER;
	BEGIN
		IF s.rlen = 0 THEN
			IF ~Plan(s, s.tfrom, n) THEN Park(s, s.tfrom, n); RETURN END
		END;
		e := route[s.idx * maxRoute];
		IF Admit(e, 0, lane) THEN
			s.edge := e; s.lane := lane; s.pos := 0; s.spd := 0; s.ri := 0; s.enter := n; tail[lane] := 0;
			SetNext(s); Publish(s); INC(onRoad)
		END
	END Depart;

	PROCEDURE Leave (VAR s: Car; n: INTEGER);
	(* Участок пройден до конца: выборка времени проезда в стоимость участка (скользящее среднее). *)
		VAR sample, free, old: INTEGER;
	BEGIN
		sample := (n - s.enter) * (dtMs DIV 10);	(* сотые секунды *)
		free := Map.elen[s.edge] * 36 DIV Map.espeed[s.edge] + 1;
		IF sample < free THEN sample := free END;
		old := Map.cost[s.edge];
		Map.SetCost(s.edge, (old * 15 + sample) DIV 16);
		Map.Observe(s.edge, Map.WindowOf(Tod(n)), sample)
	END Leave;

	PROCEDURE RedAge (node, group, n: INTEGER): INTEGER;
	(* Сколько мс назад для подходов group загорелся красный (0 — зелёный). Жёлтого в модели нет: проезд в первые graceMs
		после красного не считается нарушением. *)
		VAR t, a: INTEGER;
	BEGIN
		IF lightG[node] = group THEN RETURN 0 END;
		t := (n * dtMs + lightOff[node]) MOD cycleMs;
		IF group = 0 THEN a := t - greenMs ELSE a := (t - (cycleMs DIV 2 + greenMs) + cycleMs) MOD cycleMs END;
		IF a < 0 THEN a := a + cycleMs END;
		RETURN a
	END RedAge;

	PROCEDURE Drive (VAR s: Car; n: INTEGER);
	(* Шаг машины на дороге: IDM по снимку, перемещение, переход на следующий участок. *)
		VAR a, v0, v2, over, ne, lane, node, p0, lim: INTEGER; lead: BOOLEAN;
	BEGIN
		v0 := SHORT(LONG(Map.espeed[s.edge]) * 277 * s.v0f DIV 1000);
		lead := lGap[s.idx] < far;
		a := Accel(s.spd, v0, lGap[s.idx], s.spd - lSpd[s.idx], lead);
		IF lead & (lFlag[s.idx] = 1) & (a < -redDecel) THEN a := Accel(s.spd, v0, 0, 0, FALSE) END;	(* не успевает: проезжает *)
		v2 := s.spd + a * dtMs DIV 1000;
		IF v2 < 0 THEN v2 := 0 END;
		p0 := s.pos;
		s.pos := s.pos + SHORT(LONG(s.spd + v2) * dtMs DIV 2000);
		s.spd := v2;
		IF lead & (lFlag[s.idx] = 0) & ~(mutNoBrake IN mutations) THEN	(* твёрдый предел: не въехать в лидера снимка, даже если IDM не успел затормозить *)
			lim := p0 + lGap[s.idx]; IF lim < p0 THEN lim := p0 END;
			IF s.pos > lim THEN s.pos := lim; IF s.spd > lSpd[s.idx] THEN s.spd := lSpd[s.idx] END END
		END;
		IF s.pos >= Lmm(s.edge) THEN
			over := s.pos - Lmm(s.edge); node := Map.eto[s.edge];
			IF s.ri + 1 >= s.rlen THEN	(* маршрут кончился *)
				IF node = s.tto THEN Leave(s, n); INC(trips); DEC(onRoad); Park(s, node, n); RETURN END;
				IF ~Plan(s, node, n) THEN Leave(s, n); DEC(onRoad); Park(s, node, n); RETURN END;
				s.ri := -1	(* новый маршрут: первый участок — ri + 1 = 0 *)
			ELSIF n - s.planned >= replanTicks THEN	(* пересчёт на перекрёстке по свежим временам проезда *)
				IF Plan(s, node, n) THEN s.ri := -1 END
			END;
			ne := route[s.idx * maxRoute + s.ri + 1];
			IF (Map.sig[node] = 1) & (RedAge(node, egrp[s.edge], n) >= graceMs) & ~(mutNoLight IN mutations) THEN
				SetNext(s); s.pos := Lmm(s.edge) - 1; s.spd := 0	(* красный дольше жёлтого: у стоп-линии, даже если не успела остановиться раньше *)
			ELSIF Admit(ne, over, lane) THEN
				Leave(s, n);
				IF Map.sig[node] = 1 THEN
					INC(crossings); IF RedAge(node, egrp[s.edge], n) >= graceMs THEN INC(redRuns) END
				END;
				INC(s.ri); s.edge := ne; s.lane := lane; s.pos := over; s.enter := n;
				IF over < tail[lane] THEN tail[lane] := over END;
				SetNext(s)
			ELSE
				SetNext(s);
				s.pos := Lmm(s.edge) - 1; s.spd := 0
			END
		END;
		Publish(s)
	END Drive;

	PROCEDURE (VAR s: Car) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: Move DO
			IF s.edge >= 0 THEN Drive(s, m.n)
			ELSIF m.n >= s.depart THEN Depart(s, m.n)
			END
		| m: Birth DO
			s.idx := m.idx; s.rng := m.seed; s.edge := -1; s.v0f := 850 + Rand(s.rng, 251);
			s.tfrom := Rand(s.rng, Map.nn); s.rlen := 0;
			NextTrip(s.idx, s.tfrom, s.rng, s.tto, s.depart);
			s.depart := Rand(s.rng, 240) + s.depart DIV 8;
			cEdge[s.idx] := -1; cNext[s.idx] := -1
		| m: Trip DO	(* поездка извне: перекрёсток отправления, цель и срок *)
			IF s.edge < 0 THEN s.tfrom := m.from; s.tto := m.to; s.depart := m.depart; s.rlen := 0 END
		ELSE
		END
	END Receive;

	(* --- светофор ------------------------------------------------------------------------ *)

	PROCEDURE (VAR s: Light) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR t: INTEGER;
	BEGIN
		WITH m: Phase DO
			t := (m.ms + s.off) MOD cycleMs;
			IF t < greenMs THEN lightG[s.node] := 0
			ELSIF (t >= cycleMs DIV 2) & (t < cycleMs DIV 2 + greenMs) THEN lightG[s.node] := 1
			ELSE lightG[s.node] := -1
			END
		| m: Birth DO
			s.node := m.idx; s.off := m.seed; lightG[s.node] := -1; lightOff[s.node] := m.seed
		ELSE
		END
	END Receive;

	(* --- часы: снимок мира и Move -------------------------------------------------------- *)

	PROCEDURE Snapshot;
	(* Кто впереди каждой машины: сортировка по полосам, лидер на соседнем участке, красный сигнал; счёт наездов. *)
		VAR i, l, e, k, a, b, c, d, nx, t, rem, lg, ls, lf, tm, ts, lane: INTEGER;
	BEGIN
		FOR l := 0 TO nLanes DO laneStart[l] := 0 END;
		FOR e := 0 TO Map.ne - 1 DO eN[e] := 0; eV[e] := 0 END;
		FOR l := 0 TO nLanes - 1 DO tail[l] := far; tailSpd[l] := 0 END;
		onRoad := 0;
		FOR i := 0 TO nc - 1 DO
			IF cEdge[i] >= 0 THEN
				l := cLane[i];
				INC(laneStart[l + 1]); INC(eN[cEdge[i]]); INC(eV[cEdge[i]], cSpd[i]); INC(onRoad);
				IF cPos[i] < tail[l] THEN tail[l] := cPos[i]; tailSpd[l] := cSpd[i] END
			END
		END;
		FOR l := 1 TO nLanes DO INC(laneStart[l], laneStart[l - 1]) END;
		FOR l := 0 TO nLanes - 1 DO laneFill[l] := laneStart[l] END;
		FOR i := 0 TO nc - 1 DO
			IF cEdge[i] >= 0 THEN l := cLane[i]; order[laneFill[l]] := i; INC(laneFill[l]) END
		END;
		FOR l := 0 TO nLanes - 1 DO	(* внутри полосы — по месту, по возрастанию (вставками) *)
			a := laneStart[l]; b := laneStart[l + 1];
			FOR k := a + 1 TO b - 1 DO
				c := order[k]; d := k - 1;
				WHILE (d >= a) & (cPos[order[d]] > cPos[c]) DO order[d + 1] := order[d]; DEC(d) END;
				order[d + 1] := c
			END
		END;
		FOR i := 0 TO nc - 1 DO lGap[i] := far; lSpd[i] := 0; lFlag[i] := 0 END;
		FOR l := 0 TO nLanes - 1 DO
			FOR k := laneStart[l] TO laneStart[l + 1] - 1 DO
				i := order[k]; e := cEdge[i]; lg := far; ls := 0; lf := 0;
				IF k + 1 < laneStart[l + 1] THEN
					c := order[k + 1]; lg := cPos[c] - cPos[i] - carLen; ls := cSpd[c];
					IF lg < minGap THEN minGap := lg END;
					IF lg < 0 THEN INC(collisions) END
				ELSIF cNext[i] >= 0 THEN	(* лидер — хвост следующего участка *)
					nx := cNext[i]; tm := far; ts := 0;
					FOR lane := laneBase[nx] TO laneBase[nx] + Map.elanes[nx] - 1 DO
						IF tail[lane] < tm THEN tm := tail[lane]; ts := tailSpd[lane] END
					END;
					IF tm < far THEN
						rem := Lmm(e) - cPos[i] + tm - carLen;
						IF rem < lookAhead THEN lg := rem; ls := ts END
					END
				END;
				t := Map.eto[e];
				IF (Map.sig[t] = 1) & (lightG[t] # egrp[e]) & ~(mutNoLight IN mutations) THEN
					rem := Lmm(e) - cPos[i] - stopLine;
					IF (rem > 0) & (rem < lookAhead) & (rem < lg) THEN lg := rem; ls := 0; lf := 1 END
				END;
				lGap[i] := lg; lSpd[i] := ls; lFlag[i] := lf
			END
		END
	END Snapshot;

	PROCEDURE (VAR s: Clock) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR i: INTEGER; ph: Phase; sn: Snap; mv: Move; ok: BOOLEAN;
	BEGIN
		WITH m: Tick DO
			ph.ms := m.n * dtMs;
			FOR i := 0 TO nl - 1 DO ok := ActorV.Tell(lightRef[i], ph); ASSERT(ok, 100) END;
			sn.n := m.n; ok := ActorV.Tell(self, sn); ASSERT(ok, 101)
		| m: Snap DO
			Snapshot;
			mv.n := m.n;
			FOR i := 0 TO nc - 1 DO ok := ActorV.Tell(carRef[i], mv); ASSERT(ok, 102) END;
			tick := m.n
		ELSE
		END
	END Receive;

	(* --- мир -------------------------------------------------------------------------- *)

	PROCEDURE Init* (cars, seed: INTEGER; OUT res: INTEGER);
	(** Мир: граф (Obx/Rsrc/Traffic/kaluga.tmap), cars машин в гаражах у случайных перекрёстков, светофоры, часы.
		Пост: res = ok; шагов сделано 0. *)
		VAR e, i, l, n, k, sd, dx, dy, px, py: INTEGER; ok: BOOLEAN; car: Car; lt: Light; clk: Clock;
			b: Birth; tk: Tick; sn: Snap; mv: Move; ph: Phase; trip: Trip; none: ActorV.Ref;
	BEGIN
		res := 0;
		IF ~mapReady THEN
			Map.Load(Map.defPath, res);
			IF res # Map.ok THEN res := noMap; RETURN END;
			mapReady := TRUE;
			ActorV.RegisterKind(car, kCar, res); ASSERT(res = ActorV.ok, 100);
			ActorV.RegisterKind(lt, kLight, res); ASSERT(res = ActorV.ok, 101);
			ActorV.RegisterKind(clk, kClock, res); ASSERT(res = ActorV.ok, 102);
			ActorV.RegisterMsg(b, res); ASSERT(res = ActorV.ok, 103);
			ActorV.RegisterMsg(tk, res); ASSERT(res = ActorV.ok, 104);
			ActorV.RegisterMsg(sn, res); ASSERT(res = ActorV.ok, 105);
			ActorV.RegisterMsg(mv, res); ASSERT(res = ActorV.ok, 106);
			ActorV.RegisterMsg(ph, res); ASSERT(res = ActorV.ok, 107);
			ActorV.RegisterMsg(trip, res); ASSERT(res = ActorV.ok, 108)
		END;
		res := 0; Map.ResetProfile; Map.useProfile := FALSE;
		FOR i := 0 TO Map.ne - 1 DO Map.SetCost(i, Map.elen[i] * 36 DIV Map.espeed[i] + 1) END;
		NEW(laneBase, Map.ne); NEW(egrp, Map.ne); NEW(eN, Map.ne); NEW(eV, Map.ne);
		nLanes := 0;
		FOR e := 0 TO Map.ne - 1 DO
			laneBase[e] := nLanes; INC(nLanes, Map.elanes[e]);
			IF Map.ebn[e] > 0 THEN px := Map.bx[Map.ebf[e] + Map.ebn[e] - 1]; py := Map.by[Map.ebf[e] + Map.ebn[e] - 1]
			ELSE px := Map.nx[Map.efrom[e]]; py := Map.ny[Map.efrom[e]]
			END;
			dx := Map.nx[Map.eto[e]] - px; dy := Map.ny[Map.eto[e]] - py;
			IF dx < 0 THEN dx := -dx END; IF dy < 0 THEN dy := -dy END;
			IF dx >= dy THEN egrp[e] := 0 ELSE egrp[e] := 1 END
		END;
		NEW(laneStart, nLanes + 1); NEW(laneFill, nLanes + 1); NEW(tail, nLanes); NEW(tailSpd, nLanes);
		nc := cars; gSeed := seed; tick := 0; trips := 0; collisions := 0; crossings := 0; redRuns := 0; onRoad := 0; minGap := far;
		NEW(cEdge, nc); NEW(cLane, nc); NEW(cPos, nc); NEW(cSpd, nc); NEW(cNext, nc);
		NEW(lGap, nc); NEW(lSpd, nc); NEW(lFlag, nc); NEW(order, nc); NEW(route, nc * maxRoute);
		NEW(carRef, nc);
		nl := 0;
		FOR i := 0 TO Map.nn - 1 DO IF Map.sig[i] = 1 THEN INC(nl) END END;
		NEW(lightRef, nl); NEW(lightNode, nl); NEW(lightG, Map.nn); NEW(lightOff, Map.nn);
		FOR i := 0 TO Map.nn - 1 DO lightG[i] := -1 END;
		ActorV.Clear(none);
		FOR i := 0 TO nc - 1 DO
			b.idx := i; b.seed := (seed * 7919 + i * 104729 + 12345) MOD 2147483647;
			ok := ActorV.SpawnWith(kCar, none, b, NIL, carRef[i]); ASSERT(ok, 110)
		END;
		k := 0;
		FOR i := 0 TO Map.nn - 1 DO
			IF Map.sig[i] = 1 THEN
				sd := (seed + i * 2654435) MOD 2147483647;
				b.idx := i; b.seed := Rand(sd, cycleMs DIV 100) * 100;
				ok := ActorV.SpawnWith(kLight, none, b, NIL, lightRef[k]); ASSERT(ok, 111);
				lightNode[k] := i; INC(k)
			END
		END;
		ok := ActorV.Spawn(kClock, none, clock); ASSERT(ok, 112);
		ActorV.Attach;
		n := ActorV.Run(-1)
	END Init;

	PROCEDURE Launch*;
	(** Заказать один шаг мира (асинхронно; считают акторы в исполнителе ActorV). *)
		VAR t: Tick; ok: BOOLEAN;
	BEGIN
		t.n := tick + 1; ok := ActorV.Tell(clock, t); ASSERT(ok, 100)
	END Launch;

	PROCEDURE Order* (car: INTEGER; IN t: Trip): BOOLEAN;
	(** Поездка машине car письмом Trip (так её будет присылать житель): откуда, куда, к какому шагу.
		Принимается, пока машина в гараже. FALSE — машины нет. *)
	BEGIN
		RETURN (car >= 0) & (car < nc) & ActorV.Tell(carRef[car], t)
	END Order;

	PROCEDURE Idle* (): BOOLEAN;
	(** Мир затих: ни одного письма в пути. *)
	BEGIN
		RETURN ActorV.Ready() = 0
	END Idle;

	PROCEDURE Step*;
	(** Один шаг блокирующе (тесты и замеры; не из обработчика ActorV). *)
		VAR n: INTEGER;
	BEGIN
		Launch; n := ActorV.Run(-1)
	END Step;

	PROCEDURE Hash* (): LONGINT;
	(** Хеш состояния всех машин (участок, место, скорость). *)
		VAR h: LONGINT; i: INTEGER;
	BEGIN
		h := 2166136261;
		FOR i := 0 TO nc - 1 DO
			h := (h * 16777619 + cEdge[i] + 1) MOD 4294967296;
			h := (h * 16777619 + cPos[i]) MOD 4294967296;
			h := (h * 16777619 + cSpd[i]) MOD 4294967296
		END;
		RETURN h
	END Hash;

	PROCEDURE MeanSpeed* (): INTEGER;
	(** Средняя скорость машин на дорогах, мм/с (0, если никого). *)
		VAR i, k: INTEGER; s: LONGINT;
	BEGIN
		s := 0; k := 0;
		FOR i := 0 TO nc - 1 DO IF cEdge[i] >= 0 THEN s := s + cSpd[i]; INC(k) END END;
		IF k = 0 THEN RETURN 0 END;
		RETURN SHORT(s DIV k)
	END MeanSpeed;

	PROCEDURE CarPos* (i: INTEGER; OUT x, y, dx, dy: REAL);
	(** Место машины i на плоскости, м, и единичное направление; сдвиг вправо по полосе. Машина в гараже — перекрёсток отправления. *)
		VAR e, k, nb, f: INTEGER; len, acc, seg, t, ax, ay, bx, by, ex, ey, ln: REAL; px, py: ARRAY 258 OF REAL; l, tgt: REAL;
	BEGIN
		e := cEdge[i];
		IF e < 0 THEN x := -1; y := -1; dx := 1; dy := 0; RETURN END;
		nb := Map.ebn[e]; f := Map.ebf[e];
		px[0] := Map.nx[Map.efrom[e]]; py[0] := Map.ny[Map.efrom[e]];
		FOR k := 0 TO nb - 1 DO px[k + 1] := Map.bx[f + k]; py[k + 1] := Map.by[f + k] END;
		px[nb + 1] := Map.nx[Map.eto[e]]; py[nb + 1] := Map.ny[Map.eto[e]];
		len := 0;
		FOR k := 0 TO nb DO ex := px[k + 1] - px[k]; ey := py[k + 1] - py[k]; len := len + Math.Sqrt(ex * ex + ey * ey) END;
		tgt := cPos[i] / (Lmm(e) * 1.0) * len;
		acc := 0; k := 0; ex := 1; ey := 0; ax := px[0]; ay := py[0];
		WHILE k <= nb DO
			ex := px[k + 1] - px[k]; ey := py[k + 1] - py[k]; seg := Math.Sqrt(ex * ex + ey * ey);
			IF (acc + seg >= tgt) OR (k = nb) THEN
				IF seg > 0 THEN t := (tgt - acc) / seg ELSE t := 0 END;
				IF t > 1 THEN t := 1 END;
				ax := px[k] + ex * t; ay := py[k] + ey * t;
				IF seg > 0 THEN ex := ex / seg; ey := ey / seg ELSE ex := 1; ey := 0 END;
				k := nb + 2
			ELSE acc := acc + seg; INC(k)
			END
		END;
		dx := ex; dy := ey;
		l := 1.75 + 3.0 * (cLane[i] - laneBase[e]);
		x := ax + dy * l; y := ay - dx * l
	END CarPos;

BEGIN
	mutations := {}
END ObxTraffic.

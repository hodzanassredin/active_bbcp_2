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
	Голова полосы, которую хвост следующего участка держит на месте дольше 2 минут, проезжает на первый свободный участок маршрута
	(ForcePass, ADR 0215): иначе цикл ожидания (кольцо, квартал) стоит вечно, а за ним и весь город.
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

	IMPORT Math, ActorV, Map := ObxTrafficMap, Bus := ObxTrafficBus;

	CONST
		ok* = 0; noMap* = 1; noMemory* = 2;	(** результаты Init *)
		dtMs* = 250;	(** шаг модельного времени, мс *)
		defTod = 27000;	(* время суток на шаге 0 по умолчанию, секунды: 07:30 *)
		arrCap = 262144;	(* кольцо прибытий поездок извне *)
		carLen = 4500; s0 = 2000; hdwy = 1600;	(* мм; мм; мс *)
		aMax = 730; bComf = 1670; maxDecel = 9000; redDecel = 6000;	(* мм/с2 *)
		sqrtAB2 = 2208;	(* 2 sqrt(a b) в мм/с2 *)
		maxRoute = 160; replanTicks = 240; replanMeso = 960; lookAhead = 250000; stopLine = 1000;
		cycleMs = 48000; greenMs = 20000; graceMs = 3000;
		far = 1000000000;
		busCap* = 80;	(** вместимость автобуса, человек (принято: городской 12 м, 80 мест с учётом стоящих) **)
		busLen = 12000;	(* длина автобуса, мм *)
		opStart = 21600; opEnd = 82800;	(* автобусы ходят с 06:00 до 23:00 (принято) *)
		layoverTicks = 480; dwellBase = 80; dwellPax = 6; dwellMax = 240;	(* конечная 2 мин; остановка 20 с + 1,5 с на выходящего, не больше 1 мин *)
		mesoCell = 7500; satTicks = 8; retargetEvery = 8; forceTicks = 480; retryTicks = 4; jCap = 262144;	(* мезо: мм хранилища на машину; такты между машинами на полосе (2 с); период пересмотра зоны; ожидание до насильственного въезда (2 мин); журнал интервалов *)
		(** порчи (mutations) для проверки тестов *)
		mutNoBrake* = 0;	(** машина не тормозит: только свободная дорога *)
		mutNoAdmit* = 1;	(** вход на участок без проверки места *)
		mutNoLight* = 2;	(** красный сигнал не видят *)
		mutNoResume* = 3;	(** ResumeThreads не запускает нити (как отказ ActorV.StartWorkers): мир последовательный (ADR 0160) *)
		mutAllocStep* = 4;	(** шаг машины на нити выделяет из кучи (NEW): тест «шаг на нитях без выделений» должен краснеть *)
		mutNoForce* = 5;	(** точная модель без проезда застрявшей: цикл ожидания на перекрёстках стоит вечно (ADR 0215) *)

	TYPE
		Ints = POINTER TO ARRAY OF INTEGER;
		Census* = RECORD	(** где жители сейчас (табло, ADR 0214): total = asleep + home + work + school + shop + walk + waitBus + onBus + waitCar + inCar **)
			total*: INTEGER;	(** жителей **)
			asleep*, home*, work*, school*, shop*: INTEGER;	(** в месте: дома спят (ночь 23:00..07:00), дома не спят, на работе, в школе, в магазине **)
			walk*, waitBus*, onBus*, waitCar*, inCar*: INTEGER;	(** в пути (вышли из места, не пришли): пешком (к цели, к остановке, от остановки), ждут автобус на
				остановке, в автобусе, ждут свободную машину, в машине (едет или выезжает) **)
			stored*: INTEGER	(** выгружены на диск (виртуальные акторы без писем; к месту отношения не имеет) **)
		END;
		Residents* = PROCEDURE (VAR c: Census);	(** счётчики жителей для табло **)
		Refs = POINTER TO ARRAY OF ActorV.Ref;
		Longs = POINTER TO ARRAY OF LONGINT;

		Tick = RECORD (ActorV.Msg) n: INTEGER END;	(* часам: начать шаг n *)
		Snap = RECORD (ActorV.Msg) n: INTEGER END;	(* часам: светофоры обновлены, снимок и Move *)
		Move = RECORD (ActorV.Msg) n: INTEGER END;	(* машине: шаг n *)
		Phase = RECORD (ActorV.Msg) ms: INTEGER END;	(* светофору: модельное время *)
		Sync = RECORD (ActorV.Msg) a: INTEGER END;	(* машине: зона сменила ей модель, перечитать место из общих таблиц *)
		Birth = RECORD (ActorV.Msg) idx, seed: INTEGER END;	(* машине и светофору: номер при создании *)
		Trip* = RECORD (ActorV.Msg) from*, to*, depart*, who*: INTEGER END;	(** поездка: перекрёсток, перекрёсток, шаг отправления *)

		Car = RECORD (ActorV.State)
			idx, edge, lane, pos, spd, rlen, ri, rng, v0f, enter, tfrom, tto, depart, planned, owner, still: INTEGER	(* still: такт, с которого стоит (-1 — едет) *)
		END;
		Light = RECORD (ActorV.State) node, off: INTEGER END;
		Clock = RECORD (ActorV.State) pad: INTEGER END;
		Settler = RECORD (ActorV.Visitor) n, what: INTEGER END;	(* переход машины после параллельной половины шага (SettleStep) *)
		Orderer = RECORD (ActorV.Visitor) t: Trip END;	(* поездка машине без письма: на нитях, мир затих (OrderFor) *)

	VAR
		mutations*: SET;
		kCar, kLight, kClock: ActorV.Kind; clock: ActorV.Ref;
		nPriv-, nb-: INTEGER;	(** личных машин (номера 0 .. nPriv-1); автобусов (номера nPriv .. nc-1); nc = nPriv + nb **)
		busesOn-: BOOLEAN;	(** автобусы включены (SetBuses до Init) и файл маршрутов найден **)
		wantBuses: BOOLEAN;
		bLine-, bStop, bPhase, bBoard, bRank, bLoad-, bHead, bAt-, lineNext: Ints;	(** автобус: маршрут (-1 у машины), следующее место остановки, 0 в рейсе / 1 обратный проезд / 2 не начинал, посадка при выезде, номер в парке маршрута, пассажиров, список пассажиров, перекрёсток стоянки; по маршруту — ближайший выезд (такт) **)
		wHead, wTail: Ints;	(* очередь ожидающих по месту остановки *)
		pxWho, pxTag, pxTo, pxNext: Ints; pxCap, pxFree: INTEGER;	(* пассажиры: житель, метка поездки, место высадки, следующий *)
		rdWho, rdTag, rdNode: Ints; rdHead, rdCount: INTEGER;	(* высадившиеся: кольцо *)
		busStops-: INTEGER;	(** остановок автобусов (прибытий на место остановки) **)
		lDep-: Ints;	(** по маршруту: выездов с первой остановки **)
		waiting-, onboard-, boardings-, alightings-, leftBehind-: INTEGER;	(** ждут на остановках; едут; посадок; высадок; случаев «не влезли» (очередь осталась) **)
		pulse*: PROCEDURE (n: INTEGER);	(** NIL — ничего; иначе зовётся на каждом шаге до движения машин (пешеходы, высадившиеся пассажиры) **)
		carRef: Refs; lightRef: Refs; lightNode: Ints;
		nc-, nl-, nLanes: INTEGER;	(** машин, светофоров, полос *)
		tick-: INTEGER;	(** выполнено шагов *)
		trips-, collisions-, onRoad-, crossings-, redRuns-, forced-: INTEGER;	(** поездок закончено; пар «машина въехала в лидера» за всё время; машин на дорогах сейчас; ...; проездов застрявших (ForcePass) *)
		cEdge-, cLane-, cPos-, cSpd-, cNext-: Ints;
		cOwn: Ints;	(* машина: житель поездки (-1 — без жителя: свободна или поездка генератора); пишет сама машина *)	(** машины: участок (-1 в гараже), полоса, мм от начала, мм/с, следующий участок *)
		lGap, lSpd, lFlag: Ints;
		laneBase, laneStart, laneFill, order, tail, tailSpd, tailLen, egrp, lightOff: Ints;
		lightG-: Ints;	(** светофор: номер зелёной группы подходов (0 запад-восток, 1 север-юг), -1 — красный всем; по перекрёстку *)
		eN-, eV-: Ints;	(** участок: машин сейчас, сумма скоростей (мм/с) *)
		route: Ints;
		mapReady, busTried, busFound: BOOLEAN;
		gSeed: INTEGER;
		cMode-: Ints;	(** машины: 0 — точная модель (IDM), 1 — мезо (очередь на участке) **)
		cPend: Ints;	(* шаг на нитях: 1 — машине нужен переход DriveB, 2 — весь прежний ход (мезо, выезд) в последовательной половине *)
		cPlan: Ints;	(* шаг на нитях с параллельным планом: итог плана машины в DriveA — 0 не нужен, 1 новый маршрут, 2 пути нет (конец маршрута), 3 доехала *)
		plansWanted: BOOLEAN;	(* SetParPlans: планы на нитях при StartThreads (по умолчанию TRUE) *)
		parPlans: BOOLEAN;	(* план маршрутов — в параллельной половине шага, по стоимостям на начало шага (SetParPlans) *)
		rctx: POINTER TO ARRAY OF Map.RouteCtx;	(* рабочие массивы A* по нитям *)
		settlePend: BOOLEAN;	(* заказан шаг на нитях, SettleStep ещё не звали *)
		paused: BOOLEAN;	(* нити на паузе (PauseThreads … ResumeThreads) *)
		parSteps: BOOLEAN;	(* шаг на нитях: машины считают только свою половину, остальное — SettleStep по возрастанию номера *)
		nThreads: INTEGER;	(* число рабочих нитей StartThreads: с ним ResumeThreads снова их запускает *)
		cWake-, cP0, cIn, cOut: Ints;	(* пробуждение (такт), мезо: место входа мм, такт входа, такт выхода *)
		eMeso-, mesoN-, mesoCap, lastOut, nextExit, eFlip: Ints;	(** участок: 1 — мезо; машин в очереди; вместимость; запланированный выход; наименьший такт следующего выхода *)
		boundary*: PROCEDURE;	(** то же, что driver, без Launch: границы минут и часов жителей перед синхронным T.Step **)
		driver*: PROCEDURE (): BOOLEAN;	(** NIL — окно само заказывает шаг (Launch); иначе зовёт driver: TRUE — шаг заказан, FALSE — мир занят границей часа (жители), шаг позже **)
		residents*: Residents;	(** NIL — жителей нет (машины ездят по генератору); задаёт ObxTrafficCity **)
		startTod-: INTEGER;	(** время суток модели на шаге 0, секунды (по умолчанию 07:30; SetStart) **)
		external-: BOOLEAN;	(** поездки только извне (Trip с who >= 0): генератора нет **)
		arrCar, arrWho: Ints; arrHead, arrCount: INTEGER;
		mesoOn-, mesoAny: BOOLEAN; fx, fy, zoneR: INTEGER;
		jCar, jEdge, jIn, jOut: Ints; jN-: INTEGER;	(** журнал интервалов «машина, участок, вошла, вышла» (кольцо jCap записей) **)
		flips-, converted-, woken-, plans-: INTEGER;	(** смен модели участков; смен модели машин **)
		sKey: Longs; sIdx: Ints;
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

	PROCEDURE LenOf (c: INTEGER): INTEGER;
	BEGIN
		IF c >= nPriv THEN RETURN busLen ELSE RETURN carLen END
	END LenOf;

	PROCEDURE Admit (e, over: INTEGER; OUT lane: INTEGER): BOOLEAN;
	(* Полоса участка e с наибольшим свободным местом за хвостом; вход на over мм от начала, если машина с зазором помещается. *)
		VAR l, best, bt: INTEGER;
	BEGIN
		best := laneBase[e]; bt := tail[best];
		FOR l := laneBase[e] + 1 TO laneBase[e] + Map.elanes[e] - 1 DO IF tail[l] > bt THEN bt := tail[l]; best := l END END;
		lane := best;
		RETURN (mutNoAdmit IN mutations) OR (bt - over >= tailLen[best] + s0)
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

	PROCEDURE Tod (tick: INTEGER): INTEGER;
	(* Время суток модели в секундах: старт в startTod (07:30), шаг dtMs. *)
	BEGIN
		RETURN (startTod + tick * dtMs DIV 1000) MOD 86400
	END Tod;

	(* --- автобусы: остановки, посадка, высадка (ADR 0078) ------------------------------------ *)

	PROCEDURE GrowPx;
		VAR n, i: INTEGER; a, b, c, d: Ints;
	BEGIN
		n := pxCap * 2; IF n < 1024 THEN n := 1024 END;
		NEW(a, n); NEW(b, n); NEW(c, n); NEW(d, n);
		FOR i := 0 TO pxCap - 1 DO a[i] := pxWho[i]; b[i] := pxTag[i]; c[i] := pxTo[i]; d[i] := pxNext[i] END;
		FOR i := pxCap TO n - 2 DO d[i] := i + 1 END;
		d[n - 1] := pxFree; pxFree := pxCap;
		pxWho := a; pxTag := b; pxTo := c; pxNext := d; pxCap := n
	END GrowPx;

	PROCEDURE NewPx (): INTEGER;
		VAR k: INTEGER;
	BEGIN
		IF pxFree < 0 THEN GrowPx END;
		k := pxFree; pxFree := pxNext[k];
		RETURN k
	END NewPx;

	PROCEDURE WaitAt* (who, tag, line, si, sj: INTEGER);
	(** Житель who (метка поездки tag) ждёт автобус маршрута line на месте остановки si, чтобы доехать до места sj (si < sj). Очередь на месте FIFO. **)
		VAR slot, k: INTEGER;
	BEGIN
		ASSERT(busesOn & (line >= 0) & (line < Bus.nl) & (si >= 0) & (si < sj) & (sj < Bus.lCount[line]), 20);
		slot := Bus.lFirst[line] + si; k := NewPx();
		pxWho[k] := who; pxTag[k] := tag; pxTo[k] := sj; pxNext[k] := -1;
		IF wTail[slot] < 0 THEN wHead[slot] := k ELSE pxNext[wTail[slot]] := k END;
		wTail[slot] := k; INC(waiting)
	END WaitAt;

	PROCEDURE NextRider* (OUT who, tag, node: INTEGER): BOOLEAN;
	(** Следующий высадившийся из автобуса (по порядку высадки): житель, метка поездки, перекрёсток остановки. FALSE — никого. **)
	BEGIN
		IF rdCount = 0 THEN RETURN FALSE END;
		who := rdWho[rdHead]; tag := rdTag[rdHead]; node := rdNode[rdHead];
		rdHead := (rdHead + 1) MOD arrCap; DEC(rdCount);
		RETURN TRUE
	END NextRider;

	PROCEDURE Alight (i, si, node: INTEGER): INTEGER;
	(* На месте остановки si выходят все, кому здесь выходить; число вышедших. *)
		VAR k, nx, prev, cnt, r: INTEGER;
	BEGIN
		k := bHead[i]; prev := -1; cnt := 0;
		WHILE k >= 0 DO
			nx := pxNext[k];
			IF pxTo[k] <= si THEN
				IF prev < 0 THEN bHead[i] := nx ELSE pxNext[prev] := nx END;
				ASSERT(rdCount < arrCap, 105);
				r := (rdHead + rdCount) MOD arrCap; rdWho[r] := pxWho[k]; rdTag[r] := pxTag[k]; rdNode[r] := node; INC(rdCount);
				pxNext[k] := pxFree; pxFree := k;
				DEC(bLoad[i]); DEC(onboard); INC(alightings); INC(cnt)
			ELSE prev := k
			END;
			k := nx
		END;
		RETURN cnt
	END Alight;

	PROCEDURE Board (i, line, si: INTEGER);
	(* Посадка с места остановки si: по очереди, пока есть места. *)
		VAR slot, k: INTEGER;
	BEGIN
		slot := Bus.lFirst[line] + si;
		WHILE (wHead[slot] >= 0) & (bLoad[i] < busCap) DO
			k := wHead[slot]; wHead[slot] := pxNext[k];
			IF wHead[slot] < 0 THEN wTail[slot] := -1 END;
			pxNext[k] := bHead[i]; bHead[i] := k;
			INC(bLoad[i]); INC(onboard); DEC(waiting); INC(boardings)
		END;
		IF wHead[slot] >= 0 THEN INC(leftBehind) END
	END Board;

	PROCEDURE OpAdjust (dep: INTEGER): INTEGER;
	(* Выезд не раньше начала дня движения: вне 06:00..23:00 — на ближайшие 06:00. *)
		VAR t, w: INTEGER;
	BEGIN
		t := Tod(dep);
		IF (t >= opStart) & (t < opEnd) THEN RETURN dep END;
		w := (opStart - t + 86400) MOD 86400;
		RETURN dep + (w * 1000 + dtMs - 1) DIV dtMs
	END OpAdjust;

	PROCEDURE BusCycle (VAR s: Car; n: INTEGER; first: BOOLEAN);
	(* Автобус на первой остановке маршрута: выезд по расписанию. Первый выезд: n + место в парке x интервал (в первый час дня); следующие — не раньше
		чем через layoverTicks и не раньше lineNext (интервал после предыдущего выезда маршрута). Посадка — при выезде. *)
		VAR i, ln, f, dep, iv: INTEGER;
	BEGIN
		i := s.idx; ln := bLine[i]; f := Bus.lFirst[ln]; iv := Bus.lInterval[ln] * 60000 DIV dtMs;
		IF first THEN dep := OpAdjust(n + 1) + bRank[i] * iv
		ELSE
			dep := n + layoverTicks; IF dep < lineNext[ln] THEN dep := lineNext[ln] END;
			dep := OpAdjust(dep)
		END;
		IF dep + iv > lineNext[ln] THEN lineNext[ln] := dep + iv END;
		bPhase[i] := 0; bStop[i] := 1; bBoard[i] := 1; bAt[i] := Bus.sNode[f];
		s.tfrom := Bus.sNode[f]; s.tto := Bus.sNode[f + 1]; s.rlen := 0; s.depart := dep; cWake[i] := dep
	END BusCycle;

	PROCEDURE BusArrive (VAR s: Car; node, n: INTEGER);
	(* Автобус дошёл до места остановки (или до первой остановки после обратного проезда). Остановка: выходят, потом пауза; посадка — при выезде. *)
		VAR i, ln, f, k, al, dwell: INTEGER;
	BEGIN
		i := s.idx; ln := bLine[i]; f := Bus.lFirst[ln];
		s.edge := -1; s.spd := 0; s.rlen := 0; s.ri := 0; s.tfrom := node;
		cEdge[i] := -1; cNext[i] := -1; cSpd[i] := 0; cMode[i] := 0; bAt[i] := node;
		IF bPhase[i] = 1 THEN BusCycle(s, n, FALSE); RETURN END;
		k := bStop[i];
		al := Alight(i, k, node); INC(busStops);
		dwell := dwellBase + al * dwellPax; IF dwell > dwellMax THEN dwell := dwellMax END;
		IF k >= Bus.lCount[ln] - 1 THEN bPhase[i] := 1; bBoard[i] := 0; s.tto := Bus.sNode[f]
		ELSE bBoard[i] := 1; s.tto := Bus.sNode[f + k + 1]; bStop[i] := k + 1
		END;
		s.depart := n + dwell; cWake[i] := s.depart
	END BusArrive;

	PROCEDURE Park (VAR s: Car; node: INTEGER; n: INTEGER);
	(* Приехала: в гараж у перекрёстка node, следующая поездка от генератора. *)
		VAR delay: INTEGER;
	BEGIN
		s.edge := -1; s.spd := 0; s.rlen := 0; s.ri := 0; s.tfrom := node;
		IF external THEN s.depart := far
		ELSE NextTrip(s.idx, node, s.rng, s.tto, delay); s.depart := n + delay
		END;
		cEdge[s.idx] := -1; cNext[s.idx] := -1; cSpd[s.idx] := 0; cMode[s.idx] := 0; cWake[s.idx] := s.depart
	END Park;

	PROCEDURE Arrive (VAR s: Car; node, n: INTEGER);
	(* Поездка кончилась в перекрёстке node. Извне заказанная — в кольцо прибытий, машина свободна и ждёт; своя — следующая от генератора. *)
		VAR k, delay: INTEGER;
	BEGIN
		IF s.idx >= nPriv THEN BusArrive(s, node, n); RETURN END;
		Park(s, node, n);
		IF s.owner >= 0 THEN
			ASSERT(arrCount < arrCap, 104);
			k := (arrHead + arrCount) MOD arrCap; arrCar[k] := s.idx; arrWho[k] := s.owner; INC(arrCount);
			s.owner := -1; cOwn[s.idx] := -1
		END;
		IF external THEN s.depart := far; cWake[s.idx] := far END
	END Arrive;

	PROCEDURE Plan (VAR s: Car; from, now: INTEGER): BOOLEAN;
	(* Маршрут from -> s.tto в таблице машины по текущим стоимостям участков. FALSE — пути нет (прежний маршрут цел). *)
		VAR path: ARRAY maxRoute OF INTEGER; i, k: INTEGER;
	BEGIN
		Map.SetTime(Tod(now)); INC(plans);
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

	(* --- мезо: очередь на участке (ADR 0075) ------------------------------------------------- *)

	PROCEDURE Hdw (e: INTEGER): INTEGER;
	(* Такты между машинами на выходе участка: пропускная способность полосы 0,5 маш/с на полосу. *)
		VAR h: INTEGER;
	BEGIN
		h := satTicks DIV Map.elanes[e]; IF h < 1 THEN h := 1 END;
		RETURN h
	END Hdw;

	PROCEDURE MesoSpeed (e, v0f: INTEGER): INTEGER;
	(* Скорость на участке, мм/с: предел участка с личным коэффициентом, до 20 % предела при полной очереди (линейно по заполнению). *)
		VAR v, occ: INTEGER;
	BEGIN
		v := SHORT(LONG(Map.espeed[e]) * 277 * v0f DIV 1000);
		occ := SHORT(LONG(mesoN[e]) * 1000 DIV mesoCap[e]); IF occ > 1000 THEN occ := 1000 END;
		v := SHORT(LONG(v) * (1000 - 8 * occ DIV 10) DIV 1000);
		IF v < 1000 THEN v := 1000 END;
		RETURN v
	END MesoSpeed;

	PROCEDURE Schedule (e, v, rem, n: INTEGER): INTEGER;
	(* Такт выхода с участка e для машины, которой осталось rem мм при скорости v: не раньше, чем через Hdw после выхода передней. *)
		VAR tt, t: INTEGER;
	BEGIN
		tt := SHORT((LONG(rem) * 1000 + LONG(v) * dtMs - 1) DIV (LONG(v) * dtMs));
		IF tt < 1 THEN tt := 1 END;
		t := n + tt;
		IF t < lastOut[e] + Hdw(e) THEN t := lastOut[e] + Hdw(e) END;
		lastOut[e] := t;
		RETURN t
	END Schedule;

	PROCEDURE MesoPosOn (i, e, n: INTEGER): INTEGER;
	(* Место мезо-машины i на участке e в такт n, мм: линейно от места входа к концу участка за время «вошла - выйдет».
		Участок — параметром: вид (CarPos) читает cEdge один раз, пока нити пишут мир (Gl3dTraffic на нитях). *)
		VAR d, k, l: INTEGER;
	BEGIN
		l := Lmm(e); d := cOut[i] - cIn[i]; k := n - cIn[i];
		IF k < 0 THEN k := 0 END;
		IF (d <= 0) OR (k >= d) THEN RETURN l END;
		RETURN cP0[i] + SHORT(LONG(l - cP0[i]) * k DIV d)
	END MesoPosOn;

	PROCEDURE MesoPos (i, n: INTEGER): INTEGER;
	(* Место мезо-машины i в такт n, мм: линейно от места входа к концу участка за время «вошла - выйдет». *)
		VAR d, k, l: INTEGER;
	BEGIN
		l := Lmm(cEdge[i]); d := cOut[i] - cIn[i]; k := n - cIn[i];
		IF k < 0 THEN k := 0 END;
		IF (d <= 0) OR (k >= d) THEN RETURN l END;
		RETURN cP0[i] + SHORT(LONG(l - cP0[i]) * k DIV d)
	END MesoPos;

	PROCEDURE EnterMeso (VAR s: Car; e, p0, n: INTEGER);
	(* Машина вошла на участок e в мезо-модели: такт выхода по очереди и скорости, пробуждение на него. s.edge уже равен e. *)
		VAR i, rem, t: INTEGER;
	BEGIN
		i := s.idx; rem := Lmm(e) - p0;
		t := Schedule(e, MesoSpeed(e, s.v0f), rem, n);
		cMode[i] := 1; cIn[i] := n; cOut[i] := t; cP0[i] := p0; cWake[i] := t; INC(mesoN[e]);
		s.lane := laneBase[e] + i MOD Map.elanes[e]; s.pos := p0;
		s.spd := SHORT(LONG(rem) * 1000 DIV (LONG(t - n) * dtMs));
		Publish(s); cNext[i] := -1
	END EnterMeso;

	PROCEDURE AdmitAny (e, over: INTEGER; OUT lane: INTEGER): BOOLEAN;
	(* Вход на участок любой модели: мезо — пока очередь не заполнила хранилище, точная — место за хвостом. *)
	BEGIN
		IF eMeso[e] = 1 THEN lane := laneBase[e]; RETURN mesoN[e] < mesoCap[e] END;
		RETURN Admit(e, over, lane)
	END AdmitAny;

	PROCEDURE GreenIn (node, group, n: INTEGER): INTEGER;
	(* Через сколько тактов для подходов group на перекрёстке node зелёный (0 — зелёный в такт n); те же фазы, что у актора светофора. *)
		VAR t, rel, gs: INTEGER;
	BEGIN
		t := (n * dtMs + lightOff[node]) MOD cycleMs;
		IF group = 0 THEN gs := 0 ELSE gs := cycleMs DIV 2 END;
		rel := (t - gs + cycleMs) MOD cycleMs;
		IF rel < greenMs THEN RETURN 0 END;
		RETURN (cycleMs - rel + dtMs - 1) DIV dtMs
	END GreenIn;

	PROCEDURE Depart (VAR s: Car; n: INTEGER);
	(* Срок поездки наступил: маршрут и въезд на первый участок, если есть место. *)
		VAR e, lane: INTEGER;
	BEGIN
		IF s.idx >= nPriv THEN
			IF bPhase[s.idx] = 2 THEN BusCycle(s, n, TRUE); RETURN END;
			IF bBoard[s.idx] = 1 THEN
				Board(s.idx, bLine[s.idx], bStop[s.idx] - 1); bBoard[s.idx] := 0;
				IF bStop[s.idx] = 1 THEN INC(lDep[bLine[s.idx]]) END
			END
		END;
		IF s.rlen = 0 THEN
			IF parPlans & (cPlan[s.idx] = 5) THEN Arrive(s, s.tfrom, n); RETURN	(* пути нет: посчитано в параллельной половине *)
			ELSIF ~Plan(s, s.tfrom, n) THEN Arrive(s, s.tfrom, n); RETURN
			END
		END;
		e := route[s.idx * maxRoute];
		IF eMeso[e] = 1 THEN
			IF mesoN[e] < mesoCap[e] THEN s.edge := e; s.ri := 0; s.enter := n; INC(onRoad); EnterMeso(s, e, 0, n)
			ELSE cWake[s.idx] := n + retryTicks
			END
		ELSIF Admit(e, 0, lane) THEN
			s.edge := e; s.lane := lane; s.pos := 0; s.spd := 0; s.ri := 0; s.enter := n; tail[lane] := 0; tailLen[lane] := LenOf(s.idx);
			SetNext(s); Publish(s); INC(onRoad); cWake[s.idx] := 0
		ELSE cWake[s.idx] := n + 1
		END
	END Depart;

	PROCEDURE Journal (car, e, tIn, tOut: INTEGER);
	BEGIN
		jCar[jN MOD jCap] := car; jEdge[jN MOD jCap] := e; jIn[jN MOD jCap] := tIn; jOut[jN MOD jCap] := tOut; INC(jN)
	END Journal;

	PROCEDURE JournalAt* (k: INTEGER; OUT car, edge, tIn, tOut: INTEGER);
	(** Запись журнала k (от 0; живы последние jCap). Машина car была на участке edge с такта tIn по tOut. **)
	BEGIN
		car := jCar[k MOD jCap]; edge := jEdge[k MOD jCap]; tIn := jIn[k MOD jCap]; tOut := jOut[k MOD jCap]
	END JournalAt;

	PROCEDURE Leave (VAR s: Car; n: INTEGER);
	(* Участок пройден до конца: выборка времени проезда в стоимость участка (скользящее среднее). *)
		VAR sample, free, old: INTEGER;
	BEGIN
		sample := (n - s.enter) * (dtMs DIV 10);	(* сотые секунды *)
		free := Map.elen[s.edge] * 36 DIV Map.espeed[s.edge] + 1;
		IF sample < free THEN sample := free END;
		old := Map.cost[s.edge];
		Map.SetCost(s.edge, (old * 15 + sample) DIV 16);
		Map.Observe(s.edge, Map.WindowOf(Tod(n)), sample);
		Journal(s.idx, s.edge, s.enter, n)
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

	PROCEDURE PlanA (VAR s: Car; n: INTEGER);
	(* Параллельная половина: машина дошла до конца участка — маршрут считается здесь (рабочие массивы нити, стоимости на начало
	   шага: переходы идут позже, в SettleStep). Итог — в cPlan, DriveB его читает. *)
		VAR node, k, i, w: INTEGER; path: ARRAY maxRoute OF INTEGER; ended: BOOLEAN;
	BEGIN
		cPlan[s.idx] := 0;
		node := Map.eto[s.edge];
		ended := s.ri + 1 >= s.rlen;
		IF ended THEN
			IF node = s.tto THEN cPlan[s.idx] := 3; RETURN END
		ELSIF n - s.planned < replanTicks THEN RETURN
		END;
		w := ActorV.WorkerIndex(); IF w < 0 THEN w := 0 END;
		k := Map.RouteIn(rctx[w], node, s.tto, path, maxRoute);
		IF k = 0 THEN
			IF ended THEN cPlan[s.idx] := 2 END;
			RETURN
		END;
		FOR i := 0 TO k - 1 DO route[s.idx * maxRoute + i] := path[i] END;
		s.rlen := k; s.ri := 0; s.planned := n; cPlan[s.idx] := 1
	END PlanA;

	PROCEDURE PlanD (VAR s: Car; n: INTEGER);
	(* Параллельная половина: первый маршрут машины, которой пора выезжать (Depart) — рабочие массивы нити. cPlan: 4 — маршрут
	   есть (s.rlen > 0), 5 — пути нет. *)
		VAR k, i, w: INTEGER; path: ARRAY maxRoute OF INTEGER;
	BEGIN
		w := ActorV.WorkerIndex(); IF w < 0 THEN w := 0 END;
		k := Map.RouteIn(rctx[w], s.tfrom, s.tto, path, maxRoute);
		IF k = 0 THEN cPlan[s.idx] := 5; RETURN END;
		FOR i := 0 TO k - 1 DO route[s.idx * maxRoute + i] := path[i] END;
		s.rlen := k; s.ri := 0; s.planned := n; cPlan[s.idx] := 4
	END PlanD;

	PROCEDURE Stuck (VAR s: Car; n: INTEGER): BOOLEAN;
	(* Голова полосы стоит не меньше forceTicks, и держит её хвост следующего участка (не красный): места нет и не освобождается —
		так стоит и цикл ожидания (кольцо, квартал), из которого без проезда не выйти никому. *)
	BEGIN
		RETURN (lFlag[s.idx] = 2) & (s.still >= 0) & (n - s.still >= forceTicks) & ~(mutNoForce IN mutations)
	END Stuck;

	PROCEDURE ForcePass (VAR s: Car; n: INTEGER);
	(* Застрявшая машина (Stuck) проезжает (ADR 0215, как насильственный вход мезо и teleport в SUMO): переносится на первый участок
		маршрута за занятым, где есть место на въезде; такого нет — поездка кончается у цели. Её место на участке освобождается, и
		цикл ожидания распускается. *)
		VAR k, e, lane: INTEGER;
	BEGIN
		INC(forced); Leave(s, n); s.still := -1;
		k := s.ri + 2;
		WHILE (k < s.rlen) & ~AdmitAny(route[s.idx * maxRoute + k], 0, lane) DO INC(k) END;
		IF k < s.rlen THEN
			e := route[s.idx * maxRoute + k];
			s.ri := k; s.edge := e; s.lane := lane; s.pos := 0; s.spd := 0; s.enter := n;
			IF eMeso[e] = 1 THEN EnterMeso(s, e, 0, n)
			ELSE tail[lane] := 0; tailLen[lane] := LenOf(s.idx); SetNext(s)
			END
		ELSE
			IF s.idx < nPriv THEN INC(trips) END; DEC(onRoad); Arrive(s, s.tto, n)
		END
	END ForcePass;

	PROCEDURE DriveA (VAR s: Car; n: INTEGER): BOOLEAN;
	(* Первая половина шага машины на дороге: IDM по снимку и перемещение. Читает снимок (lGap, lSpd, lFlag) и таблицы
	   участков, пишет только в машину s: машины разных номеров можно считать на разных нитях. TRUE — машина дошла до
	   конца участка или застряла (Stuck), нужен переход (DriveB). *)
		VAR a, v0, v2, p0, lim: INTEGER; lead: BOOLEAN;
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
		IF lead & (lFlag[s.idx] # 1) & ~(mutNoBrake IN mutations) THEN	(* твёрдый предел: не въехать в лидера снимка, даже если IDM не успел затормозить *)
			lim := p0 + lGap[s.idx]; IF lim < p0 THEN lim := p0 END;
			IF s.pos > lim THEN s.pos := lim; IF s.spd > lSpd[s.idx] THEN s.spd := lSpd[s.idx] END END
		END;
		IF s.spd > 0 THEN s.still := -1 ELSIF s.still < 0 THEN s.still := n END;
		RETURN (s.pos >= Lmm(s.edge)) OR Stuck(s, n)
	END DriveA;

	PROCEDURE DriveB (VAR s: Car; n: INTEGER);
	(* Вторая половина: переход на следующий участок (общие таблицы мира: места на участках, стоимости, журнал, счётчики).
		Зовётся только когда DriveA дал TRUE, строго по возрастанию номера машины. *)
		VAR over, ne, lane, node: INTEGER;
	BEGIN
		IF (s.pos < Lmm(s.edge)) & Stuck(s, n) THEN ForcePass(s, n)
		ELSIF s.pos >= Lmm(s.edge) THEN
			over := s.pos - Lmm(s.edge); node := Map.eto[s.edge];
			IF parPlans THEN	(* маршрут уже посчитан в параллельной половине (PlanA) *)
				CASE cPlan[s.idx] OF
				| 3: Leave(s, n); IF s.idx < nPriv THEN INC(trips) END; DEC(onRoad); Arrive(s, node, n); RETURN
				| 2: Leave(s, n); DEC(onRoad); Arrive(s, node, n); RETURN
				| 1: s.ri := -1
				ELSE
				END
			ELSIF s.ri + 1 >= s.rlen THEN	(* маршрут кончился *)
				IF node = s.tto THEN Leave(s, n); IF s.idx < nPriv THEN INC(trips) END; DEC(onRoad); Arrive(s, node, n); RETURN END;
				IF ~Plan(s, node, n) THEN Leave(s, n); DEC(onRoad); Arrive(s, node, n); RETURN END;
				s.ri := -1	(* новый маршрут: первый участок — ri + 1 = 0 *)
			ELSIF n - s.planned >= replanTicks THEN	(* пересчёт на перекрёстке по свежим временам проезда *)
				IF Plan(s, node, n) THEN s.ri := -1 END
			END;
			ne := route[s.idx * maxRoute + s.ri + 1];
			IF (Map.sig[node] = 1) & (RedAge(node, egrp[s.edge], n) >= graceMs) & ~(mutNoLight IN mutations) THEN
				SetNext(s); s.pos := Lmm(s.edge) - 1; s.spd := 0	(* красный дольше жёлтого: у стоп-линии, даже если не успела остановиться раньше *)
			ELSIF AdmitAny(ne, over, lane) THEN
				Leave(s, n);
				IF Map.sig[node] = 1 THEN
					INC(crossings); IF RedAge(node, egrp[s.edge], n) >= graceMs THEN INC(redRuns) END
				END;
				INC(s.ri); s.edge := ne; s.lane := lane; s.pos := over; s.enter := n;
				IF eMeso[ne] = 1 THEN EnterMeso(s, ne, over, n)
				ELSE
					IF over < tail[lane] THEN tail[lane] := over; tailLen[lane] := LenOf(s.idx) END;
					SetNext(s)
				END
			ELSE
				SetNext(s);
				s.pos := Lmm(s.edge) - 1; s.spd := 0
			END
		END;
		Publish(s)
	END DriveB;

	PROCEDURE Drive (VAR s: Car; n: INTEGER);
	(* Шаг машины на дороге: IDM по снимку, перемещение, переход на следующий участок. *)
	BEGIN
		IF DriveA(s, n) THEN DriveB(s, n) ELSE Publish(s) END
	END Drive;

	PROCEDURE MesoStep (VAR s: Car; n: INTEGER);
	(* Мезо-машина дошла до конца участка (такт выхода): светофор по фазе, поток (Hdw), хранилище следующего участка; затем выход. *)
		VAR i, e, ne, node, lane, w: INTEGER;
	BEGIN
		i := s.idx; e := s.edge;
		IF n < cOut[i] THEN cWake[i] := cOut[i]; RETURN END;
		node := Map.eto[e];
		IF s.ri + 1 >= s.rlen THEN
			IF node = s.tto THEN Leave(s, n); DEC(mesoN[e]); cMode[i] := 0; IF s.idx < nPriv THEN INC(trips) END; DEC(onRoad); Arrive(s, node, n); RETURN END;
			IF ~Plan(s, node, n) THEN Leave(s, n); DEC(mesoN[e]); cMode[i] := 0; DEC(onRoad); Arrive(s, node, n); RETURN END;
			s.ri := -1
		ELSIF n - s.planned >= replanMeso THEN
			IF Plan(s, node, n) THEN s.ri := -1 END
		END;
		ne := route[i * maxRoute + s.ri + 1];
		IF Map.sig[node] = 1 THEN
			w := GreenIn(node, egrp[e], n);
			IF w > 0 THEN cWake[i] := n + w; RETURN END
		END;
		IF n < nextExit[e] THEN cWake[i] := nextExit[e]; RETURN END;
		IF eMeso[ne] = 1 THEN
			IF (mesoN[ne] >= mesoCap[ne]) & (n - cOut[i] < forceTicks) THEN cWake[i] := n + retryTicks; RETURN END
		ELSIF ~Admit(ne, 0, lane) THEN cWake[i] := n + retryTicks; RETURN
		END;
		Leave(s, n); DEC(mesoN[e]); cMode[i] := 0; nextExit[e] := n + Hdw(e);
		IF Map.sig[node] = 1 THEN INC(crossings) END;
		INC(s.ri); s.edge := ne; s.enter := n;
		IF eMeso[ne] = 1 THEN EnterMeso(s, ne, 0, n)
		ELSE
			s.lane := lane; s.pos := 0; s.spd := MesoSpeed(ne, s.v0f); IF s.spd > 8000 THEN s.spd := 8000 END;
			IF tail[lane] > 0 THEN tail[lane] := 0; tailLen[lane] := LenOf(i) END;
			cWake[i] := 0; SetNext(s); Publish(s)
		END
	END MesoStep;

	PROCEDURE TakeTrip (VAR s: Car; IN m: Trip);
	BEGIN
		IF s.edge < 0 THEN s.tfrom := m.from; s.tto := m.to; s.depart := m.depart; s.rlen := 0; s.owner := m.who; cOwn[s.idx] := m.who; cWake[s.idx] := m.depart END
	END TakeTrip;

	PROCEDURE AllocJunk;	(* порча mutAllocStep: одно выделение; отдельная процедура — у Receive нет указателя на стеке *)
		VAR junk: Ints;
	BEGIN
		NEW(junk, 1)
	END AllocJunk;

	PROCEDURE (VAR s: Car) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: Move DO
			IF parSteps THEN	(* нить: только то, что не трогает общие таблицы; остальное — SettleStep, по номерам *)
				IF mutAllocStep IN mutations THEN AllocJunk END;
				IF s.edge >= 0 THEN
					IF cMode[s.idx] = 1 THEN cPend[s.idx] := 2
					ELSIF DriveA(s, m.n) THEN cPend[s.idx] := 1; IF parPlans & (s.pos >= Lmm(s.edge)) THEN PlanA(s, m.n) END
					ELSE Publish(s)
					END
				ELSIF m.n >= s.depart THEN
					cPend[s.idx] := 2; cPlan[s.idx] := 0;
					IF parPlans & (s.idx < nPriv) & (s.rlen = 0) THEN PlanD(s, m.n) END
				END
			ELSIF s.edge >= 0 THEN
				IF cMode[s.idx] = 1 THEN MesoStep(s, m.n) ELSE Drive(s, m.n) END
			ELSIF m.n >= s.depart THEN Depart(s, m.n)
			END
		| m: Sync DO
			s.lane := cLane[s.idx]; s.pos := cPos[s.idx]; s.spd := cSpd[s.idx]; s.still := -1;
			IF cMode[s.idx] = 0 THEN SetNext(s) ELSE cNext[s.idx] := -1 END
		| m: Birth DO
			s.idx := m.idx; s.rng := m.seed; s.edge := -1; s.owner := -1; s.still := -1; cOwn[m.idx] := -1; s.rlen := 0;
			IF m.idx >= nPriv THEN	(* автобус: стоит на первой остановке маршрута, первый выезд — на первом шаге (BusCycle) *)
				s.v0f := 900; s.tfrom := Bus.sNode[Bus.lFirst[bLine[m.idx]]]; s.tto := s.tfrom; s.depart := 0; bAt[m.idx] := s.tfrom
			ELSE
				s.v0f := 850 + Rand(s.rng, 251);
				s.tfrom := Rand(s.rng, Map.nn);
				IF external THEN s.tto := s.tfrom; s.depart := far
				ELSE
					NextTrip(s.idx, s.tfrom, s.rng, s.tto, s.depart);
					s.depart := Rand(s.rng, 240) + s.depart DIV 8
				END
			END;
			cEdge[s.idx] := -1; cNext[s.idx] := -1; cMode[s.idx] := 0; cWake[s.idx] := s.depart
		| m: Trip DO	(* поездка извне: перекрёсток отправления, цель и срок *)
			TakeTrip(s, m)
		ELSE
		END
	END Receive;

	(* --- светофор ------------------------------------------------------------------------ *)

	PROCEDURE SetPhase (node, ms: INTEGER);
	(* Зелёная группа светофора перекрёстка node в модельное время ms. *)
		VAR t: INTEGER;
	BEGIN
		t := (ms + lightOff[node]) MOD cycleMs;
		IF t < greenMs THEN lightG[node] := 0
		ELSIF (t >= cycleMs DIV 2) & (t < cycleMs DIV 2 + greenMs) THEN lightG[node] := 1
		ELSE lightG[node] := -1
		END
	END SetPhase;

	PROCEDURE (VAR s: Light) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: Phase DO SetPhase(s.node, m.ms)
		| m: Birth DO
			s.node := m.idx; s.off := m.seed; lightG[s.node] := -1; lightOff[s.node] := m.seed
		ELSE
		END
	END Receive;

	(* --- часы: снимок мира и Move -------------------------------------------------------- *)

	PROCEDURE Snapshot;
	(* Кто впереди каждой машины: сортировка по полосам, лидер на соседнем участке, красный сигнал; счёт наездов. *)
		VAR i, l, e, k, a, b, c, d, nx, t, rem, lg, ls, lf, tm, ts, tl, lane: INTEGER;
	BEGIN
		FOR l := 0 TO nLanes DO laneStart[l] := 0 END;
		FOR e := 0 TO Map.ne - 1 DO eN[e] := 0; eV[e] := 0 END;
		FOR l := 0 TO nLanes - 1 DO tail[l] := far; tailSpd[l] := 0; tailLen[l] := carLen END;
		onRoad := 0;
		FOR i := 0 TO nc - 1 DO
			IF cEdge[i] >= 0 THEN
				INC(eN[cEdge[i]]); INC(eV[cEdge[i]], cSpd[i]); INC(onRoad);
				IF cMode[i] = 0 THEN
					l := cLane[i]; INC(laneStart[l + 1]);
					IF cPos[i] < tail[l] THEN tail[l] := cPos[i]; tailSpd[l] := cSpd[i]; tailLen[l] := LenOf(i) END
				END
			END
		END;
		FOR l := 1 TO nLanes DO INC(laneStart[l], laneStart[l - 1]) END;
		FOR l := 0 TO nLanes - 1 DO laneFill[l] := laneStart[l] END;
		FOR i := 0 TO nc - 1 DO
			IF (cEdge[i] >= 0) & (cMode[i] = 0) THEN l := cLane[i]; order[laneFill[l]] := i; INC(laneFill[l]) END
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
					c := order[k + 1]; lg := cPos[c] - cPos[i] - LenOf(c); ls := cSpd[c];
					IF lg < minGap THEN minGap := lg END;
					IF lg < 0 THEN INC(collisions) END
				ELSIF cNext[i] >= 0 THEN	(* лидер — хвост следующего участка *)
					nx := cNext[i]; tm := far; ts := 0; tl := carLen;
					FOR lane := laneBase[nx] TO laneBase[nx] + Map.elanes[nx] - 1 DO
						IF tail[lane] < tm THEN tm := tail[lane]; ts := tailSpd[lane]; tl := tailLen[lane] END
					END;
					IF tm < far THEN
						rem := Lmm(e) - cPos[i] + tm - tl;
						IF rem < lookAhead THEN lg := rem; ls := ts; lf := 2 END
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

	(* --- зона точной модели: смена модели участков и машин ----------------------------------- *)

	PROCEDURE Less (a, b: INTEGER): BOOLEAN;
	BEGIN
		RETURN (sKey[a] < sKey[b]) OR ((sKey[a] = sKey[b]) & (sIdx[a] < sIdx[b]))
	END Less;

	PROCEDURE Swap (a, b: INTEGER);
		VAR k: LONGINT; x: INTEGER;
	BEGIN
		k := sKey[a]; sKey[a] := sKey[b]; sKey[b] := k; x := sIdx[a]; sIdx[a] := sIdx[b]; sIdx[b] := x
	END Swap;

	PROCEDURE Sift (lo, hi: INTEGER);
		VAR r, c: INTEGER;
	BEGIN
		r := lo;
		LOOP
			c := 2 * r + 1; IF c >= hi THEN EXIT END;
			IF (c + 1 < hi) & Less(c, c + 1) THEN INC(c) END;
			IF Less(r, c) THEN Swap(r, c); r := c ELSE EXIT END
		END
	END Sift;

	PROCEDURE SortKeys (n: INTEGER);
	(* Пирамидальная сортировка пар (ключ, номер машины) по возрастанию: порядок не зависит от входа. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := n DIV 2 - 1 TO 0 BY -1 DO Sift(i, n) END;
		FOR i := n - 1 TO 1 BY -1 DO Swap(0, i); Sift(0, i) END
	END SortKeys;

	PROCEDURE Dist2 (e: INTEGER): LONGINT;
	(* Квадрат расстояния от центра зоны до ближайшей из трёх точек участка (начало, середина, конец), м2. *)
		VAR a, b, mx, my, dx, dy: INTEGER; d, r: LONGINT;
	BEGIN
		a := Map.nx[Map.efrom[e]]; b := Map.ny[Map.efrom[e]];
		dx := a - fx; dy := b - fy; d := LONG(dx) * dx + LONG(dy) * dy;
		mx := (a + Map.nx[Map.eto[e]]) DIV 2; my := (b + Map.ny[Map.eto[e]]) DIV 2;
		dx := mx - fx; dy := my - fy; r := LONG(dx) * dx + LONG(dy) * dy; IF r < d THEN d := r END;
		dx := Map.nx[Map.eto[e]] - fx; dy := Map.ny[Map.eto[e]] - fy; r := LONG(dx) * dx + LONG(dy) * dy; IF r < d THEN d := r END;
		RETURN d
	END Dist2;

	PROCEDURE Retarget (n: INTEGER);
	(* Участки в круге zoneR вокруг (fx, fy) — точные, дальше 1,25 zoneR — мезо (гистерезис, чтобы граница не дрожала).
		Машины сменивших модель участков переводятся без скачка: из мезо — от головы очереди, каждой место по её времени
		(ближе чем на длину машины с зазором к передней не ставится); в мезо — с их места и скорости, выход не раньше, чем
		через Hdw после передней. Машине уходит письмо Sync. *)
		VAR e, i, k, m, c, nm, cur, rank, l, lanes, p, v, rem, t, cnt: INTEGER; ri2, ro2: LONGINT; ok: BOOLEAN;
			lastP, lastL: ARRAY 16 OF INTEGER; sy: Sync;
	BEGIN
		ri2 := LONG(zoneR) * zoneR; ro2 := ri2 * 25 DIV 16;
		m := 0; c := 0;
		FOR e := 0 TO Map.ne - 1 DO
			eFlip[e] := 0;
			IF ~mesoOn THEN nm := 0
			ELSIF eMeso[e] = 1 THEN IF Dist2(e) < ri2 THEN nm := 0 ELSE nm := 1 END
			ELSE IF Dist2(e) > ro2 THEN nm := 1 ELSE nm := 0 END
			END;
			IF nm # eMeso[e] THEN eFlip[e] := 1 + nm; eMeso[e] := nm; INC(m) END;
			IF nm = 1 THEN INC(c) END
		END;
		mesoAny := c > 0;
		IF m = 0 THEN RETURN END;
		INC(flips, m);
		cnt := 0;
		FOR i := 0 TO nc - 1 DO
			IF cEdge[i] >= 0 THEN
				e := cEdge[i];
				IF ((eFlip[e] = 1) & (cMode[i] = 1)) OR ((eFlip[e] = 2) & (cMode[i] = 0)) THEN
					IF cMode[i] = 1 THEN p := MesoPos(i, n) ELSE p := cPos[i] END;
					sKey[cnt] := LONG(e) * 1073741824 + (1073741823 - p); sIdx[cnt] := i; INC(cnt)
				END
			END
		END;
		SortKeys(cnt);
		cur := -1; rank := 0;
		FOR k := 0 TO cnt - 1 DO
			i := sIdx[k]; e := cEdge[i];
			IF e # cur THEN
				cur := e; rank := 0;
				FOR l := 0 TO 15 DO lastP[l] := far; lastL[l] := carLen END
			END;
			lanes := Map.elanes[e]; IF lanes > 16 THEN lanes := 16 END;
			l := rank MOD lanes; INC(rank);
			IF eMeso[e] = 0 THEN	(* в точную: от головы, место по времени, не теснее длины машины с зазором *)
				p := SHORT(sKey[k] MOD 1073741824); p := 1073741823 - p;
				IF p > lastP[l] - (lastL[l] + s0) THEN p := lastP[l] - (lastL[l] + s0) END;
				IF p < 0 THEN p := 0 END;
				IF p > Lmm(e) - 1 THEN p := Lmm(e) - 1 END;
				lastP[l] := p; lastL[l] := LenOf(i);
				cLane[i] := laneBase[e] + l; cPos[i] := p; cMode[i] := 0; cWake[i] := 0; DEC(mesoN[e])
			ELSE	(* в мезо: с места и скорости *)
				p := cPos[i]; rem := Lmm(e) - p;
				v := MesoSpeed(e, 1000); IF cSpd[i] > v THEN v := cSpd[i] END;
				t := Schedule(e, v, rem, n);
				cMode[i] := 1; cIn[i] := n; cOut[i] := t; cP0[i] := p; cWake[i] := t; INC(mesoN[e]);
				cSpd[i] := SHORT(LONG(rem) * 1000 DIV (LONG(t - n) * dtMs))
			END;
			INC(converted);
			ok := ActorV.Tell(carRef[i], sy); ASSERT(ok, 103)
		END
	END Retarget;

	PROCEDURE (VAR s: Clock) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR i: INTEGER; ph: Phase; sn: Snap; mv: Move; ok: BOOLEAN;
	BEGIN
		WITH m: Tick DO
			ph.ms := m.n * dtMs;
			IF ~parSteps THEN FOR i := 0 TO nl - 1 DO ok := ActorV.Tell(lightRef[i], ph); ASSERT(ok, 100) END END;
			sn.n := m.n; ok := ActorV.Tell(self, sn); ASSERT(ok, 101)
		| m: Snap DO
			IF pulse # NIL THEN pulse(m.n) END;
			IF (m.n MOD retargetEvery = 0) & (mesoOn OR mesoAny) THEN Retarget(m.n) END;
			Snapshot;
			(* Светофоры меняют фазу после снимка: в последовательном шаге письма Phase разбираются после Snap часов
			   (часы разбирают своё письмо Snap подряд за Tick), снимок видит фазу прошлого шага, переходы машин — новую. *)
			IF parSteps THEN FOR i := 0 TO nl - 1 DO SetPhase(lightNode[i], m.n * dtMs) END END;
			IF parPlans THEN Map.SetTime(Tod(m.n)) END;
			mv.n := m.n;
			FOR i := 0 TO nc - 1 DO
				IF cWake[i] <= m.n THEN INC(woken); ok := ActorV.Tell(carRef[i], mv); ASSERT(ok, 102) END
			END;
			tick := m.n
		ELSE
		END
	END Receive;

	(* --- мир -------------------------------------------------------------------------- *)

	PROCEDURE InitW (cars, seed: INTEGER; ext: BOOLEAN; OUT res: INTEGER);
		VAR e, i, l, n, k, sd, dx, dy, px, py, nbus, br: INTEGER; ok: BOOLEAN; car: Car; lt: Light; clk: Clock;
			b: Birth; tk: Tick; sn: Snap; mv: Move; ph: Phase; trip: Trip; sy: Sync; none: ActorV.Ref;
	BEGIN
		res := 0; external := ext; startTod := defTod; arrHead := 0; arrCount := 0;
		IF arrCar = NIL THEN NEW(arrCar, arrCap); NEW(arrWho, arrCap) END;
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
			ActorV.RegisterMsg(trip, res); ASSERT(res = ActorV.ok, 108);
			ActorV.RegisterMsg(sy, res); ASSERT(res = ActorV.ok, 109)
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
		NEW(eMeso, Map.ne); NEW(mesoN, Map.ne); NEW(mesoCap, Map.ne); NEW(lastOut, Map.ne); NEW(nextExit, Map.ne); NEW(eFlip, Map.ne);
		FOR e := 0 TO Map.ne - 1 DO
			mesoCap[e] := SHORT(LONG(Lmm(e)) * Map.elanes[e] DIV mesoCell); IF mesoCap[e] < 2 THEN mesoCap[e] := 2 END
		END;
		mesoOn := FALSE; mesoAny := FALSE; fx := 0; fy := 0; zoneR := 1500; jN := 0; flips := 0; converted := 0; woken := 0; plans := 0;
		IF jCar = NIL THEN NEW(jCar, jCap); NEW(jEdge, jCap); NEW(jIn, jCap); NEW(jOut, jCap) END;
		NEW(laneStart, nLanes + 1); NEW(laneFill, nLanes + 1); NEW(tail, nLanes); NEW(tailSpd, nLanes); NEW(tailLen, nLanes);
		nPriv := cars; nbus := 0; busesOn := FALSE;
		IF wantBuses THEN
			IF ~busTried THEN busTried := TRUE; Bus.Load(Bus.defPath, br); busFound := br = Bus.ok END;
			IF busFound THEN
				busesOn := TRUE;
				FOR i := 0 TO Bus.nl - 1 DO INC(nbus, Bus.lFleet[i]) END
			END
		END;
		nb := nbus; nc := cars + nbus; gSeed := seed; tick := 0; trips := 0; collisions := 0; crossings := 0; redRuns := 0; forced := 0; onRoad := 0; minGap := far;
		NEW(cOwn, nc); NEW(cPend, nc); NEW(cPlan, nc); NEW(cEdge, nc); NEW(cLane, nc); NEW(cPos, nc); NEW(cSpd, nc); NEW(cNext, nc);
		NEW(lGap, nc); NEW(lSpd, nc); NEW(lFlag, nc); NEW(order, nc); NEW(route, nc * maxRoute);
		NEW(bLine, nc); NEW(bStop, nc); NEW(bPhase, nc); NEW(bBoard, nc); NEW(bRank, nc); NEW(bLoad, nc); NEW(bHead, nc); NEW(bAt, nc);
		FOR i := 0 TO nc - 1 DO bLine[i] := -1; bHead[i] := -1; bPhase[i] := 0; bBoard[i] := 0; bRank[i] := 0; bLoad[i] := 0; bAt[i] := -1; cOwn[i] := -1 END;
		busStops := 0; waiting := 0; onboard := 0; boardings := 0; alightings := 0; leftBehind := 0; rdHead := 0; rdCount := 0; pxCap := 0; pxFree := -1; pxWho := NIL;
		IF busesOn THEN
			NEW(lineNext, Bus.nl); NEW(lDep, Bus.nl); NEW(wHead, Bus.ns); NEW(wTail, Bus.ns);
			FOR i := 0 TO Bus.nl - 1 DO lDep[i] := 0 END;
			FOR i := 0 TO Bus.nl - 1 DO lineNext[i] := 0 END;
			FOR i := 0 TO Bus.ns - 1 DO wHead[i] := -1; wTail[i] := -1 END;
			IF rdWho = NIL THEN NEW(rdWho, arrCap); NEW(rdTag, arrCap); NEW(rdNode, arrCap) END;
			GrowPx;
			k := cars;
			FOR l := 0 TO Bus.nl - 1 DO
				FOR i := 0 TO Bus.lFleet[l] - 1 DO bLine[k] := l; bRank[k] := i; bPhase[k] := 2; INC(k) END
			END
		END;
		NEW(carRef, nc); NEW(cMode, nc); NEW(cWake, nc); NEW(cP0, nc); NEW(cIn, nc); NEW(cOut, nc); NEW(sKey, nc); NEW(sIdx, nc);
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
	END InitW;

	PROCEDURE Init* (cars, seed: INTEGER; OUT res: INTEGER);
	(** Мир: граф (Obx/Rsrc/Traffic/kaluga.tmap), cars машин в гаражах у случайных перекрёстков, светофоры, часы.
		Пост: res = ok; шагов сделано 0. *)
	BEGIN
		InitW(cars, seed, FALSE, res)
	END Init;

	PROCEDURE InitExternal* (cars, seed: INTEGER; OUT res: INTEGER);
	(** Мир, где поездки только извне: cars свободных машин ждут в гаражах, поездку даёт OrderFor, о прибытии говорит NextArrival.
		Генератора поездок нет. Пост: res = ok; шагов сделано 0. *)
	BEGIN
		InitW(cars, seed, TRUE, res)
	END InitExternal;

	PROCEDURE SetBuses* (on: BOOLEAN);
	(** Автобусы по маршрутам OpenStreetMap (ADR 0078): включить до Init или InitExternal. Файл маршрутов не нашёлся — автобусов нет (busesOn = FALSE).
		Выключено (по умолчанию) — мир прежний, хеш прежний. **)
	BEGIN
		wantBuses := on
	END SetBuses;

	PROCEDURE SetStart* (sec: INTEGER);
	(** Время суток на шаге 0, секунды. Звать сразу после Init, до первого шага. *)
	BEGIN
		startTod := sec MOD 86400
	END SetStart;

	PROCEDURE (VAR v: Orderer) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		WITH s: Car DO TakeTrip(s, v.t) END
	END Do;

	PROCEDURE OrderFor* (car, who, from, to, depart: INTEGER): BOOLEAN;
	(** Поездка жителя who машине car (свободной: в гараже, без заказа): из перекрёстка from в to, выезд на шаге depart.
		О приезде скажет NextArrival. FALSE — нет такой машины. На нитях (StartThreads) машина принимает поездку сразу, без
		письма (ActorV.With, ADR 0148): письмо разбирала бы рабочая нить, а часы следующего шага могли бы прочесть срок
		пробуждения машины раньше — мир зависел бы от гонки нитей. Пред на нитях: мир затих (Idle), зовёт одна нить. **)
		VAR o: Orderer;
	BEGIN
		IF (car < 0) OR (car >= nPriv) THEN RETURN FALSE END;
		o.t.from := from; o.t.to := to; o.t.depart := depart; o.t.who := who;
		IF parSteps THEN RETURN ActorV.With(carRef[car], o) END;
		RETURN ActorV.Tell(carRef[car], o.t)
	END OrderFor;

	PROCEDURE NextArrival* (OUT car, who: INTEGER): BOOLEAN;
	(** Следующая приехавшая поездка (по порядку приезда): машина car свободна, житель who приехал. FALSE — прибытий нет. **)
	BEGIN
		IF arrCount = 0 THEN RETURN FALSE END;
		car := arrCar[arrHead]; who := arrWho[arrHead];
		arrHead := (arrHead + 1) MOD arrCap; DEC(arrCount);
		RETURN TRUE
	END NextArrival;

	PROCEDURE FastForward* (toTick: INTEGER): BOOLEAN;
	(** Пропустить шаги до toTick, если на дорогах никого нет (и писем нет): время суток идёт, мир не считается.
		FALSE — на дорогах есть машины или письма (ничего не сделано). **)
		VAR i: INTEGER;
	BEGIN
		IF (toTick < tick) OR (ActorV.Ready() > 0) THEN RETURN FALSE END;
		FOR i := 0 TO nc - 1 DO IF cEdge[i] >= 0 THEN RETURN FALSE END END;
		tick := toTick;
		RETURN TRUE
	END FastForward;

	PROCEDURE SetMeso* (on: BOOLEAN);
	(** Две модели движения (ADR 0075): включено — участки дальше зоны вокруг точки интереса идут очередью (мезо), в зоне — IDM.
		Выключено — IDM везде (машины мезо-участков переводятся в точную модель на ближайшем пересмотре зоны). **)
	BEGIN
		mesoOn := on
	END SetMeso;

	PROCEDURE SetFocus* (x, y: INTEGER);
	(** Центр зоны точной модели на карте, м (камера зрителя). Зона пересматривается раз в 2 с модельного времени. **)
	BEGIN
		fx := x; fy := y
	END SetFocus;

	PROCEDURE SetZone* (r: INTEGER);
	(** Радиус зоны точной модели, м (по умолчанию 1500). **)
	BEGIN
		IF r < 100 THEN r := 100 END;
		zoneR := r
	END SetZone;

	PROCEDURE Counts* (OUT exact, meso, garage: INTEGER);
	(** Личных машин в точной модели, в мезо и в гаражах (автобусы — BusCounts). **)
		VAR i: INTEGER;
	BEGIN
		exact := 0; meso := 0; garage := 0;
		FOR i := 0 TO nPriv - 1 DO
			IF cEdge[i] < 0 THEN INC(garage) ELSIF cMode[i] = 1 THEN INC(meso) ELSE INC(exact) END
		END
	END Counts;

	PROCEDURE Fleet* (OUT driving, starting, background, parked: INTEGER);
	(** Личные машины по жителю (табло, ADR 0214): с жителем на дороге; с жителем в гараже (выезд заказан, срок не настал или нет места на
		участке); на дороге без жителя (поездки генератора — фоновые; с жителями их нет); в гараже без жителя. Сумма — nPriv. **)
		VAR i: INTEGER;
	BEGIN
		driving := 0; starting := 0; background := 0; parked := 0;
		FOR i := 0 TO nPriv - 1 DO
			IF cOwn[i] >= 0 THEN
				IF cEdge[i] >= 0 THEN INC(driving) ELSE INC(starting) END
			ELSIF cEdge[i] >= 0 THEN INC(background)
			ELSE INC(parked)
			END
		END
	END Fleet;

	PROCEDURE BusCounts* (OUT exact, meso, stopped: INTEGER);
	(** Автобусов в точной модели, в мезо и на остановках или конечной. **)
		VAR i: INTEGER;
	BEGIN
		exact := 0; meso := 0; stopped := 0;
		FOR i := nPriv TO nc - 1 DO
			IF cEdge[i] < 0 THEN INC(stopped) ELSIF cMode[i] = 1 THEN INC(meso) ELSE INC(exact) END
		END
	END BusCounts;

	PROCEDURE PedWait* (node, group, n: INTEGER): INTEGER;
	(** Пешеход идёт вдоль дороги группы group (0 запад-восток, 1 север-юг) и приходит к перекрёстку node в такт n: сколько тактов ждать
		зелёного (переходит дорогу вместе с попутными машинами; 0 — без светофора или зелёный). **)
	BEGIN
		IF (node < 0) OR (node >= Map.nn) OR (Map.sig[node] # 1) THEN RETURN 0 END;
		RETURN GreenIn(node, group, n)
	END PedWait;

	PROCEDURE (VAR v: Settler) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		WITH s: Car DO
			IF v.what = 1 THEN DriveB(s, v.n)
			ELSIF s.edge >= 0 THEN MesoStep(s, v.n)
			ELSE Depart(s, v.n)
			END
		END
	END Do;

	PROCEDURE SettleStep*;
	(** Вторая половина шага на нитях: после тишины (ActorV.Quiesce) машины, которым нужен переход, выезд или шаг в мезо,
		доделываются здесь, по возрастанию номера, — тот же порядок, что у последовательного шага, поэтому хеш мира не
		зависит от числа нитей. Зовётся с одной нити (не из обработчика), когда рабочие нити молчат. **)
		VAR i: INTEGER; v: Settler; ok: BOOLEAN;
	BEGIN
		v.n := tick;
		FOR i := 0 TO nc - 1 DO
			IF cPend[i] # 0 THEN
				v.what := cPend[i]; cPend[i] := 0;
				ok := ActorV.With(carRef[i], v); ASSERT(ok, 105)
			END
		END;
		settlePend := FALSE
	END SettleStep;

	PROCEDURE StartThreads* (n: INTEGER): BOOLEAN;
	(** Шаги мира считают n рабочих нитей ActorV (ADR 0079): StepPar. n = 0 — снова последовательно (Step, Launch и Run).
		Пред: мир создан (Init), письма в пути нет. **)
		VAR i: INTEGER;
	BEGIN
		IF n = 0 THEN
			IF ActorV.Workers() > 0 THEN ActorV.StopWorkers END;
			parSteps := FALSE; parPlans := FALSE; paused := FALSE; RETURN TRUE
		END;
		IF ActorV.Workers() > 0 THEN ActorV.StopWorkers END;
		IF ~ActorV.StartWorkers(n) THEN RETURN FALSE END;
		parSteps := TRUE; paused := FALSE; parPlans := plansWanted; nThreads := n;
		NEW(rctx, n);
		FOR i := 0 TO n - 1 DO rctx[i] := Map.NewCtx() END;
		RETURN TRUE
	END StartThreads;

	PROCEDURE PauseThreads*;
	(** Остановить рабочие нити на время работы, которой нужен последовательный исполнитель (письма жителей ObxCity на границе
		минуты и часа: ActorV.Run, ADR 0148). Режим шага на нитях остаётся (вторая половина, маршруты, хеш — прежние); ResumeThreads
		запускает нити снова. Пред: шаг на нитях (StartThreads), мир затих (Idle) — 20. **)
	BEGIN
		ASSERT(parSteps & ~settlePend & ActorV.Quiesce(0), 20);
		IF ActorV.Workers() > 0 THEN ActorV.StopWorkers END;
		paused := TRUE
	END PauseThreads;

	PROCEDURE ResumeThreads* (): BOOLEAN;
	(** Снова nThreads рабочих нитей после PauseThreads. Пред: письма в пути нет. Пост: TRUE — нити запущены; FALSE — не
		запустились, мир последовательный (как StartThreads(0)). **)
	BEGIN
		ASSERT(parSteps, 20);
		paused := FALSE;
		IF ActorV.Workers() > 0 THEN RETURN TRUE END;
		IF ~(mutNoResume IN mutations) & ActorV.StartWorkers(nThreads) THEN RETURN TRUE END;
		parSteps := FALSE; parPlans := FALSE; RETURN FALSE
	END ResumeThreads;

	PROCEDURE Threads* (): INTEGER;
	(** Пост: рабочих нитей шага (StartThreads, в паузе тоже); 0 — шаг последовательный. **)
	BEGIN
		IF parSteps THEN RETURN nThreads END;
		RETURN 0
	END Threads;

	PROCEDURE Arrivals* (): INTEGER;
	(** Пост: приехавших поездок, ещё не взятых NextArrival. **)
	BEGIN
		RETURN arrCount
	END Arrivals;

	PROCEDURE SetParPlans* (on: BOOLEAN);
	(** Маршруты считаются в параллельной половине шага (нити), по стоимостям участков на начало шага; в последовательной
		половине стоимость уже не влияет на план этого шага. Результат не зависит от числа нитей, но отличается от
		последовательного шага (там план видит стоимости, обновлённые машинами с меньшим номером в том же шаге): хеш мира
		на нитях другой, чем золотой последовательный. Включено по умолчанию (решение владельца 03.12): действует с
		StartThreads(n > 0), последовательный мир (Run, Step без нитей) не затронут и даёт золотой хеш. FALSE — шаг на нитях
		даёт тот же хеш, что последовательный, но планы идут в последовательной половине и выигрыша почти нет.
		Звать до StartThreads. **)
	BEGIN
		plansWanted := on; IF ~parSteps THEN parPlans := FALSE END
	END SetParPlans;

	PROCEDURE LaunchPar*;
	(** Заказать один шаг на нитях (неблокирующе; письмо Tick часам). Закончен — когда ActorV.InFlight() = 0; тогда SettleStep. **)
		VAR t: Tick; ok: BOOLEAN;
	BEGIN
		ASSERT(parSteps, 20);
		settlePend := TRUE;
		t.n := tick + 1; ok := ActorV.Tell(clock, t); ASSERT(ok, 100)
	END LaunchPar;

	PROCEDURE StepPar*;
	(** Один шаг мира на нитях блокирующе: заказ, тишина, переходы. **)
		VAR ok: BOOLEAN;
	BEGIN
		LaunchPar;
		ok := ActorV.Quiesce(600000); ASSERT(ok, 21);
		SettleStep
	END StepPar;

	PROCEDURE Launch*;
	(** Заказать один шаг мира (асинхронно; считают акторы в исполнителе ActorV). На нитях (StartThreads) — LaunchPar:
		закончен, когда Idle() = TRUE (он же делает SettleStep). *)
		VAR t: Tick; ok: BOOLEAN;
	BEGIN
		IF parSteps THEN LaunchPar; RETURN END;
		t.n := tick + 1; ok := ActorV.Tell(clock, t); ASSERT(ok, 100)
	END Launch;

	PROCEDURE Order* (car: INTEGER; IN t: Trip): BOOLEAN;
	(** Поездка машине car письмом Trip (так её будет присылать житель): откуда, куда, к какому шагу.
		Принимается, пока машина в гараже. FALSE — машины нет. *)
		VAR m: Trip;
	BEGIN
		m.from := t.from; m.to := t.to; m.depart := t.depart; m.who := -1;
		RETURN (car >= 0) & (car < nPriv) & ActorV.Tell(carRef[car], m)
	END Order;

	PROCEDURE Idle* (): BOOLEAN;
	(** Мир затих: ни одного письма в пути. На паузе нитей (PauseThreads) — TRUE: шаг не идёт (ADR 0178). На нитях: тишина (ActorV.Quiesce) и доделанная вторая половина шага
		(SettleStep) — зовётся с главной нити, например из действия окна (ActorV.Poll). *)
	BEGIN
		IF parSteps THEN
			IF paused THEN RETURN TRUE END;	(* пауза нитей (PauseThreads): шаг не идёт, письма жителей разбирает тот, кто поставил паузу *)
			IF ~ActorV.Quiesce(0) THEN RETURN FALSE END;
			IF settlePend THEN SettleStep END;
			RETURN TRUE
		END;
		RETURN ActorV.Ready() = 0
	END Idle;

	PROCEDURE Step*;
	(** Один шаг блокирующе (тесты и замеры; не из обработчика ActorV). *)
		VAR n: INTEGER;
	BEGIN
		IF parSteps THEN StepPar; RETURN END;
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
			h := (h * 16777619 + cSpd[i]) MOD 4294967296;
			IF cMode[i] = 1 THEN h := (h * 16777619 + cOut[i]) MOD 4294967296 END
		END;
		IF nb > 0 THEN
			h := (h * 16777619 + boardings) MOD 4294967296; h := (h * 16777619 + alightings) MOD 4294967296;
			h := (h * 16777619 + waiting) MOD 4294967296; h := (h * 16777619 + onboard) MOD 4294967296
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
		IF cMode[i] = 1 THEN tgt := MesoPosOn(i, e, tick) / (Lmm(e) * 1.0) * len ELSE tgt := cPos[i] / (Lmm(e) * 1.0) * len END;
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

	PROCEDURE BusPos* (i: INTEGER; OUT x, y, dx, dy: REAL);
	(** Место автобуса i (nPriv .. nc-1) на плоскости, м, и направление: на дороге — как у машины, на остановке — перекрёсток остановки. **)
	BEGIN
		IF cEdge[i] >= 0 THEN CarPos(i, x, y, dx, dy)
		ELSE x := Map.nx[bAt[i]]; y := Map.ny[bAt[i]]; dx := 1; dy := 0
		END
	END BusPos;

BEGIN
	plansWanted := TRUE; mutations := {}; wantBuses := FALSE; busesOn := FALSE; nPriv := 0; nb := 0; pulse := NIL; startTod := defTod; external := FALSE; driver := NIL; boundary := NIL; residents := NIL
END ObxTraffic.

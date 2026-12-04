# Обзор на примерах: ObxCity

Город и эпидемия: сетка районов, в районах дома, работы, школы и магазины, жители ходят по
распорядку дня и в местах заражают друг друга. Место и житель — виртуальные акторы `ActorVGrain`:
состояние жителя — запись фиксированного размера без указателей, распорядок — цепочка напоминаний
`ActorVRemind` на модельных часах, суточная статистика районов — окна `ActorVWindow`. Время
модельное, шаг — час. Пример относится к разделу 2 руководства `Actor/Docu/ru/Actors.md`. Интерфейсы
`ActorV` и `ActorVGrain` одобрены владельцем 03.12.2026; `ActorVRemind` и `ActorVWindow` не согласованы и могут измениться.

Так выглядит город из 8 x 8 районов и 19 968 жителей (команда `tools/city-snap.sh`, зерно 2, восемь
заражённых в одном районе, час 13). Через 20 суток вспышка расходится вокруг очага, к 45 суткам кривая
заразных у пика, к 75 суткам болезнь прошла, переболели примерно девять из десяти,
к 100 суткам карта снова тёмная.

**Как читать картинку.** Каждый человек в модели в одном из четырёх состояний (модель SEIR): здоров и
может заболеть (S, зелёный), заражён, но ещё не заразен для других (E, жёлтый), болен и заразен (I,
красный), переболел и больше не заразится (R, синий). Внизу кривая: сколько процентов жителей в каждом
состоянии в каждые сутки; красная линия — волна болезни, она растёт, достигает пика и спадает. Вверху
карта: каждый квадрат — район, точки в нём — жители там, где они сейчас (днём их стягивает на работы и в
школы), цвет точки — состояние. Цвет самого района показывает, какая доля его жителей больна прямо
сейчас (E и I вместе): тёмный — почти никто, красный — 30 % и больше. Поэтому вспышка видна как приход
и уход: район темнеет, краснеет у пика и снова темнеет, когда болезнь ушла, и остаются синие точки
переболевших. В строке сверху — модельные сутки и час, число жителей и сколько из них болеют сейчас.

![20 суток](../../../docs/img/city-20.png)
![45 суток](../../../docs/img/city-45.png)
![75 суток](../../../docs/img/city-75.png)
![100 суток](../../../docs/img/city-100.png)

```
MODULE ObxCity;
(** Город и эпидемия на виртуальных акторах: сетка районов, в районах
	места (дома, работы, школы, магазины), жители ходят по распорядку дня,
	в местах заражают друг друга. Время модельное, шаг — час. Все акторы —
	ActorVGrain; интерфейсы ActorV, ActorVGrain, ActorVRemind и ActorVWindow
	не согласованы и могут измениться.

	Виды акторов:
	"person" — житель: запись без указателей (класс, день и номер ноги
	распорядка, SEIR-состояние, час его начала, место); выгружается в
	хранилище снимков (SetIdle) и поднимается письмом или напоминанием;
	"place" — место: список присутствующих (номер жителя и состояние),
	число заразных; за час рассылает заражение;
	"district" — район: число жителей по состояниям (S, E, I, R) и окно
	ActorVWindow «новых заражений за сутки»;
	"report" — приёмник окон районов: суточные ряды для графика.

	Жители приходят в место письмом Arrive и уходят письмом Leave; смена
	состояния на месте — письмо Change. Распорядок — цепочка напоминаний
	ActorVRemind на модельных часах: каждая нога дня (час, куда идти)
	ставит следующее напоминание; у выгруженного жителя напоминание
	остаётся в хранилище и будит его. Болезнь — второе напоминание жителя:
	S -> E (после заражения), E -> I через скрытый срок, I -> R через
	срок заразности; сроки берутся из зерна, номера жителя и часа.

	Час t идёт фазами. 1) Часы ставятся на t, ActorVRemind.Fire будит
	жителей, чьи ноги и сроки болезни настали; все письма разобраны.
	2) Каждому месту с заразными (список «горячих» мест — у узла) приходит
	Hour: доля заразных среди присутствующих даёт вероятность, каждому
	восприимчивому бросок по зерну, номеру жителя и часу решает, придёт ли
	ему Infect. 3) Письма разобраны; Tick выгружает простоявших жителей.
	Фазы разделены полным разбором писем, поэтому результат не зависит от
	порядка доставки внутри фазы: он равен простому последовательному
	счёту той же модели (Obx_devCity). Выделений в куче на часе нет, кроме
	редких в коде хранилища: рост таблицы ключей и сжатие хранилища
	напоминаний (Tidy, раз в сутки, когда мусора больше живых записей).

	Привязка жителя к местам задаётся формулой от номера жителя, без
	таблиц: дом — трое подряд; работа, школа и магазин — перестановка
	номеров в районе (своя на каждый вид места), подгруппа из 12 жителей
	идёт в тот же район или в один из восьми соседних (по тору), место
	принимает две подгруппы. Сдвиг зависит только от вида и подгруппы,
	поэтому район -> район — перестановка и в место ходит не больше 24
	жителей; подгруппы одного места — из разных районов, поэтому
	заражение переходит из района в район, и от района вспышки идёт волна.

	Режим «карта» (OpenMap, InitMap): город — здания карты OpenStreetMap, а не сетка
	формул. Модуль ObxCityMap читает файл зданий (tools/city-osm-fetch.py,
	© OpenStreetMap contributors, ODbL) и строит из него жителей, домохозяйства,
	единицы работы, школы и магазина (до 24 закреплённых жителей) и районы-ячейки 1 км;
	привязка жителя — таблицы номера жителя, а не формулы (PlaceCode, Class, IsCase,
	DistOf, KindOfCode читают их в этом режиме). Акторы, фазы часа, напоминания и окна —
	те же, что в синтетическом городе; вид места определяется по коду единицы.
	Болезнь — грипп: скрытый срок 24..48 часов, заразность 72..120 часов, R0 по умолчанию 1,5
	(литература — страница примера); вероятность заражения по виду места (beta) подбирает
	Calibrate по распорядку так, чтобы R0 модели был заданным, а вид места давал заданную долю
	R0. Синтетический режим (Init) не менялся: его хеш и тесты прежние.

	Что узел держит вне состояний акторов (не входит в снимки, нужно
	только узлу): список горячих мест, показания для окна — состояние и
	район каждого жителя (shownState, shownDist), суточные ряды, часовые
	ряды S, E, I, R из счётчиков районов. *)

	IMPORT Console, Strings, Services, ActorV, VG := ActorVGrain, VR := ActorVRemind, VW := ActorVWindow, Map := ObxCityMap;

	CONST
		kHome* = 0; kWork* = 1; kSchool* = 2; kShop* = 3;	(** виды мест *)
		sS* = 0; sE* = 1; sI* = 2; sR* = 3;	(** состояния *)
		maxSide* = 64; maxPd* = 24576; maxDays* = 400;
		group = 24;	(* жителей в месте работы, школы или магазина; район даёт места кратно group *)
		cap = 32;	(* присутствующих в месте *)
		base = 40000000H;	(* ключ = номер мира * base + номер в мире *)
		noMove = 1; noDisease = 2; noWindow = 1;	(* номера напоминаний жителя и района *)
		hotSlack = 16;
		finished = 0; more = 1; parked = 2;	(* итоги Piece *)

		(** порчи — только для тестов *)
		mutDropLeave* = 0;	(** уходя, житель не шлёт Leave прежнему месту *)
		mutIgnorePlace* = 1;	(** заражение не учитывает вид места: везде как дома *)
		mutNoReminder* = 2;	(** распорядок без напоминания: следующая нога не ставится *)
		mutNoOnward* = 3;	(** заражённый не становится заразным (E -> R): замер R0 режима «карта» — заражения только от начальных больных *)

		defR0* = 1500; defHome* = 300; defWork* = 190; defSchool* = 180;
			(** режим «карта» по умолчанию: R0 1,5; доли R0 по виду места, тысячные (магазин и улица — остаток 330) *)

		horizon = 168;	(* часов недели для калибровки режима «карта» *)

	TYPE
		Person = RECORD (VG.State)
			born, cls, day, leg, st, since, loc, dest: INTEGER	(* dest: место назначения в пути + 1, 0 — не в пути (Travel) *)
		END;

		Place = RECORD (VG.State)
			born, pkind, n, nInf, listed, pad: INTEGER;
			ents: ARRAY cap OF INTEGER	(* номер жителя * 4 + состояние *)
		END;

		District = RECORD (VG.State)
			born, pad: INTEGER;
			cnt: ARRAY 4 OF INTEGER;
			w: VW.Windows
		END;

		Report = RECORD (VG.State) got, pad: INTEGER END;

		Begin = RECORD (ActorV.Msg) a, b: INTEGER END;
		Nop = RECORD (ActorV.Msg) a, b: INTEGER END;
		Infect = RECORD (ActorV.Msg) t, pad: INTEGER END;
		Arrive = RECORD (ActorV.Msg) who, st: INTEGER END;
		Leave = RECORD (ActorV.Msg) who, pad: INTEGER END;
		Change = RECORD (ActorV.Msg) who, st: INTEGER END;
		Hour = RECORD (ActorV.Msg) t, pad: INTEGER END;
		Done = RECORD (ActorV.Msg) a, b: INTEGER END;	(* жителю: поездка кончилась, прийти в место назначения *)
		Trans = RECORD (ActorV.Msg) from, to, t, pad: INTEGER END;

		(** Поездка жителя: звать при уходе на ногу распорядка между разными местами (код места откуда и куда, час).
			TRUE — поездку берёт внешний мир (ObxTrafficCity): житель остаётся на прежнем месте, пока ему не придёт Arrived;
			FALSE — житель приходит сразу, как всегда. **)
		Travel* = PROCEDURE (who, from, to, hour: INTEGER): BOOLEAN;

		Hours = POINTER TO RECORD (VR.Clock) t: LONGINT END;

		Ints = POINTER TO ARRAY OF INTEGER;

		(** Письмо дирижёру часов (Launch). *)
		Beat = RECORD (ActorV.Msg) pad, pad2: INTEGER END;
		(** Дирижёр часов: актор, который ведёт мир письмами, без вложенного ActorV.Run. *)
		Conductor = RECORD (ActorV.State) pad: INTEGER END;

		Sum = RECORD (ActorV.Visitor) END;
		One = RECORD (ActorV.Visitor) END;
		Look = RECORD (ActorV.Visitor) END;
		LookPlace = RECORD (ActorV.Visitor) code: INTEGER END;
		Peeker = RECORD (ActorV.Visitor) st, since, loc, day, leg: INTEGER END;

	VAR
		persons-, places-, districts-, reports-: VG.Kind;
		mutations*: SET;
		travel*: Travel;	(** NIL — жители приходят в место сразу (по умолчанию) **)
		closed-: SET;	(** закрытые виды мест: kWork, kSchool *)
		pendClosed: SET; hasPend: BOOLEAN;	(* Close во время Launch: вступает на границе часа *)
		conductors: ActorV.Kind; conductor: ActorV.Ref;
		conducting: BOOLEAN; launchLimit: INTEGER;
		stopPhase: INTEGER;	(* -1 — дирижёр идёт до launchLimit; иначе встаёт, дойдя до этой фазы часа (StartHour: середина часа, FinishHour: конец) *)
		cPhase, cI, cN: INTEGER;	(* фаза часа дирижёра, место в рассылке, мест с заразными *)
		runGen, postedGen: INTEGER;	(* поколение мира; поколение, для которого поставлена работа Post *)
		store: VG.Store; remStore: VG.MemStore;
		compactions-: INTEGER;	(** сжатий хранилища напоминаний *)
		clock: Hours;
		gen: INTEGER;
		side-, nd-, pd-, pop-, seed-, groups, stride, cases, idle-, days-: INTEGER;
			(** районов по стороне и всего; жителей в районе и всего; зерно; мест-домов в районе; ... *)
		mulW, mulS, mulP, addW, addS, addP: INTEGER;
		now-: INTEGER;	(** модельный час; -1 — мир не начат *)
		beta-: ARRAY 4 OF INTEGER;	(** вероятность заражения в час при всех заразных, ppm *)
		mapMode-: BOOLEAN;	(** мир построен InitMap: места и привязки — из ObxCityMap *)
		nplaces-: INTEGER;	(** мест (единиц): кодов места 0..nplaces-1 *)
		r0Model-: INTEGER;	(** режим «карта»: R0 модели по распорядку и бета, тысячные (расчёт Calibrate) *)
		contactShare-: ARRAY 4 OF INTEGER;	(** режим «карта»: доли вида места в R0 по расчёту, тысячные *)
		sample: Person; samplePl: Place; sampleD: District; sampleR: Report; noTemp: VG.NoTemp;

		hotA, hotB: Ints; hotCur, hotNext: Ints; hotN: INTEGER;
		shownState-, shownDist-: Ints;	(** показания для окна: состояние и район (по месту) жителя *)
		serS-, serE-, serI-, serR-: Ints;	(** по часам: жителей в состояниях, из счётчиков районов *)
		daily-: Ints;	(** новых заражений: [сутки * районов + район], из окон районов *)
		reportId: VG.Id;

		(** счётчики *)
		sent-, refused-, delivered-, stray-, regFailed-, infections-: LONGINT;
		arrivals-: ARRAY 4 OF LONGINT;	(** приходов по видам мест *)
		sumS, sumE, sumI, sumR: INTEGER;
		(* Audit *)
		auCnt: ARRAY 4 OF INTEGER; auHash: LONGINT; auPresent, auBad: INTEGER;
		expN, expI: Ints;

	(* --- числа ---------------------------------------------------------------------- *)

	PROCEDURE Xor (a, b: INTEGER): INTEGER;
	BEGIN
		RETURN ORD(BITS(a) / BITS(b))
	END Xor;

	PROCEDURE Mix (h: INTEGER): INTEGER;
	(* Финальное перемешивание murmur3 на 32 битах: заворот умножения одинаков на i386 и amd64. *)
	BEGIN
		h := Xor(h, h DIV 65536 MOD 65536);
		h := h * (-2048144789);
		h := Xor(h, h DIV 8192 MOD 524288);
		h := h * (-1028477387);
		RETURN Xor(h, h DIV 65536 MOD 65536)
	END Mix;

	PROCEDURE Roll* (a, b, salt: INTEGER): INTEGER;
	(** Детерминированный бросок по зерну мира, двум числам и «соли». Пост: 0 <= результат < 2^30. *)
		VAR h: INTEGER;
	BEGIN
		h := Mix(seed * 7919 + salt);
		h := Mix(h + a); h := Mix(h + b);
		RETURN h MOD 40000000H
	END Roll;

	PROCEDURE Prob* (pkind, nInf, n: INTEGER): INTEGER;
	(** Вероятность заражения восприимчивого за час в месте вида pkind, где n присутствующих,
		из них nInf заразных, в миллионных долях: бета вида места на долю заразных.
		Пред: 0 < n, 0 <= nInf <= n. *)
		VAR p: INTEGER;
	BEGIN
		p := beta[pkind] * nInf DIV n;
		IF p > 1000000 THEN p := 1000000 END;
		RETURN p
	END Prob;

	PROCEDURE Latent* (who, t: INTEGER): INTEGER;
	(** Скрытый срок после заражения в час t, часов: 36..84; в режиме «карта» 24..48 (1–2 суток, грипп). *)
	BEGIN
		IF mapMode THEN RETURN 24 + Roll(who, t, 3) MOD 25 END;
		RETURN 36 + Roll(who, t, 3) MOD 49
	END Latent;

	PROCEDURE Infectious* (who, t: INTEGER): INTEGER;
	(** Срок заразности, начатой в час t, часов: 72..168; в режиме «карта» 72..120 (3–5 суток, грипп). *)
	BEGIN
		IF mapMode THEN RETURN 72 + Roll(who, t, 2) MOD 49 END;
		RETURN 72 + Roll(who, t, 2) MOD 97
	END Infectious;

	(* --- устройство города ------------------------------------------------------------ *)

	PROCEDURE Class* (who: INTEGER): INTEGER;
	(** 0 — работает (42 %), 1 — учится (20 %), 2 — дома и в магазин (38 %); в режиме «карта» доли и номера
		даёт ObxCityMap.Build. *)
		VAR r: INTEGER;
	BEGIN
		IF mapMode THEN RETURN Map.pcls[who] END;
		r := Roll(who, 0, 4) MOD 100;
		IF r < 42 THEN RETURN 0 ELSIF r < 62 THEN RETURN 1 ELSE RETURN 2 END
	END Class;

	PROCEDURE IsCase* (who: INTEGER): BOOLEAN;
	(** Начальный больной (заразный с часа 0): около cases жителей одного района, равномерно по номерам;
		район вспышки — на треть стороны от угла сетки. *)
		VAR step: INTEGER;
	BEGIN
		IF mapMode THEN RETURN Map.isCase[who] = 1 END;
		IF who DIV pd # side DIV 3 * side + side DIV 3 THEN RETURN FALSE END;
		step := pd DIV MIN(cases, pd); IF step < 1 THEN step := 1 END;
		RETURN who MOD pd MOD step = seed MOD step
	END IsCase;

	PROCEDURE Shift (d, pkind, u: INTEGER): INTEGER;
	(* Район, в который идёт подгруппа u (12 жителей района d): тот же или один из восьми соседей по тору.
	   Сдвиг зависит только от вида места и подгруппы, поэтому район -> район — перестановка и в одно место
	   из одного района идёт не больше 12 жителей. *)
		VAR r, dx, dy: INTEGER;
	BEGIN
		r := Roll(u, pkind, 77) MOD 16;
		IF r < 8 THEN RETURN d END;
		CASE r OF
			8: dx := 1; dy := 0
		| 9: dx := -1; dy := 0
		| 10: dx := 0; dy := 1
		| 11: dx := 0; dy := -1
		| 12: dx := 1; dy := 1
		| 13: dx := -1; dy := -1
		| 14: dx := 1; dy := -1
		| 15: dx := -1; dy := 1
		END;
		RETURN (d DIV side + dy + side) MOD side * side + (d MOD side + dx + side) MOD side
	END Shift;

	PROCEDURE PlaceCode* (who, pkind: INTEGER): INTEGER;
	(** Место жителя who вида pkind: код места = вид * stride + район * groups + номер в районе.
		Дом — трое подряд. Работа, школа, магазин: номер в районе перемешан перестановкой (своей на
		каждый вид), подгруппа из 12 жителей идёт в район со сдвигом, место принимает две подгруппы
		(из разных районов, если сдвиги разные): не больше 24 жителей. Сдвиг — на соседний район по тору,
		поэтому эпидемия идёт от района вспышки волной. *)
		VAR d, j, p, u: INTEGER;
	BEGIN
		IF mapMode THEN
			CASE pkind OF
				kHome: RETURN Map.homeU[who]
			| kWork: RETURN Map.workU[who]
			| kSchool: RETURN Map.schoolU[who]
			| kShop: RETURN Map.shopU[who]
			END
		END;
		d := who DIV pd; j := who MOD pd;
		CASE pkind OF
			kHome: RETURN stride * kHome + d * groups + j DIV 3
		| kWork: p := (j * mulW + addW) MOD pd
		| kSchool: p := (j * mulS + addS) MOD pd
		| kShop: p := (j * mulP + addP) MOD pd
		END;
		u := p DIV 12;
		RETURN stride * pkind + Shift(d, pkind, u) * groups + u DIV 2
	END PlaceCode;

	PROCEDURE DistOf* (code: INTEGER): INTEGER;
	(** Район места с кодом code. *)
	BEGIN
		IF mapMode THEN RETURN Map.udist[code] END;
		RETURN code MOD stride DIV groups
	END DistOf;

	PROCEDURE KindOfCode* (code: INTEGER): INTEGER;
	BEGIN
		IF mapMode THEN RETURN Map.ukind[code] END;
		RETURN code DIV stride
	END KindOfCode;

	PROCEDURE Leg* (cls, who, day, leg: INTEGER; OUT hour, dest: INTEGER): BOOLEAN;
	(** Нога leg распорядка дня day жителя who класса cls: час и вид места, куда идти. FALSE — в этот
		день ног меньше. Рабочий день — с понедельника по пятницу (day MOD 7 < 5).
		Работающий: 8 на работу, 17 в магазин или домой (35 % дней — в магазин), в магазин — 18 домой.
		Школьник: 8 в школу, 15 домой или в магазин (25 %), 16 домой. Остальные: 10 в магазин (60 %
		дней), 11 домой. В выходные работающий и школьник: 11 в магазин (50 %), 13 домой. *)
		VAR r, n: INTEGER; hr, ds: ARRAY 3 OF INTEGER; weekend: BOOLEAN;
	BEGIN
		r := Roll(who, day, 5) MOD 100; weekend := day MOD 7 >= 5; n := 0;
		IF cls = 2 THEN
			IF r < 60 THEN hr[0] := 10; ds[0] := kShop; hr[1] := 11; ds[1] := kHome; n := 2 END
		ELSIF weekend THEN
			IF r < 50 THEN hr[0] := 11; ds[0] := kShop; hr[1] := 13; ds[1] := kHome; n := 2 END
		ELSE
			hr[0] := 8; n := 1;
			IF cls = 0 THEN
				ds[0] := kWork; hr[1] := 17; n := 2;
				IF r < 35 THEN ds[1] := kShop; hr[2] := 18; ds[2] := kHome; n := 3 ELSE ds[1] := kHome END
			ELSE
				ds[0] := kSchool; hr[1] := 15; n := 2;
				IF r < 25 THEN ds[1] := kShop; hr[2] := 16; ds[2] := kHome; n := 3 ELSE ds[1] := kHome END
			END
		END;
		IF leg >= n THEN RETURN FALSE END;
		hour := hr[leg]; dest := ds[leg];
		RETURN TRUE
	END Leg;

	PROCEDURE Close* (kinds: SET);
	(** Закрыть виды мест (kWork, kSchool): житель, которому в день закрытия идти туда, остаётся дома.
		Идущие уже там возвращаются по распорядку. Звать между часами; во время Launch закрытие вступает
		в начале следующего часа (на границе мир затих: письма прошлого часа разобраны). *)
	BEGIN
		IF conducting THEN pendClosed := kinds * {kWork, kSchool}; hasPend := TRUE
		ELSE closed := kinds * {kWork, kSchool}
		END
	END Close;

	PROCEDURE Closing* (): SET;
	(** Пост: закрытые виды мест с учётом закрытия, ждущего границы часа (Launch). *)
	BEGIN
		IF hasPend THEN RETURN pendClosed ELSE RETURN closed END
	END Closing;

	PROCEDURE Key (i: INTEGER): LONGINT;
	BEGIN
		RETURN LONG(gen) * base + i
	END Key;

	(* --- письма --------------------------------------------------------------------- *)

	PROCEDURE Send (kind: VG.Kind; i: INTEGER; IN m: ActorV.Msg);
		VAR id: VG.Id;
	BEGIN
		VG.IdOf(kind, LONG(gen) * base + i, id);
		INC(sent);
		IF ~VG.Tell(id, m) THEN INC(refused) END
	END Send;

	PROCEDURE SendTrans (who, from, to, t: INTEGER);
		VAR m: Trans;
	BEGIN
		m.from := from; m.to := to; m.t := t; m.pad := 0;
		IF mapMode THEN Send(districts, Map.pdist[who], m) ELSE Send(districts, who DIV pd, m) END
	END SendTrans;

	PROCEDURE Show (who, st, loc: INTEGER);
	BEGIN
		shownState[who] := st; shownDist[who] := DistOf(loc)
	END Show;

	(* --- житель --------------------------------------------------------------------- *)

	PROCEDURE Schedule (VAR s: Person; IN self: VG.Id; who, t: INTEGER);
	(* Следующая нога — напоминанием. *)
		VAR h, k, tries: INTEGER;
	BEGIN
		tries := 0;
		LOOP
			IF Leg(s.cls, who, s.day, s.leg, h, k) THEN
				IF ~(mutNoReminder IN mutations) THEN
					IF ~VR.Register(self, noMove, s.day * 24 + h - t, 0) THEN INC(regFailed) END
				END;
				EXIT
			END;
			INC(s.day); s.leg := 0; INC(tries);
			IF tries > 8 THEN EXIT END
		END
	END Schedule;

	PROCEDURE Born (VAR s: Person; IN self: VG.Id);
		VAR who: INTEGER; a: Arrive;
	BEGIN
		who := SHORT(self.key MOD base);
		s.born := 1; s.cls := Class(who); s.day := 0; s.leg := 0; s.since := 0;
		s.loc := PlaceCode(who, kHome);
		IF IsCase(who) THEN
			s.st := sI;
			IF ~VR.Register(self, noDisease, Infectious(who, 0), 0) THEN INC(regFailed) END
		ELSE s.st := sS
		END;
		a.who := who; a.st := s.st; Send(places, s.loc, a);
		SendTrans(who, -1, s.st, 0);
		Show(who, s.st, s.loc);
		Schedule(s, self, who, 0)
	END Born;

	PROCEDURE GoTo (VAR s: Person; who, loc: INTEGER);
		VAR l: Leave; a: Arrive;
	BEGIN
		IF loc = s.loc THEN RETURN END;
		l.who := who; l.pad := 0;
		IF ~(mutDropLeave IN mutations) THEN Send(places, s.loc, l) END;
		a.who := who; a.st := s.st; Send(places, loc, a);
		s.loc := loc;
		Show(who, s.st, loc)
	END GoTo;

	PROCEDURE Move (VAR s: Person; IN self: VG.Id; t: INTEGER);
		VAR who, h, k, loc: INTEGER;
	BEGIN
		who := SHORT(self.key MOD base);
		IF s.dest > 0 THEN GoTo(s, who, s.dest - 1); s.dest := 0 END;	(* прежняя поездка не кончилась к новой ноге: считать приехавшим *)
		IF Leg(s.cls, who, s.day, s.leg, h, k) THEN
			IF (k # kHome) & (k IN closed) THEN k := kHome END;
			loc := PlaceCode(who, k);
			IF (loc # s.loc) & (travel # NIL) & travel(who, s.loc, loc, t) THEN s.dest := loc + 1
			ELSE GoTo(s, who, loc)
			END;
			INC(s.leg)
		END;
		Schedule(s, self, who, t)
	END Move;

	PROCEDURE Become (VAR s: Person; IN self: VG.Id; who, st, t: INTEGER);
	(* Смена состояния: место и район узнают письмами. *)
		VAR c: Change;
	BEGIN
		SendTrans(who, s.st, st, t);
		s.st := st; s.since := t;
		c.who := who; c.st := st; Send(places, s.loc, c);
		shownState[who] := st
	END Become;

	PROCEDURE Progress (VAR s: Person; IN self: VG.Id; t: INTEGER);
	(* Срок болезни вышел: E -> I или I -> R. *)
		VAR who: INTEGER;
	BEGIN
		who := SHORT(self.key MOD base);
		IF s.st = sE THEN
			IF mutNoOnward IN mutations THEN Become(s, self, who, sR, t); RETURN END;
			Become(s, self, who, sI, t);
			IF ~VR.Register(self, noDisease, Infectious(who, t), 0) THEN INC(regFailed) END
		ELSIF s.st = sI THEN Become(s, self, who, sR, t)
		END
	END Progress;

	PROCEDURE Infected (VAR s: Person; IN self: VG.Id; t: INTEGER);
		VAR who: INTEGER;
	BEGIN
		IF s.st = sS THEN
			who := SHORT(self.key MOD base);
			Become(s, self, who, sE, t); INC(infections);
			IF ~VR.Register(self, noDisease, Latent(who, t), 0) THEN INC(regFailed) END
		END
	END Infected;

	PROCEDURE (VAR s: Person) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
	BEGIN
		WITH m: Begin DO
			IF s.born = 0 THEN Born(s, self) END
		| m: VR.Reminder DO
			IF m.no = noMove THEN Move(s, self, SHORT(VR.Now()))
			ELSIF m.no = noDisease THEN Progress(s, self, SHORT(VR.Now()))
			END
		| m: Infect DO
			Infected(s, self, m.t)
		| m: Done DO
			IF s.dest > 0 THEN GoTo(s, SHORT(self.key MOD base), s.dest - 1); s.dest := 0 END
		ELSE
		END
	END Handle;

	(* --- место ---------------------------------------------------------------------- *)

	PROCEDURE Find (VAR s: Place; who: INTEGER): INTEGER;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO s.n - 1 DO
			IF s.ents[i] DIV 4 = who THEN RETURN i END
		END;
		RETURN -1
	END Find;

	PROCEDURE Hot (VAR s: Place; IN self: VG.Id);
	(* Место с заразными — в список горячих (один раз). *)
	BEGIN
		IF (s.nInf > 0) & (s.listed = 0) THEN
			s.listed := 1;
			ASSERT(hotN < LEN(hotNext^), 71);
			hotNext[hotN] := SHORT(self.key MOD base); INC(hotN)
		END
	END Hot;

	PROCEDURE Expose (VAR s: Place; IN self: VG.Id; t: INTEGER);
	(* Час t: каждому восприимчивому — бросок по доле заразных. *)
		VAR i, p, k, who: INTEGER; m: Infect;
	BEGIN
		s.listed := 0;
		IF (s.nInf > 0) & (s.n > 0) THEN
			k := s.pkind;
			IF mutIgnorePlace IN mutations THEN k := kHome END;
			p := Prob(k, s.nInf, s.n);
			FOR i := 0 TO s.n - 1 DO
				IF s.ents[i] MOD 4 = sS THEN
					who := s.ents[i] DIV 4;
					IF Roll(who, t, 1) MOD 1000000 < p THEN
						m.t := t; m.pad := 0; Send(persons, who, m)
					END
				END
			END
		END;
		Hot(s, self)
	END Expose;

	PROCEDURE (VAR s: Place) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
		VAR i: INTEGER;
	BEGIN
		IF s.born = 0 THEN s.born := 1; s.pkind := KindOfCode(SHORT(self.key MOD base)) END;
		WITH m: Arrive DO
			ASSERT(s.n < cap, 70);	(* место вмещает cap жителей; привязка даёт не больше 24 *)
			s.ents[s.n] := m.who * 4 + m.st; INC(s.n);
			IF m.st = sI THEN INC(s.nInf) END;
			INC(arrivals[s.pkind]);
			Hot(s, self)
		| m: Leave DO
			i := Find(s, m.who);
			IF i < 0 THEN INC(stray)
			ELSE
				IF s.ents[i] MOD 4 = sI THEN DEC(s.nInf) END;
				s.ents[i] := s.ents[s.n - 1]; DEC(s.n)
			END
		| m: Change DO
			i := Find(s, m.who);
			IF i < 0 THEN INC(stray)
			ELSE
				IF s.ents[i] MOD 4 = sI THEN DEC(s.nInf) END;
				IF m.st = sI THEN INC(s.nInf) END;
				s.ents[i] := m.who * 4 + m.st;
				Hot(s, self)
			END
		| m: Hour DO
			Expose(s, self, m.t)
		ELSE
		END
	END Handle;

	(* --- район и приёмник ------------------------------------------------------------- *)

	PROCEDURE (VAR s: District) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
		VAR ok: BOOLEAN; n: INTEGER;
	BEGIN
		IF s.born = 0 THEN s.born := 1; VW.Init(s.w, 24, 24) END;	(* окно — сутки встык: время в часах *)
		WITH m: Trans DO
			IF m.from >= 0 THEN DEC(s.cnt[m.from]) END;
			INC(s.cnt[m.to]);
			IF (m.from = sS) & (m.to = sE) THEN
				ok := VW.Add(s.w, m.t, 1); ok := VW.Arm(s.w, self, noWindow)
			END
		| m: VR.Reminder DO
			n := VW.Due(s.w, self, reportId, noWindow)
		ELSE
		END
	END Handle;

	PROCEDURE (VAR s: Report) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
		VAR day, d: INTEGER;
	BEGIN
		WITH m: VW.Result DO
			day := SHORT(m.end DIV 24) - 1; d := SHORT(m.key MOD base);
			IF (day >= 0) & (day < days) THEN INC(daily[day * nd + d], SHORT(m.count)) END;
			INC(s.got)
		ELSE
		END
	END Handle;

	(* --- часы мира ---------------------------------------------------------------------- *)

	PROCEDURE (c: Hours) Now (): LONGINT;
	BEGIN
		RETURN c.t
	END Now;

	PROCEDURE Settle (): INTEGER;
	(* Разобрать все письма. *)
		VAR n, k: INTEGER;
	BEGIN
		n := 0;
		WHILE ActorV.Ready() > 0 DO k := ActorV.Run(-1); INC(n, k) END;
		RETURN n
	END Settle;

	PROCEDURE (VAR v: Sum) Do (IN self: ActorV.Ref; VAR st: ActorV.State);
	BEGIN
		WITH st: District DO
			INC(sumS, st.cnt[sS]); INC(sumE, st.cnt[sE]); INC(sumI, st.cnt[sI]); INC(sumR, st.cnt[sR])
		ELSE
		END
	END Do;

	PROCEDURE Counts* (OUT s, e, i, r: INTEGER);
	(** Жителей в состояниях S, E, I, R по счётчикам районов (письма разобраны). *)
		VAR d: INTEGER; v: Sum; id: VG.Id;
	BEGIN
		sumS := 0; sumE := 0; sumI := 0; sumR := 0;
		FOR d := 0 TO nd - 1 DO
			VG.IdOf(districts, Key(d), id);
			IF VG.With(id, v) THEN END
		END;
		s := sumS; e := sumE; i := sumI; r := sumR
	END Counts;

	PROCEDURE (VAR v: One) Do (IN self: ActorV.Ref; VAR st: ActorV.State);
	BEGIN
		WITH st: District DO
			sumS := st.cnt[sS]; sumE := st.cnt[sE]; sumI := st.cnt[sI]; sumR := st.cnt[sR]
		ELSE
		END
	END Do;

	PROCEDURE DistCounts* (d: INTEGER; OUT s, e, i, r: INTEGER);
	(** Жителей района d в состояниях S, E, I, R (счётчик района). Пред: 0 <= d < районов. *)
		VAR v: One; id: VG.Id;
	BEGIN
		sumS := 0; sumE := 0; sumI := 0; sumR := 0;
		VG.IdOf(districts, Key(d), id);
		IF VG.With(id, v) THEN END;
		s := sumS; e := sumE; i := sumI; r := sumR
	END DistCounts;

	PROCEDURE Exposure (t: INTEGER);
	(* Фаза 2: места с заразными получают Hour. *)
		VAR i, n: INTEGER; m: Hour; tmp: Ints;
	BEGIN
		tmp := hotCur; hotCur := hotNext; hotNext := tmp;
		n := hotN; hotN := 0;
		m.t := t; m.pad := 0;
		FOR i := 0 TO n - 1 DO
			Send(places, hotCur[i], m);
			IF i MOD 4096 = 4095 THEN INC(delivered, Settle()) END
		END
	END Exposure;

	PROCEDURE Tidy;
	(* Раз в сутки: хранилище напоминаний бросает места при росте записей корзин и при удалении, мусор
	   растёт; сжатие, когда мусора больше живых записей (но не меньше 8 МБ), — работа, пропорциональная мусору. *)
		VAR ok: BOOLEAN;
	BEGIN
		IF (remStore.garbage > remStore.bytes) & (remStore.garbage > 800000H) THEN
			ok := remStore.Compact(); INC(compactions)
		END
	END Tidy;

	PROCEDURE BeginHour* (t: INTEGER);
	(** Первая половина часа t (Hour1 без итога): часы на t, в час 0 жители получают Begin, ActorVRemind.Fire будит
		жителей, чьи ноги и сроки болезни настали, письма разобраны. Между BeginHour и EndHour внешний мир (ObxTrafficCity)
		ведёт поездки: Travel, затем Arrived. Пред: t = now + 1; блокирующий режим (Launch не идёт). **)
		VAR i, n: INTEGER; b: Begin;
	BEGIN
		ASSERT(~conducting, 20);
		clock.t := t; now := t;
		IF t = 0 THEN
			b.a := 0; b.b := 0;
			FOR i := 0 TO pop - 1 DO
				Send(persons, i, b);
				IF i MOD 4096 = 4095 THEN INC(delivered, Settle()) END
			END
		END;
		n := VR.Fire(-1); INC(delivered, Settle())
	END BeginHour;

	PROCEDURE Arrived* (who: INTEGER);
	(** Поездка жителя who кончилась: ему идёт Done, он приходит в место назначения. Разобрать — Deliver. **)
		VAR d: Done;
	BEGIN
		d.a := 0; d.b := 0; Send(persons, who, d)
	END Arrived;

	PROCEDURE Deliver* (): INTEGER;
	(** Разобрать все письма. Возвращает число разобранных. **)
		VAR n: INTEGER;
	BEGIN
		n := Settle(); INC(delivered, n); RETURN n
	END Deliver;

	PROCEDURE EndHour* (t: INTEGER);
	(** Вторая половина часа t: заражения в местах, выгрузка простоявших жителей, счётчики и ряды. **)
		VAR n, s, e, ii, r: INTEGER;
	BEGIN
		Exposure(t); INC(delivered, Settle());
		IF idle > 0 THEN n := VG.Tick(persons, -1) END;
		Counts(s, e, ii, r);
		serS[t] := s; serE[t] := e; serI[t] := ii; serR[t] := r;
		IF t MOD 24 = 23 THEN Tidy END
	END EndHour;

	PROCEDURE Hour1 (t: INTEGER);
	(* Один модельный час. *)
	BEGIN
		BeginHour(t); EndHour(t)
	END Hour1;


	(* --- часы письмами (Launch) -------------------------------------------------------- *)

	PROCEDURE Resume;
	(* Дирижёр — следующее письмо (из главного цикла, не из обработчика). *)
		VAR b: Beat; ok: BOOLEAN;
	BEGIN
		b.pad := 0; b.pad2 := 0; ok := ActorV.Tell(conductor, b)
	END Resume;

	PROCEDURE FireWork;
	(* Работа главного цикла (Services.Post): ActorVRemind.Fire звать можно только вне обработчика. *)
		VAR n: INTEGER;
	BEGIN
		IF postedGen # runGen THEN RETURN END;	(* мир сменили (Init) *)
		n := VR.Fire(-1); cPhase := 3; Resume
	END FireWork;

	PROCEDURE EndWork;
	(* Итог часа — там же, где Hour1: выгрузка, счётчики районов, ряды, уборка хранилища. *)
		VAR n, s, e, ii, r: INTEGER;
	BEGIN
		IF postedGen # runGen THEN RETURN END;
		IF idle > 0 THEN n := VG.Tick(persons, -1) END;
		Counts(s, e, ii, r);
		serS[now] := s; serE[now] := e; serI[now] := ii; serR[now] := r;
		IF now MOD 24 = 23 THEN Tidy END;
		cPhase := 0; Resume
	END EndWork;

	PROCEDURE Piece (): INTEGER;
	(* Следующий кусок часа — те же фазы, что у Hour1, но послать письма и уйти: разбор писем — дело
	   исполнителя, дирижёр ждёт, пока мир затихнет (Receive); то, что звать можно только вне обработчика
	   (Fire, Tick), — работа Services.Post, после неё дирижёру приходит письмо. Пост: finished — мир дошёл
	   до launchLimit; more — письмо себе; parked — продолжит работа Post. *)
		CONST chunk = 4096;
		VAR i, n: INTEGER; b: Begin; m: Hour; tmp: Ints;
	BEGIN
		CASE cPhase OF
		| 0:	(* начало часа *)
			IF now + 1 > launchLimit THEN RETURN finished END;
			IF hasPend THEN closed := pendClosed; hasPend := FALSE END;
			clock.t := now + 1; now := now + 1;
			cI := 0; IF now = 0 THEN cPhase := 1 ELSE cPhase := 2 END
		| 1:	(* житель получает Begin (только час 0) *)
			b.a := 0; b.b := 0; n := cI + chunk; IF n > pop THEN n := pop END;
			FOR i := cI TO n - 1 DO Send(persons, i, b) END;
			cI := n; IF n >= pop THEN cPhase := 2 END
		| 2:	(* напоминания *)
			postedGen := runGen; Services.Post(FireWork); RETURN parked
		| 3:	(* места с заразными: очередь часа *)
			tmp := hotCur; hotCur := hotNext; hotNext := tmp;
			cN := hotN; hotN := 0; cI := 0; cPhase := 4
		| 4:	(* Hour местам *)
			m.t := now; m.pad := 0; n := cI + chunk; IF n > cN THEN n := cN END;
			FOR i := cI TO n - 1 DO Send(places, hotCur[i], m) END;
			cI := n; IF n >= cN THEN cPhase := 5 END
		| 5:	(* итог часа *)
			postedGen := runGen; Services.Post(EndWork); RETURN parked
		END;
		RETURN more
	END Piece;

	PROCEDURE (VAR c: Conductor) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR ok: BOOLEAN; p: INTEGER;
	BEGIN
		WITH m: Beat DO
			(* Остальные акторы с письмами идут раньше дирижёра: он снова в хвосте очереди, пока мир не затих. *)
			IF ActorV.Ready() > 0 THEN ok := ActorV.Tell(self, m)
			ELSIF cPhase = stopPhase THEN conducting := FALSE
			ELSE
				p := Piece();
				IF p = more THEN ok := ActorV.Tell(self, m)
				ELSIF p = finished THEN conducting := FALSE
				END
			END
		ELSE
		END
	END Receive;

	PROCEDURE LaunchStop (limit, stop: INTEGER);
	(** Как Run, но часы идут письмами дирижёра в исполнителе ActorV (Attach или Run вызывающего), без
		вложенного ActorV.Run: можно звать из Receive и из окна, где разбор писем делает главный цикл.
		Возвращает сразу; Idle — когда мир дошёл до часа limit. Повторный вызов поднимает limit.
		Fire и Tick напоминаний и выгрузки звать нельзя из обработчика: эти куски идут работой Services.Post
		(главный цикл, вне Run). Пред: мир создан Init — 20; limit < days * 24 — 21; блокирующий Run не звать,
		пока не Idle — 22. *)
		VAR b: Beat; c: Conductor; r: INTEGER; ok: BOOLEAN; none: ActorV.Ref;
	BEGIN
		ASSERT((now >= -1) & (clock # NIL), 20); ASSERT(limit < days * 24, 21);
		stopPhase := stop;
		IF limit > launchLimit THEN launchLimit := limit END;
		IF ~conducting THEN
			IF conductors = NIL THEN
				ActorV.RegisterKind(c, conductors, r); ASSERT(r = ActorV.ok, 22); ActorV.RegisterMsg(b, r); ASSERT(r = ActorV.ok, 22)
			END;
			IF ~ActorV.Alive(conductor) THEN ActorV.Clear(none); ok := ActorV.Spawn(conductors, none, conductor); ASSERT(ok, 22) END;
			conducting := TRUE; b.pad := 0; b.pad2 := 0; ok := ActorV.Tell(conductor, b)
		END
	END LaunchStop;

	PROCEDURE Launch* (limit: INTEGER);
	(** Как Run, но часы идут письмами дирижёра в исполнителе ActorV (Attach или Run вызывающего), без
		вложенного ActorV.Run: можно звать из Receive и из окна, где разбор писем делает главный цикл.
		Возвращает сразу; Idle — когда мир дошёл до часа limit. Повторный вызов поднимает limit.
		Fire и Tick напоминаний и выгрузки звать нельзя из обработчика: эти куски идут работой Services.Post
		(главный цикл, вне Run). Пред: мир создан Init — 20; limit < days * 24 — 21; блокирующий Run не звать,
		пока не Idle — 22. *)
	BEGIN
		LaunchStop(limit, -1)
	END Launch;

	PROCEDURE StartHour* (t: INTEGER);
	(** Первая половина часа t письмами (BeginHour без вложенного ActorV.Run: из обработчика и из окна): часы на t, Fire будит жителей,
		дирижёр встаёт в середине часа (Busy = FALSE) — дальше внешний мир ведёт поездки, затем FinishHour. Пред: t = now + 1; Busy = FALSE. **)
	BEGIN
		ASSERT(~conducting, 20); ASSERT(t = now + 1, 21);
		LaunchStop(t, 3)
	END StartHour;

	PROCEDURE FinishHour*;
	(** Вторая половина часа письмами (EndHour: заражения в местах, выгрузка простоявших, счётчики, ряды). Пред: StartHour дошёл до середины
		часа или блокирующий BeginHour, Busy = FALSE — 20. **)
	BEGIN
		ASSERT(~conducting & (now >= 0), 20);
		cPhase := 3;	(* середина часа: после StartHour или блокирующего BeginHour *)
		LaunchStop(now, 0)
	END FinishHour;

	PROCEDURE Busy* (): BOOLEAN;
	(** Пост: дирижёр ещё работает над StartHour, FinishHour или Launch. *)
	BEGIN
		RETURN conducting
	END Busy;

	PROCEDURE Idle* (): BOOLEAN;
	(** Пост: Launch не идёт (мир стоит на границе часа). *)
	BEGIN
		RETURN ~conducting
	END Idle;

	PROCEDURE Run* (limit: INTEGER): INTEGER;
	(** Мир идёт часами до часа limit включительно (мир не начат — с часа 0; limit < текущего часа — ничего).
		Пред: мир создан Init; 0 <= limit < days * 24 — 20; Launch не идёт — 21. Пост: писем разобрано. *)
		VAR t: INTEGER; d0: LONGINT;
	BEGIN
		ASSERT((limit >= 0) & (limit < days * 24), 20); ASSERT(~conducting, 21);
		d0 := delivered;
		FOR t := now + 1 TO limit DO Hour1(t) END;
		RETURN SHORT(delivered - d0)
	END Run;

	(* --- создание ------------------------------------------------------------------------- *)

	PROCEDURE Gcd (a, b: INTEGER): INTEGER;
		VAR t: INTEGER;
	BEGIN
		WHILE b # 0 DO t := a MOD b; a := b; b := t END;
		RETURN a
	END Gcd;

	PROCEDURE Coprime (k: INTEGER): INTEGER;
	(* Множитель перестановки номеров в районе: взаимно простой с pd, по зерну; от 5 до pd - 5. *)
		VAR m, a: INTEGER;
	BEGIN
		a := 0;
		REPEAT
			m := 5 + Roll(k, a, 91) MOD (pd - 9); INC(a)
		UNTIL Gcd(m, pd) = 1;
		RETURN m
	END Coprime;

	PROCEDURE SetStore* (st: VG.Store);
	(** Хранилище снимков жителей — до первого Init (позже вид уже зарегистрирован). Не задано — MemStore.
		Пред: st # NIL — 20; вид person ещё не зарегистрирован — 21. *)
	BEGIN
		ASSERT(st # NIL, 20); ASSERT(persons = NIL, 21);
		store := st
	END SetStore;

	PROCEDURE Open (caseCount, idleTicks, dayCount: INTEGER; OUT res: INTEGER);
	(* Общая часть Init и InitMap: массивы мира, виды акторов, часы и хранилище напоминаний. *)
		VAR m: Begin; n: Nop; inf: Infect; ar: Arrive; lv: Leave; ch: Change; hr: Hour; tr: Trans; dn: Done; r: INTEGER; ok0: BOOLEAN;
	BEGIN
		res := VG.ok;
		INC(gen);
		cases := caseCount; idle := idleTicks; days := dayCount; now := -1;
		closed := {}; hasPend := FALSE; conducting := FALSE; launchLimit := -1; cPhase := 0; stopPhase := -1; INC(runGen);
		IF ActorV.Alive(conductor) THEN ok0 := ActorV.Stop(conductor) END;	(* дирижёр прежнего мира *)
		NEW(hotA, nplaces + hotSlack); NEW(hotB, nplaces + hotSlack);
		hotCur := hotA; hotNext := hotB; hotN := 0;
		NEW(shownState, pop); NEW(shownDist, pop);
		NEW(serS, days * 24); NEW(serE, days * 24); NEW(serI, days * 24); NEW(serR, days * 24);
		NEW(daily, days * nd);
		compactions := 0; sent := 0; refused := 0; delivered := 0; stray := 0; regFailed := 0; infections := 0;
		FOR r := 0 TO 3 DO arrivals[r] := 0 END;
		IF persons = NIL THEN
			IF store = NIL THEN store := VG.NewMemStore() END;
			VG.RegisterKind("person", sample, noTemp, store, persons, res);
			IF res # VG.ok THEN RETURN END;
			VG.RegisterKind("place", samplePl, noTemp, NIL, places, res);
			IF res # VG.ok THEN RETURN END;
			VG.RegisterKind("district", sampleD, noTemp, NIL, districts, res);
			IF res # VG.ok THEN RETURN END;
			VG.RegisterKind("report", sampleR, noTemp, NIL, reports, res);
			IF res # VG.ok THEN RETURN END;
			ActorV.RegisterMsg(m, r); ActorV.RegisterMsg(n, r); ActorV.RegisterMsg(inf, r);
			ActorV.RegisterMsg(ar, r); ActorV.RegisterMsg(lv, r); ActorV.RegisterMsg(ch, r);
			ActorV.RegisterMsg(hr, r); ActorV.RegisterMsg(tr, r); ActorV.RegisterMsg(dn, r)
		END;
		VG.SetIdle(persons, idleTicks);
		IF clock = NIL THEN NEW(clock) END;
		clock.t := 0;
		remStore := VG.NewMemStore();
		VR.SetWheel(1, 3); VR.Open(remStore, clock);
		VG.IdOf(reports, LONG(gen) * base + 1, reportId)
	END Open;

	PROCEDURE Init* (sideN, perDistrict, sd, caseCount, idleTicks, dayCount: INTEGER; OUT res: INTEGER);
	(** Новый мир: sideN x sideN районов, perDistrict жителей в каждом, зерно sd, около caseCount заразных
		в начале в одном районе (не больше жителей района), житель без писем idleTicks часов выгружается (0 — не выгружается), ряды на dayCount
		суток. Жители и места появляются с первым письмом. Прежний мир остаётся в памяти узла.
		Пред: 2 <= sideN <= maxSide — 20; perDistrict кратно 24, 24 <= perDistrict <= maxPd — 21;
		sideN * sideN * perDistrict < 2^24 — 22; 1 <= caseCount — 23; 1 <= dayCount <= maxDays — 24.
		Пост: res = ActorVGrain.ok или отказ RegisterKind. *)
	BEGIN
		ASSERT((sideN >= 2) & (sideN <= maxSide), 20);
		ASSERT((perDistrict MOD group = 0) & (perDistrict >= group) & (perDistrict <= maxPd), 21);
		ASSERT(sideN * sideN * perDistrict < 1000000H, 22);
		ASSERT(caseCount >= 1, 23); ASSERT((dayCount >= 1) & (dayCount <= maxDays), 24);
		mapMode := FALSE;
		side := sideN; nd := sideN * sideN; pd := perDistrict; pop := nd * pd; seed := sd;
		groups := pd DIV 3; stride := nd * groups; nplaces := stride * 4;
		mulW := Coprime(1); mulS := Coprime(2); mulP := Coprime(3);
		addW := Roll(1, 0, 92) MOD pd; addS := Roll(2, 0, 92) MOD pd; addP := Roll(3, 0, 92) MOD pd;
		beta[kHome] := 24000; beta[kWork] := 150000; beta[kSchool] := 270000; beta[kShop] := 200000;
		r0Model := 0;
		Open(caseCount, idleTicks, dayCount, res)
	END Init;

	(* --- режим «карта» ------------------------------------------------------------------ *)

	PROCEDURE NextMove (VAR day, leg: INTEGER; cls, who: INTEGER): INTEGER;
	(* Час следующей ноги: день и номер ноги переходят, если в дне ног не осталось; -1 — нет. *)
		VAR h, k, tries: INTEGER;
	BEGIN
		tries := 0;
		LOOP
			IF Leg(cls, who, day, leg, h, k) THEN RETURN day * 24 + h END;
			INC(day); leg := 0; INC(tries);
			IF tries > 8 THEN RETURN -1 END
		END
	END NextMove;

	PROCEDURE Calibrate (r0Milli, shHome, shWork, shSchool: INTEGER);
	(* Бета по виду места так, чтобы R0 модели был r0Milli (тысячные), а вид места давал заданную долю.
		Один заразный в полностью восприимчивом городе заражает за час в единице из n присутствующих
		(n - 1) * beta / n человек; суммируем (n - 1) / n по часам недели распорядка (все жители ходят
		по распорядку), по всем жителям, по виду места; на срок заразности (в среднем infMean часов)
		выходит R_k = beta_k * W_k * infMean / horizon, где W_k — сумма по неделе (n - 1) / n, усреднённая
		по жителям. beta_k = доля_k * R0 / (W_k * infMean / horizon). Целая арифметика. *)
		CONST infMean = 96;
		VAR t, i, k, h, u, n: INTEGER; den: LONGINT; day, leg, mv, loc: Ints; cnt: Ints; sum: ARRAY 4 OF LONGINT;
			w: ARRAY 4 OF LONGINT; r: LONGINT; sh: ARRAY 4 OF INTEGER;
	BEGIN
		NEW(day, pop); NEW(leg, pop); NEW(mv, pop); NEW(loc, pop); NEW(cnt, nplaces);
		FOR i := 0 TO pop - 1 DO loc[i] := Map.homeU[i]; mv[i] := NextMove(day[i], leg[i], Class(i), i) END;
		FOR k := 0 TO 3 DO sum[k] := 0 END;
		FOR t := 0 TO horizon - 1 DO
			FOR i := 0 TO pop - 1 DO
				IF mv[i] = t THEN
					IF Leg(Class(i), i, day[i], leg[i], h, k) THEN loc[i] := PlaceCode(i, k); INC(leg[i]) END;
					mv[i] := NextMove(day[i], leg[i], Class(i), i)
				END
			END;
			FOR u := 0 TO nplaces - 1 DO cnt[u] := 0 END;
			FOR i := 0 TO pop - 1 DO INC(cnt[loc[i]]) END;
			FOR i := 0 TO pop - 1 DO
				u := loc[i]; n := cnt[u];
				sum[Map.ukind[u]] := sum[Map.ukind[u]] + LONG(n - 1) * 1048576 DIV n
			END
		END;
		den := LONG(1000) * 1048576 * horizon;
		sh[kHome] := shHome; sh[kWork] := shWork; sh[kSchool] := shSchool; sh[kShop] := 1000 - shHome - shWork - shSchool;
		r := 0;
		FOR k := 0 TO 3 DO
			w[k] := MAX(sum[k] DIV pop, LONG(1));	(* на жителя за неделю, в долях 2^-20 *)
			beta[k] := SHORT(MIN(LONG(1000000), LONG(sh[k]) * r0Milli * 1048576 * horizon DIV (w[k] * infMean)));
			r := r + LONG(beta[k]) * w[k] * infMean DIV den
		END;
		r0Model := SHORT(r);
		FOR k := 0 TO 3 DO
			contactShare[k] := SHORT(LONG(beta[k]) * w[k] * infMean DIV den * 1000 DIV MAX(r, LONG(1)))
		END
	END Calibrate;

	PROCEDURE InitMap* (sd, idleTicks, dayCount, r0Milli, shHome, shWork, shSchool: INTEGER; OUT res: INTEGER);
	(** Новый мир на карте: устройство уже построено ObxCityMap.Load, Crop, Build с тем же зерном sd.
		Жители, дома, работы, школы и магазины — из ObxCityMap; районы — ячейки сетки карты, нумерация
		по строкам с юга (side — число районов в строке). Ряды на dayCount суток. Бета по видам мест
		подобраны так, что R0 модели равен r0Milli тысячным (Calibrate), а доли R0 по виду места —
		shHome, shWork, shSchool и остаток на магазин, тысячные. Заражение, скрытый срок 24..48 и срок
		заразности 72..120 часов — как у гриппа (страница примера).
		Пред: Build выполнен (ObxCityMap.pop > 0); 1 <= dayCount <= maxDays — 24; 500 <= r0Milli <= 4000 — 25;
		доли неотрицательны и их сумма не больше 1000 — 26. Пост: res = ActorVGrain.ok или отказ RegisterKind. *)
	BEGIN
		ASSERT(Map.pop > 0, 20);
		ASSERT((dayCount >= 1) & (dayCount <= maxDays), 24);
		ASSERT((r0Milli >= 500) & (r0Milli <= 4000), 25);
		ASSERT((shHome >= 0) & (shWork >= 0) & (shSchool >= 0) & (shHome + shWork + shSchool <= 1000), 26);
		mapMode := TRUE;
		side := Map.gridW; nd := Map.nd; pd := 0; pop := Map.pop; seed := sd;
		groups := 0; stride := 0; nplaces := Map.nu;
		closed := {};
		Calibrate(r0Milli, shHome, shWork, shSchool);
		Open(1, idleTicks, dayCount, res)
	END InitMap;

	PROCEDURE OpenMap* (IN path: ARRAY OF CHAR; sd, cases, seedAt, idleTicks, dayCount: INTEGER; OUT res: INTEGER);
	(** Город по файлу карты: Load, Build и InitMap с параметрами по умолчанию (районы 1 км, ячейки гравитации
		500 м, R0 defR0, доли defHome, defWork, defSchool). cases заразных в начале: seedAt = -1 — по всему городу,
		-2 — в самом населённом районе, иначе номер района. Пост: res = 0 (ActorVGrain.ok) — мир создан;
		ObxCityMap.noFile, badFile, noKind — карта не загрузилась или в ней нет жилых зданий, работ, школ или магазинов. *)
	BEGIN
		Map.Load(path, res);
		IF res # Map.ok THEN RETURN END;
		Map.Build(sd, Map.defGrid, Map.defCell, Map.defWorkShare, Map.defSchoolShare, Map.defGravA, cases, seedAt, res);
		IF res # Map.ok THEN RETURN END;
		InitMap(sd, idleTicks, dayCount, defR0, defHome, defWork, defSchool, res)
	END OpenMap;

	(* --- сверка --------------------------------------------------------------------------- *)

	PROCEDURE (VAR v: Look) Do (IN self: ActorV.Ref; VAR st: ActorV.State);
		VAR u: LONGINT;
	BEGIN
		WITH st: Person DO
			INC(auCnt[st.st]);
			u := (((st.st * 40503 + st.since) * 69069 + st.loc) * 1013904223 + st.day) * 16807 + st.leg * 31 + st.cls;
			INC(auHash, u);
			IF st.loc < LEN(expN^) THEN
				INC(expN[st.loc]); IF st.st = sI THEN INC(expI[st.loc]) END
			END
		ELSE
		END
	END Do;

	PROCEDURE (VAR v: Peeker) Do (IN self: ActorV.Ref; VAR st: ActorV.State);
	BEGIN
		WITH st: Person DO
			v.st := st.st; v.since := st.since; v.loc := st.loc; v.day := st.day; v.leg := st.leg
		ELSE
		END
	END Do;

	PROCEDURE Peek* (who: INTEGER; OUT st, since, loc, day, leg: INTEGER): BOOLEAN;
	(** Состояние поднятого жителя who: состояние, час его начала, место, день и номер следующей ноги.
		FALSE — житель выгружен или не создан. *)
		VAR v: Peeker; id: VG.Id; ok: BOOLEAN;
	BEGIN
		v.st := -1; v.since := 0; v.loc := 0; v.day := 0; v.leg := 0;
		VG.IdOf(persons, Key(who), id);
		ok := VG.With(id, v);
		st := v.st; since := v.since; loc := v.loc; day := v.day; leg := v.leg;
		RETURN ok
	END Peek;

	PROCEDURE (VAR v: LookPlace) Do (IN self: ActorV.Ref; VAR st: ActorV.State);
	BEGIN
		WITH st: Place DO
			INC(auPresent, st.n);
			IF (st.n # expN[v.code]) OR (st.nInf # expI[v.code]) THEN INC(auBad) END
		ELSE
		END
	END Do;

	PROCEDURE Audit* (OUT total: INTEGER; VAR byState: ARRAY OF INTEGER; OUT hash: LONGINT;
			OUT atPlaces, badPlaces: INTEGER);
	(** Сверка всех жителей и мест; выгруженных жителей сначала поднимает (письмо без действия) —
		звать между часами. Хеш — сумма по жителям состояния, часа его начала, места и места в
		распорядке (номер хранится не в состоянии, поэтому хеш не зависит от нумерации ячеек).
		Пост: total — жителей; byState[s] — в состоянии s; atPlaces — присутствующих по местам;
		badPlaces — мест, где число присутствующих или заразных не равно числу жителей с таким
		местом (и таких мест, где актора нет). *)
		VAR i, c: INTEGER; v: Look; vp: LookPlace; id: VG.Id; nop: Nop; n: INTEGER;
	BEGIN
		nop.a := 0; nop.b := 0;
		FOR i := 0 TO pop - 1 DO
			VG.IdOf(persons, Key(i), id);
			IF ~VG.Active(id) THEN Send(persons, i, nop) END
		END;
		n := Settle();
		NEW(expN, nplaces); NEW(expI, nplaces);
		auHash := 0; auPresent := 0; auBad := 0;
		FOR i := 0 TO 3 DO auCnt[i] := 0 END;
		FOR i := 0 TO pop - 1 DO
			VG.IdOf(persons, Key(i), id);
			IF VG.With(id, v) THEN END
		END;
		FOR c := 0 TO nplaces - 1 DO
			VG.IdOf(places, Key(c), id); vp.code := c;
			IF VG.With(id, vp) THEN
			ELSIF expN[c] > 0 THEN INC(auBad)
			END
		END;
		total := 0;
		FOR i := 0 TO 3 DO total := total + auCnt[i]; IF i < LEN(byState) THEN byState[i] := auCnt[i] END END;
		hash := auHash; atPlaces := auPresent; badPlaces := auBad
	END Audit;

	(* --- пример --------------------------------------------------------------------------- *)

	PROCEDURE Say (IN s: ARRAY OF CHAR; n: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Console.WriteStr(s); Strings.IntToString(n, d); Console.WriteStr(d)
	END Say;

	PROCEDURE Line (day: INTEGER);
		VAR s, e, i, r: INTEGER;
	BEGIN
		Counts(s, e, i, r);
		Say("сутки ", day); Say(": S ", s); Say(" E ", e); Say(" I ", i); Say(" R ", r); Console.WriteLn
	END Line;

	PROCEDURE Epidemic (closeDay: INTEGER; table: BOOLEAN);
	(* Сто суток города 4 x 4 районов по 144 жителя; с суток closeDay школы и работы закрыты (меньше 0 — нет). *)
		VAR res, n, d, peak, peakDay, s, e, i, r: INTEGER;
	BEGIN
		Init(4, 144, 3, 6, 2, 100, res); ASSERT(res = VG.ok, 100);
		peak := 0; peakDay := 0;
		FOR d := 0 TO 99 DO
			IF d = closeDay THEN Close({kSchool, kWork}) END;
			n := Run(d * 24 + 23);
			Counts(s, e, i, r);
			IF i > peak THEN peak := i; peakDay := d END;
			IF table & (d MOD 10 = 9) THEN Line(d + 1) END
		END;
		Say("наибольшее число заразных: ", peak); Say(" на сутках ", peakDay + 1); Say(", переболело ", r); Console.WriteLn
	END Epidemic;

	PROCEDURE Do*;
	BEGIN
		Say("жителей: ", 4 * 4 * 144); Console.WriteLn;
		Epidemic(-1, TRUE);
		Say("писем: ", sent); Say(", отказов: ", refused); Console.WriteLn;
		Say("выгрузок жителей: ", persons.passivations); Say(", подъёмов: ", persons.loads); Console.WriteLn;
		Console.WriteStr("школы и работы закрыты с 15 суток"); Console.WriteLn;
		Epidemic(15, FALSE)
	END Do;

BEGIN
	now := -1; gen := 0; closed := {}
END ObxCity.
```

Запуск в компоненте:

```
   ObxCity.Do
```

или в консоли:

```
echo 'ObxCity.Do' | tools/run64.sh
```

Окно с живой картинкой — модуль `ObxCityView` ([исходник](../../Mod64Active/CityView.cp)): `ObxCityView.Start`
открывает город 8 x 8 районов, раз в кадр окно рисует карту и кривую; `ObxCityView.CloseSchools` и
`ObxCityView.CloseWork` закрывают школы и работы (жители остаются дома), `ObxCityView.OpenAll`
открывает всё, `ObxCityView.Stop` останавливает счёт. Без экрана кадры пишет `tools/city-snap.sh`
(PPM и PNG), окно проверяет `tools/test-city-gui.sh`.

В журнале появится:

```
жителей: 2304
сутки 10: S 2178 E 52 I 50 R 24
сутки 20: S 1746 E 135 I 228 R 195
сутки 30: S 828 E 268 I 467 R 741
сутки 40: S 262 E 58 I 286 R 1698
сутки 50: S 188 E 7 I 35 R 2074
сутки 60: S 184 E 0 I 2 R 2118
сутки 70: S 183 E 0 I 0 R 2121
сутки 80: S 183 E 0 I 0 R 2121
сутки 90: S 183 E 0 I 0 R 2121
сутки 100: S 183 E 0 I 0 R 2121
наибольшее число заразных: 495 на сутках 34, переболело 2121
писем: 981982, отказов: 0
выгрузок жителей: 303393, подъёмов: 301089
школы и работы закрыты с 15 суток
наибольшее число заразных: 159 на сутках 19, переболело 854
```

## Что произошло

`Init(4, 144, 3, 6, 2, 100, res)` создаёт город 4 x 4 района по 144 жителя (2304), зерно 3, шесть
заражённых в одном районе, выгрузка жителей после двух простоявших часов, сто суток ряда. Акторов ещё
нет: место, район и житель рождаются первым письмом, и состояние жителя вычисляется по номеру и
зерну: класс, дом, работа или школа и магазин. Привязка задана формулой
без таблиц: дом — трое подряд; работа, школа и магазин — перестановка номеров в районе, и подгруппа из
12 жителей идёт в тот же район или в один из восьми соседних по тору, место принимает две подгруппы из
разных районов. Поэтому заражение переходит из района в район и от района вспышки идёт волна.

`Epidemic` гонит модель по суткам: `Run(d * 24 + 23)` считает часы до конца суток. Час идёт тремя
фазами. Сначала `ActorVRemind.Fire` будит жителей, чьё напоминание наступило: нога распорядка (час и
куда идти) или срок болезни. Житель шлёт месту, которое покидает, письмо `Leave`, месту назначения —
`Arrive`, и ставит напоминание на следующую ногу. Затем каждое место, где есть заразный, получает
`Hour`: доля заразных среди присутствующих, умноженная на коэффициент вида места, даёт вероятность, а
бросок по зерну, номеру жителя и часу (`Roll`, целая смесь без `REAL`) решает, получит ли каждый
восприимчивый письмо `Infect`. Наконец письма разобраны, и `VG.Tick` выгружает жителей, простоявших
два часа, в хранилище снимков; напоминание выгруженного жителя остаётся в хранилище и будит его.
Болезнь — второе напоминание жителя: S -> E после заражения, E -> I через скрытый срок, I -> R через
срок заразности; сроки берутся из зерна, номера и часа. Фазы разделены полным разбором писем, поэтому
результат не зависит от порядка доставки: он равен простому последовательному счёту той же модели
(`Obx_devCity.TestMatchesSequential`).

В журнале до суток 60 растёт волна: на 10 сутки заболевших немного (E 52, I 50), на 30-е заразных 467
из 2304, наибольшее число заразных — 495 на сутках 34, после сорокового дня их число быстро падает, а
с 70-х суток жизнь идёт без болезни: S 183, R 2121 — это 183 жителя, которых болезнь не достала. Сумма
S + E + I + R равна 2304 в каждой строке: проверка `Audit` каждый час в тестах. Строки «писем» и
«выгрузок» — цена: почти миллион писем за сто суток и около трёхсот тысяч выгрузок жителей и столько
же подъёмов, отказов `Tell` нет.

Вмешательство: если с 15-х суток закрыть школы и работы (`Close({kSchool, kWork})`), жители остаются
дома, где заражение заметно слабее, чем в школе или на работе (вероятность за час при доле заразных 1: 2,4 % дома, 15 % на работе, 27 % в школе, 20 % в магазине), — пик падает с 495 до 159 заразных и сдвигается на сутки 19, а
переболело 854 жителя вместо 2121 (последние две строки журнала).

Что будет, если нарушить правило. Порчи включаются переменной `CITY_MUT`. Житель, который, уходя, не шлёт
`Leave` прежнему месту (`CITY_MUT=0`), остаётся в его списке: красны 5 тестов из 12. Заражение без
учёта вида места (`CITY_MUT=1`) делает любое место таким же заразным, как дом: красны 4 теста,
эпидемия идёт иначе. Распорядок без напоминания (`CITY_MUT=2`) останавливает жителей после первой
ноги: красны 9 тестов из 12. Сумма S + E + I + R у части порч сохраняется, тогда их ловит только
сверка с последовательным счётом и золотой хеш.

Цена и границы. Один процесс, одна нить, нагруженная машина (load average 12–21): 30 720 жителей —
3,0 млн жителе-часов в секунду; 99 840 жителей — 2,6 млн жителе-часов в секунду, 0,37 млн писем и
0,55 млн разобранных писем в секунду, 118 МБ (около 0,95 КБ на жителя); с выгрузкой после двух часов —
2,8 млн, 133 МБ, 17 активных жителей в памяти из 99 840. С `FileStore` вместо `MemStore` скорость
вдвое ниже (1,4 млн), итог тот же. Миллион жителей (1 001 472) — 2,6 млн жителе-часов в секунду,
1,1 ГБ. Выделений на часе нет, кроме редких в коде хранилища: рост таблиц и сжатие хранилища
напоминаний раз в сутки. Замеры и команды — в разделе 36 [docs/measurements.md](../../../docs/measurements.md).
Кластер из нескольких узлов `ActorVNet` пример не проверяет: места и жители не привязаны к узлам.

В этом примере мы увидели, как большой мир делится на виртуальных акторов с состоянием фиксированного
размера, как распорядок и болезнь ставятся напоминаниями на модельных часах, как неактивные жители
уходят в хранилище, не меняя итога, и как проверить такой счёт: сохранением числа жителей, суммой
S + E + I + R, равенством последовательному счёту и золотым хешем на i386 и amd64.

## Карта OSM и грипп

Тот же мир можно построить не по сетке, а по настоящему городу: `ObxCity.OpenMap(path, sd, cases, seedAt,
idleTicks, dayCount, res)` читает файл карты и строит места по зданиям, `InitMap` — тот же мир по уже
загруженной карте. Режим «карта» отдельный: синтетический `Init` и его золотой хеш не менялись.
Это учебная модель, а не прогноз: она показывает, как устроен счёт, а не сколько человек заболеет в Калуге.

Откуда данные. `tools/city-osm-fetch.py` (запуск `python3 -I`) собирает через Overpass API здания,
школы и детские сады, магазины и офисные объекты Калуги в рамке 54,44–54,60 с. ш., 36,08–36,42 в. д. и
пишет компактный двоичный файл `Obx/Rsrc/City/kaluga.cmap` (276 336 байт; заголовок 32 байта и 8 байт на
здание: координаты в метрах, вместимость, вид; указателей нет). Снимок OSM от 02.12.2026: 34 538 зданий —
33 047 жилых, 891 рабочее, 149 школ и садов, 451 магазин. Запросы идут по одному на вид объектов,
с паузами и повтором, `User-Agent` без личных данных. Не берутся здания, заданные отношениями (relation):
запрос по ним шлюз зеркала не отдаёт за приемлемое время. Жителей в доме оценивает не OSM: число этажей
и площадь здания дают вместимость (площадь · этажи · 0,65 / 25 м² на жителя), и сумму по городу
приводят к 324 989 — оценке численности населения Калуги на 1 января 2025 г. (Росстат, по данным
«Википедии»), методом наибольшего остатка.
© OpenStreetMap contributors, лицензия [ODbL](https://opendatacommons.org/licenses/odbl/); подпись есть
и в окне примера, и на кадрах.

Как строится город. Дом — жилое здание, жители делятся на домохозяйства по 1–5 человек (доли 27, 30, 22,
14 и 7 %). Место — «единица» не больше чем на 24 жителя (запись `Place` держит до 32): большое здание
делится на несколько единиц. Работа выбирается гравитационной моделью: вес рабочего здания —
вместимость, делённая на расстояние в степени 1,5, считается по ячейкам 500 м, дальше жителей
раскладывает цепочка «следующая свободная единица» (union-find), так что единицы заполняются до
предела. Школа и сад — ближайшие по расстоянию, магазин — рядом с домом или работой. Район для
подсчёта и раскраски — ячейка 1 км (396 районов у Калуги). Среднее расстояние дом — работа 3198 м, дом —
школа 2867 м, дом — магазин 3400 м; единиц 173 958 (домохозяйств 147 782, работ 6 999, школ 2 927,
магазинов 16 250). Акторы те же, что в ADR 0061: место и житель — `ActorVGrain`, распорядок и болезнь —
напоминания `ActorVRemind`; привязка не формулой от номера, а по таблицам, которые строит `ObxCityMap`
один раз до запуска (индексы единиц), и счёт по-прежнему детерминирован: одно зерно — один хеш.

Параметры гриппа и откуда они.

| Что | Значение в модели | Источник |
|---|---|---|
| скрытый срок (E) | 24–48 ч, равномерно | Carrat и др., 2008: выделение вируса начинается через 0,5–1 сут после заражения и достигает пика на 2-е сутки; Chao и др., 2010 (FluTE): инкубация 1–3 сут |
| срок заразности (I) | 72–120 ч, в среднем 96 ч | Carrat и др., 2008: выделение вируса 4,80 сут (95 % ДИ 4,31–5,29) |
| R0 по умолчанию | 1,5 | Biggerstaff и др., 2014: сезонный грипп, медиана 1,27 (МКР 1,19–1,37), пандемия 2009 г. — 1,46 (1,30–1,70); взято верхнее значение интервала сезонного гриппа и пандемии |
| доли R0 по видам места: дом 30 %, работа 19 %, школа 18 %, магазин и улица 33 % | калибровка беты | Ferguson и др., 2006: в США 30 % заражений — в семье, 33 % — в сообществе, 37 % — в школах и на работе; контакты в школе вдвое чаще, чем на работе |
| связь роста и R | не используется в счёте, только для проверки порядка величин | Wallinga, Lipsitch, 2007 |

Источники: Carrat F. и др. Time lines of infection and disease in human influenza: a review of volunteer
challenge studies. Am J Epidemiol 2008; 167(7): 775–785. Biggerstaff M. и др. Estimates of the
reproduction number for seasonal, pandemic, and zoonotic influenza: a systematic review of the
literature. BMC Infect Dis 2014; 14: 480. Ferguson N. M. и др. Strategies for mitigating an influenza
pandemic. Nature 2006; 442: 448–452. Chao D. L. и др. FluTE, a publicly available stochastic influenza
epidemic simulation model. PLoS Comput Biol 2010; 6(1): e1000656. Wallinga J., Lipsitch M. How generation
intervals shape the relationship between growth rates and reproductive numbers. Proc R Soc B 2007;
274: 599–604. Существование и числа сверены с первоисточниками 02.12.2026.

Калибровка. Бета (вероятность заражения за час при доле заразных 1) у каждого вида места своя. Модель
считает ожидаемое число повторных заражений одним заразным за срок заразности по недельному
распорядку: для места из n присутствующих заразный встречает (n − 1)/n соседей, и сумма по неделе
для вида даёт долю R0 этого вида. Бета подбирается бисекцией так, чтобы доля вида совпала с таблицей, а
сумма — с целевым R0. Расчётный R0 равен 1,496 при цели 1,5; беты (миллионные доли в час): дом 11 177,
работа 27 119, школа 78 963, магазин 297 320. Измерение независимо от расчёта: порча `mutNoOnward`
(заражённый сразу становится переболевшим и не заразен) оставляет только первое поколение, 0,5 %
жителей (1 625) заражают с зерна, считаем заражения за 216 часов на одного затравочного. Три зерна дали
R0 1,419, 1,435 и 1,463 (среднее 1,44): на 4 % ниже расчётного, потому что у затравочных часть срока
заразности выходит за окно, а соседи затравочных иногда уже больны.

Что видно в окне. Точки — здания, цвет точки и района — доля болеющих сейчас (E + I) от синего через жёлтый
к красному, красный — 10 % и больше. Кадры — `tools/city-snap.sh --map --total 100 --days 0,30,45,70 --out docs/img --size 1000 --name city-osm`
(1 заражённый на 400 жителей в самом населённом районе в сутки 0): сутки 0, 30, 45, 70.

![сутки 0](../../../docs/img/city-osm-0.png)
![сутки 30](../../../docs/img/city-osm-30.png)
![сутки 45](../../../docs/img/city-osm-45.png)
![сутки 70](../../../docs/img/city-osm-70.png)

Пик — около 5 % жителей одновременно болеют на 35–45 сутках, к концу эпидемии переболело около
48 % (S 169 240, R 155 749 на 120 сутках при зерне 2, одном заражённом на 400 жителей в самом населённом районе); для гриппа без
вмешательств и без иммунитета это порядок величин, а не оценка для города.

Цена. Весь город — 324 989 жителей, 173 958 мест, около 380 МБ резидентной памяти (до 415 МБ с выгрузкой после двух часов),
3,3 млн жителе-часов в секунду на одной нити (2,8 млн с выгрузкой), построение карты — 6–7 с. Замеры — раздел 41
[docs/measurements.md](../../../docs/measurements.md).

Ограничения (модель игрушечная). Нет бессимптомных: все заразные одинаково заразны, заразность плоская, а
не растёт и спадает, поэтому среднее поколение около 3,5 суток против 2,5 у Carrat и др.; нет
иммунитета от прошлых сезонов, вакцин, возрастов, праздников и каникул; класс жителя
не зависит от семьи; жители оценены по площади зданий, а не по переписи; здания-отношения OSM не
взяты; ходьба, транспорт и расстояние за час не моделируются — только распорядок «дом — работа или
школа — магазин»; один город, один снимок карты.

Проверки режима: `Obx_devCityMap` (12 тестов, i386 и amd64): устройство и гравитация, калибровка, сохранение
числа жителей, S + E + I + R = N, одно зерно — один хеш, равенство последовательному счёту на куске
города 30 726 жителей, выгрузка не меняет итог, измеренный R0 в пределах 1,3–1,7, распорядок, закрытие
мест, золотой хеш. Порча `CITY_MUT=0` (уходя, не шлёт `Leave`) краснит 3 теста из 12 режима карты,
`CITY_MUT=1` (заражение без учёта вида места) — 3, `CITY_MUT=2` (без напоминания) — 5.

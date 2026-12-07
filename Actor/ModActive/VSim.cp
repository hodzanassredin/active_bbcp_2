MODULE ActorVSim;
(** Шаговый исполнитель для детерминированной проверки акторов ActorV (ADR 0105; продолжает ActorSim,
	удалённый ADR 0091).

	Последовательный исполнитель ActorV (Run) без нитей и вытеснения уже даёт порядок, зависящий только от порядка
	писем; Step доводит его до шага: ровно одно письмо одного актора за вызов, и между шагами тест вмешивается
	(рвёт связь, роняет узел, шлёт письмо). Реальное время — таймеры After, Request и перезапуск после задержки —
	в шаге не участвует: Run срабатывает только готовые письма, а срок таймера наступает по часам; в
	детерминированном прогоне ими не пользуются (повторы идут по шагам водителя, как у прежнего ActorSim).

	След прогона — Trace: хеш пар (адресат, тип письма) по порядку разбора, снятый крючком ActorV.SetDebugHook.
	Два прогона с одним зерном дают один след: «шаг в шаг» проверяется сравнением двух чисел. Зерно для сбоев
	(Seed, Rand) — линейный конгруэнтный генератор на 31 бит, одинаковый на i386 и amd64.

	Модельное время и модельная сеть (ADR 0125). Часы ActorV (таймеры After, Request) в прогон не входят; вместо них —
	модельное время Now (целое число условных мс, идёт только по воле водителя) и модельная сеть: письмо, отданное
	Send, не уходит сразу, а ждёт в пуле до своего срока — случайной задержки minDelay..maxDelay по зерну; по дороге
	его может потерять (loss, процентов), размножить (dup), не пропустить разрыв связи (Cut) или разделение узлов
	(Split). Перестановка писем — следствие разброса задержек (письмо с меньшей задержкой обгоняет раньше
	отправленное). After — модельный таймер: письмо через delay условных мс, без сбоев сети. Узлы сети — числа
	0..nodes-1, которые называет водитель (адрес ActorV.Ref узла сети не знает).

	Settle и RunTo ведут прогон: разобрать все готовые письма, потом перескочить модельным временем к ближайшему
	сроку пула, доставить созревшее (TellFrom) и так далее. Всё решается зерном: порядок обращений к Rand фиксирован
	(Send: потеря, задержка, дубль; перечень в описании Send), поэтому прогон с тем же зерном и теми же вызовами
	водителя даёт тот же Fingerprint (хеш разбора писем и решений сети). Провал по зерну воспроизводится заново с
	Begin(seed): Report печатает зерно, время и счётчики, Hunt ищет первое зерно, на котором сценарий не выполнен.

	Пул фиксирован (maxPending писем по slotBytes байт) и в горячем пути ничего не выделяет; письмо длиннее слота или
	с указателем Send отвергает (FALSE).

	Крючок отладки у ActorV один: пока Install не снят Uninstall, ActorVDebug рядом ставить нельзя. *)

	IMPORT S := SYSTEM, Kernel, ActorV;

	CONST
		mod = 2147483648;	(* 2^31 *)
		maxNodes* = 16;	(** узлов модельной сети *)
		maxPending* = 256;	(** писем в пуле сети и таймеров вместе *)
		slotBytes = 512;	(* наибольшая запись письма в пуле *)
		slotWords = slotBytes DIV 8;
		kSend = 1; kDrop = 2; kCut = 3; kDup = 4; kDeliver = 5; kTimer = 6;	(* события для хеша сети *)
		(** переключатели мутаций — только для тестов *)
		mutNoCut* = 0;	(** разрыв связи не учитывается: письмо идёт сквозь Cut и Split *)
		mutFifo* = 1;	(** доставка по порядку постановки, а не по сроку: задержки не переставляют письма *)
		mutNoLoss* = 2;	(** потеря не срабатывает: loss игнорируется *)
		hmod = 1099511627776;	(* 2^40: след — по модулю степени двойки (деление не на степень двойки на i386 — трап 143) *)

	TYPE
		Pkt = RECORD
			used: BOOLEAN;
			due, ord: LONGINT;	(* срок (модельное время) и порядковый номер постановки *)
			to, from: ActorV.Ref;
			t: Kernel.Type;
			w: ARRAY slotWords OF LONGINT
		END;

		(** Сценарий для Hunt: TRUE — свойство выполнено на этом зерне. *)
		Scenario* = PROCEDURE (seed: LONGINT): BOOLEAN;

	VAR
		mutations*: SET;	(** включённые мутации; пусто в рабочем пути *)
		on: BOOLEAN;
		pkt: ARRAY maxPending OF Pkt;
		tmp: ARRAY slotBytes OF BYTE;
		clock-: LONGINT;	(** модельное время, условных мс *)
		order: LONGINT;
		pending: INTEGER;
		minDelay, maxDelay, loss, dup: INTEGER;
		cut: ARRAY maxNodes OF SET;	(* cut[a] — узлы, до которых от a письма не доходят *)
		netTrace-: LONGINT;	(** хеш решений сети: отправки, потери, дубли, доставки *)
		sent-, delivered-, dropped-, cutOff-, duplicated-: LONGINT;	(** счётчики сети с Begin *)
		seed0: LONGINT;
		steps-: LONGINT;	(** разобранных писем с Install (служебные тоже) *)
		trace-: LONGINT;	(** след: хеш (адресат, тип) разобранных писем *)
		seed: LONGINT;

	PROCEDURE Hook (ev: INTEGER; IN to, from: ActorV.Ref; mtype, x: INTEGER);
	BEGIN
		IF ev = ActorV.evRecv THEN
			INC(steps);
			trace := (trace * 31 + (to.kind * 65599 + to.i) * 8191 + mtype + 1) MOD hmod
		END
	END Hook;

	PROCEDURE Install*;
	(** Пред: Run не идёт, рабочих нитей нет — 20. Пост: счёт шагов и след обнулены, крючок наблюдения ActorV занят. *)
	BEGIN
		ASSERT(~ActorV.Running() & (ActorV.Workers() = 0), 20);
		steps := 0; trace := 0; on := TRUE;
		ActorV.SetDebugHook(Hook)
	END Install;

	PROCEDURE Uninstall*;
	(** Пост: крючок снят; steps и trace остаются для чтения. *)
	BEGIN
		IF on THEN ActorV.SetDebugHook(NIL); on := FALSE END
	END Uninstall;

	PROCEDURE Installed* (): BOOLEAN;
	BEGIN
		RETURN on
	END Installed;

	PROCEDURE Idle* (): BOOLEAN;
	(** Пост: готовых к разбору акторов нет (таймеры, ещё не созревшие, не считаются). *)
	BEGIN
		RETURN ActorV.Ready() = 0
	END Idle;

	PROCEDURE Step* (): BOOLEAN;
	(** Пред: Install — 20; вызов не из обработчика (Run не идёт) — 22.
		Пост: FALSE — готовых писем не было; TRUE — разобрано одно письмо первого готового актора. *)
	BEGIN
		ASSERT(on, 20);
		RETURN ActorV.Run(1) > 0
	END Step;

	PROCEDURE Drain* (max: INTEGER): BOOLEAN;
	(** Step, пока работа есть, но не больше max раз. Пост: TRUE — готовых писем нет. *)
	BEGIN
		WHILE (max > 0) & Step() DO DEC(max) END;
		RETURN Idle()
	END Drain;

	PROCEDURE Seed* (s: LONGINT);
	(** Пост: генератор Rand начинается с зерна s. *)
	BEGIN
		seed := ABS(s) MOD mod
	END Seed;

	PROCEDURE Rand* (n: INTEGER): INTEGER;
	(** Пред: n > 0 — 20. Пост: 0 <= результат < n; последовательность определяется зерном. *)
	BEGIN
		ASSERT(n > 0, 20);
		seed := (seed * 1103515245 + 12345) MOD mod;
		RETURN SHORT(seed DIV 65536) MOD n
	END Rand;

	PROCEDURE Chance* (percent: INTEGER): BOOLEAN;
	(** Пост: TRUE с вероятностью percent из ста (по Rand). *)
	BEGIN
		RETURN Rand(100) < percent
	END Chance;

	(* --- модельная сеть и время ------------------------------------------------------------------ *)

	PROCEDURE Mix (kind, a, b: INTEGER; c: LONGINT);
	BEGIN
		netTrace := (netTrace * 31 + kind * 7919 + a * 104729 + b * 1299709 + c) MOD hmod
	END Mix;

	PROCEDURE NetReset;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO maxPending - 1 DO pkt[i].used := FALSE END;
		FOR i := 0 TO maxNodes - 1 DO cut[i] := {} END;
		pending := 0; clock := 0; order := 0; netTrace := 0;
		sent := 0; delivered := 0; dropped := 0; cutOff := 0; duplicated := 0;
		minDelay := 0; maxDelay := 0; loss := 0; dup := 0
	END NetReset;

	PROCEDURE Begin* (seed: LONGINT);
	(** Пост: новый прогон: крючок поставлен заново (счёт шагов и след обнулены), генератор — с зерна seed, сеть пуста и
		исправна (задержка 0, потерь и дублей нет, разрывов нет), модельное время 0. Пред — как у Install. *)
	BEGIN
		Uninstall; Install; Seed(seed); seed0 := seed; NetReset
	END Begin;

	PROCEDURE Now* (): LONGINT;
	BEGIN
		RETURN clock
	END Now;

	PROCEDURE Pending* (): INTEGER;
	(** Пост: писем и таймеров в пуле (ещё не доставлены). *)
	BEGIN
		RETURN pending
	END Pending;

	PROCEDURE SetNet* (minD, maxD, lossPct, dupPct: INTEGER);
	(** Пост: задержка письма — случайная, minD..maxD условных мс (равные границы — без разброса); потеря и дубль —
		lossPct и dupPct процентов.
		Пред: 0 <= minD <= maxD, оба процента в 0..100 — 20. *)
	BEGIN
		ASSERT((minD >= 0) & (minD <= maxD) & (lossPct >= 0) & (lossPct <= 100) & (dupPct >= 0) & (dupPct <= 100), 20);
		minDelay := minD; maxDelay := maxD; loss := lossPct; dup := dupPct
	END SetNet;

	PROCEDURE Cut* (a, b: INTEGER; on: BOOLEAN);
	(** Пост: связь a -> b (в одну сторону) разорвана (on) или восстановлена; письма, отправленные при разрыве, теряются.
		Пред: узлы в 0..maxNodes-1 — 20. *)
	BEGIN
		ASSERT((a >= 0) & (a < maxNodes) & (b >= 0) & (b < maxNodes), 20);
		IF on THEN INCL(cut[a], b) ELSE EXCL(cut[a], b) END
	END Cut;

	PROCEDURE Split* (group: SET);
	(** Пост: узлы group отделены от остальных в обе стороны (прежние разрывы остаются). *)
		VAR a, b: INTEGER;
	BEGIN
		FOR a := 0 TO maxNodes - 1 DO
			FOR b := 0 TO maxNodes - 1 DO
				IF (a IN group) # (b IN group) THEN INCL(cut[a], b) END
			END
		END
	END Split;

	PROCEDURE Heal*;
	(** Пост: все разрывы сняты; письма, уже потерянные, не возвращаются. *)
		VAR a: INTEGER;
	BEGIN
		FOR a := 0 TO maxNodes - 1 DO cut[a] := {} END
	END Heal;

	PROCEDURE Put (due: LONGINT; IN to: ActorV.Ref; IN m: ActorV.Msg; IN from: ActorV.Ref): BOOLEAN;
	(* Письмо в свободный слот пула; FALSE — нет места, письмо не помещается или не кодируется. *)
		VAR i, k, len: INTEGER; t: Kernel.Type;
	BEGIN
		t := Kernel.TypeOf(m);
		IF t.size > slotBytes THEN RETURN FALSE END;
		i := 0; WHILE (i < maxPending) & pkt[i].used DO INC(i) END;
		IF i = maxPending THEN RETURN FALSE END;
		IF ~ActorV.Pack(m, tmp, 0, len) THEN RETURN FALSE END;
		FOR k := 0 TO slotWords - 1 DO pkt[i].w[k] := 0 END;
		IF len > 0 THEN S.MOVE(S.ADR(tmp[0]), S.ADR(pkt[i].w[0]), len) END;
		pkt[i].used := TRUE; pkt[i].due := due; pkt[i].ord := order; INC(order);
		pkt[i].to := to; pkt[i].from := from; pkt[i].t := t;
		INC(pending);
		RETURN TRUE
	END Put;

	PROCEDURE Delay (): INTEGER;
	BEGIN
		IF maxDelay > minDelay THEN RETURN minDelay + Rand(maxDelay - minDelay + 1) ELSE RETURN minDelay END
	END Delay;

	PROCEDURE Send* (src, dst: INTEGER; IN to: ActorV.Ref; IN m: ActorV.Msg; IN from: ActorV.Ref): BOOLEAN;
	(** Письмо m от узла src к узлу dst сети: актору to, отправитель from. Порядок решений (он же порядок обращений к
		Rand, он определяет воспроизведение): разрыв связи — письмо потеряно, Rand не зовётся; потеря (Chance(loss), если
		loss > 0); задержка (Rand, если minDelay < maxDelay); дубль (Chance(dup), если dup > 0) — вторая копия со своей
		задержкой.
		Пост: TRUE — сеть приняла письмо (в том числе тут же потеряла); FALSE — не принято: пул полон, запись длиннее
		slotBytes или не кодируется (указатель в записи), узел вне 0..maxNodes-1. *)
		VAR d: INTEGER;
	BEGIN
		IF (src < 0) OR (src >= maxNodes) OR (dst < 0) OR (dst >= maxNodes) THEN RETURN FALSE END;
		INC(sent);
		IF (dst IN cut[src]) & ~(mutNoCut IN mutations) THEN INC(cutOff); Mix(kCut, src, dst, clock); RETURN TRUE END;
		IF (loss > 0) & ~(mutNoLoss IN mutations) & Chance(loss) THEN INC(dropped); Mix(kDrop, src, dst, clock); RETURN TRUE END;
		d := Delay();
		IF ~Put(clock + d, to, m, from) THEN DEC(sent); RETURN FALSE END;
		Mix(kSend, src, dst, clock + d);
		IF (dup > 0) & Chance(dup) THEN
			d := Delay();
			IF Put(clock + d, to, m, from) THEN INC(duplicated); Mix(kDup, src, dst, clock + d) END
		END;
		RETURN TRUE
	END Send;

	PROCEDURE After* (delay: INTEGER; IN to: ActorV.Ref; IN m: ActorV.Msg; IN from: ActorV.Ref): BOOLEAN;
	(** Модельный таймер: письмо m актору to через delay условных мс; сеть его не теряет и не размножает.
		Пред: delay >= 0 — 20. Пост: FALSE — пул полон или запись не помещается. *)
	BEGIN
		ASSERT(delay >= 0, 20);
		IF ~Put(clock + delay, to, m, from) THEN RETURN FALSE END;
		Mix(kTimer, delay, 0, clock);
		RETURN TRUE
	END After;

	PROCEDURE Next (OUT due: LONGINT): INTEGER;
	(* Слот с ближайшим сроком (при равных — поставленный раньше); -1 — пул пуст. *)
		VAR i, best: INTEGER;
	BEGIN
		best := -1; due := 0;
		FOR i := 0 TO maxPending - 1 DO
			IF pkt[i].used & ((best < 0) OR (pkt[i].ord < pkt[best].ord) & (mutFifo IN mutations)
				OR (pkt[i].due < pkt[best].due) & ~(mutFifo IN mutations)
				OR (pkt[i].due = pkt[best].due) & (pkt[i].ord < pkt[best].ord) & ~(mutFifo IN mutations)) THEN best := i END
		END;
		IF best >= 0 THEN due := pkt[best].due END;
		RETURN best
	END Next;

	PROCEDURE DeliverDue (upTo: LONGINT);
	(* Доставить письма со сроком <= upTo по порядку (срок, постановка); письмо, поставленное при доставке и уже
		созревшее, идёт в тот же проход. *)
		VAR i: INTEGER; due: LONGINT; ok: BOOLEAN; to, from: ActorV.Ref; t: Kernel.Type;
	BEGIN
		i := Next(due);
		WHILE (i >= 0) & (due <= upTo) DO
			IF due > clock THEN clock := due END;
			to := pkt[i].to; from := pkt[i].from; t := pkt[i].t;
			pkt[i].used := FALSE; DEC(pending);
			ok := ActorV.TellFrom(to, S.THISRECORD(S.ADR(pkt[i].w[0]), S.VAL(S.ADDRESS, t)), from);
			INC(delivered); Mix(kDeliver, to.kind, to.i, due);
			i := Next(due)
		END
	END DeliverDue;

	PROCEDURE Advance* (dt: INTEGER);
	(** Пост: модельное время увеличено на dt, доставлены созревшие письма (разбор их акторами — Step или Drain).
		Пред: dt >= 0 — 20. *)
		VAR t: LONGINT;
	BEGIN
		ASSERT(dt >= 0, 20);
		t := clock + dt; DeliverDue(t); clock := t
	END Advance;

	PROCEDURE RunTo* (t: LONGINT; max: INTEGER): BOOLEAN;
	(** Прогон до модельного времени t: акторы разбирают готовые письма (не больше max шагов на отрезок), время
		перескакивает к ближайшему сроку пула не дальше t, созревшее доставляется. Пост: время = t (или позже, если
		доставка поставила письмо на срок раньше); TRUE — готовых писем нет. Пред: Install — 20. *)
		VAR i: INTEGER; due: LONGINT; idle: BOOLEAN;
	BEGIN
		ASSERT(on, 20);
		idle := Drain(max);
		i := Next(due);
		WHILE (i >= 0) & (due <= t) DO
			DeliverDue(due); idle := Drain(max); i := Next(due)
		END;
		IF clock < t THEN clock := t END;
		RETURN idle
	END RunTo;

	PROCEDURE Settle* (max: INTEGER): BOOLEAN;
	(** Прогон до покоя: разбор готовых писем и скачок времени к срокам пула, пока что-то есть. Пост: TRUE — писем
		готовых и в пуле нет (покой); FALSE — упёрлись в max шагов на отрезок. Пред: Install — 20. *)
		VAR i: INTEGER; due: LONGINT; idle: BOOLEAN;
	BEGIN
		ASSERT(on, 20);
		idle := Drain(max); i := Next(due);
		WHILE idle & (i >= 0) DO
			DeliverDue(due); idle := Drain(max); i := Next(due)
		END;
		RETURN idle & (pending = 0)
	END Settle;

	PROCEDURE Fingerprint* (): LONGINT;
	(** Пост: хеш прогона — разбор писем (trace) и решения сети (netTrace). Два прогона с одним зерном и одними
		вызовами водителя дают одно число. *)
	BEGIN
		RETURN (trace * 31 + netTrace) MOD hmod
	END Fingerprint;

	PROCEDURE Num (VAR s: ARRAY OF CHAR; VAR at: INTEGER; x: LONGINT);
	(* Десятичная запись x >= 0 (x < 2^31: деление INTEGER) в s с позиции at. *)
		VAR d: ARRAY 12 OF CHAR; n, v: INTEGER;
	BEGIN
		IF x < 0 THEN x := 0 END;
		IF x > 2147483647 THEN x := 2147483647 END;
		v := SHORT(x); n := 0;
		REPEAT d[n] := CHR(ORD("0") + v MOD 10); v := v DIV 10; INC(n) UNTIL v = 0;
		WHILE (n > 0) & (at < LEN(s) - 1) DO DEC(n); s[at] := d[n]; INC(at) END
	END Num;

	PROCEDURE Txt (VAR s: ARRAY OF CHAR; VAR at: INTEGER; IN x: ARRAY OF CHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (x[i] # 0X) & (at < LEN(s) - 1) DO s[at] := x[i]; INC(at); INC(i) END
	END Txt;

	PROCEDURE Report* (OUT s: ARRAY OF CHAR);
	(** Пост: s — строка для журнала провала: зерно, модельное время, шаги, след и счётчики сети; по ней прогон
		повторяют: Begin(зерно) и те же вызовы водителя. *)
		VAR at: INTEGER; f: LONGINT;
	BEGIN
		at := 0;
		Txt(s, at, "зерно="); Num(s, at, seed0);
		Txt(s, at, " t="); Num(s, at, clock);
		Txt(s, at, " шагов="); Num(s, at, steps);
		Txt(s, at, " отправлено="); Num(s, at, sent);
		Txt(s, at, " доставлено="); Num(s, at, delivered);
		Txt(s, at, " потеряно="); Num(s, at, dropped);
		Txt(s, at, " разрезано="); Num(s, at, cutOff);
		Txt(s, at, " дублей="); Num(s, at, duplicated);
		f := Fingerprint();
		Txt(s, at, " след="); Num(s, at, SHORT(f MOD 1073741824));
		s[at] := 0X
	END Report;

	PROCEDURE Hunt* (from, count: LONGINT; sc: Scenario; OUT failed: LONGINT): BOOLEAN;
	(** Перебор зёрен from .. from+count-1: сценарий sc идёт на каждом (он сам зовёт Begin).
		Пост: TRUE — найдено зерно failed, на котором sc вернул FALSE (первое по порядку); FALSE — все выполнены. *)
		VAR s: LONGINT;
	BEGIN
		ASSERT(sc # NIL, 20);
		s := from;
		WHILE s < from + count DO
			IF ~sc(s) THEN failed := s; RETURN TRUE END;
			INC(s)
		END;
		RETURN FALSE
	END Hunt;

BEGIN
	NetReset
END ActorVSim.

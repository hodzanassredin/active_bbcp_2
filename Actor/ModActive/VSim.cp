MODULE ActorVSim;
(** Шаговый исполнитель для детерминированной проверки акторов ActorV (ADR 0105; продолжает ActorSim,
	удалённый ADR 0091).

	Последовательный исполнитель ActorV (Run) без нитей и вытеснения уже даёт порядок, зависящий только от порядка
	писем; Step доводит его до шага: ровно одно письмо одного актора за вызов, и между шагами тест вмешивается
	(рвёт связь, роняет узел, шлёт письмо). Таймеры ActorV — After, Request и перезапуск после задержки — идут по
	часам ActorV: реальным, пока прогон начат Install, и модельным (Now), когда прогон начат Begin (ADR 0130).

	След прогона — Trace: хеш пар (адресат, тип письма) по порядку разбора, снятый крючком ActorV.SetDebugHook.
	Два прогона с одним зерном дают один след: «шаг в шаг» проверяется сравнением двух чисел. Зерно для сбоев
	(Seed, Rand) — линейный конгруэнтный генератор на 31 бит, одинаковый на i386 и amd64.

	Модельное время и модельная сеть (ADR 0125, 0130). Begin переводит часы таймеров ActorV на модельные
	(ActorV.SetSimClock): After, Request и перезапуск после задержки срабатывают по Now, когда водитель двигает время
	(Advance, RunTo, Settle), и никак иначе; Uninstall возвращает реальные часы. Модельное время Now (целое число условных мс, идёт только по воле водителя) и модельная сеть: письмо, отданное
	Send, не уходит сразу, а ждёт в пуле до своего срока — случайной задержки minDelay..maxDelay по зерну; по дороге
	его может потерять (loss, процентов), размножить (dup), не пропустить разрыв связи (Cut) или разделение узлов
	(Split). Перестановка писем — следствие разброса задержек (письмо с меньшей задержкой обгоняет раньше
	отправленное). After здесь — модельный таймер без сбоев сети (письмо через delay условных мс; то же даёт
	ActorV.After под Begin). Кадры провода ActorVNet идут той же сетью (SendFrame, Bind; адаптер — ActorVSimNet). Узлы сети — числа
	0..nodes-1, которые называет водитель (адрес ActorV.Ref узла сети не знает).

	Settle и RunTo ведут прогон: разобрать все готовые письма, потом перескочить модельным временем к ближайшему
	сроку (пул сети или таймер ActorV), доставить созревшее (TellFrom, таймеры) и так далее. Всё решается зерном: порядок обращений к Rand фиксирован
	(Send: потеря, задержка, дубль; перечень в описании Send), поэтому прогон с тем же зерном и теми же вызовами
	водителя даёт тот же Fingerprint (хеш разбора писем и решений сети). Провал по зерну воспроизводится заново с
	Begin(seed): Report печатает зерно, время и счётчики, Hunt ищет первое зерно, на котором сценарий не выполнен.

	Пул фиксирован (maxPending писем по slotBytes байт) и в горячем пути ничего не выделяет; письмо длиннее слота или
	с указателем Send отвергает (FALSE).

	Процессы и машины (ADR 0151). Узел сети — процесс: SetProc называет его машину и процедуру подъёма Boot (она
	заводит акторы процесса, отмечает их Own и ставит получателя кадров Bind). Start поднимает процесс, Crash роняет
	целиком: акторы, отмеченные Own, останавливаются (ActorV.Stop: их письма — в мёртвую почту), номер воплощения
	(Epoch) растёт. Упавший процесс не шлёт (Send и SendFrame принимают и теряют) и не принимает; письмо или кадр,
	отправленные прежнему воплощению, новое не получает — соединение порвано (счётчик deadDropped). CrashMachine и
	StartMachine — все процессы машины. Падение и подъём — вызовы водителя, в хеш сети входят.
	Сторож Receive под Begin (ActorV.SetReceiveLimit) меряет Receive модельными часами: время внутри обработчика идёт
	только через Spend, отказ по сроку повторяется по зерну; Hung(self) внутри такого обработчика — TRUE (ADR 0161).
	SetKill(TRUE): Crash останавливает акторы ActorV.Kill — обработчик Stopping упавшего процесса не выполняется
	(по умолчанию выключено: прежние прогоны по зерну те же; ADR 0161). Окно предела мёртвой почты (ActorV.SetDeadLetters)
	под Begin — по модельным часам.
	Падение посреди обработчика (ADR 0158): SetDie задаёт частоту, Hazard(p) — точка в коде обработчика, где процесс p
	может умереть (между записями на носитель, между отправками). Выпало по зерну — Receive обрывается трапом dieTrap
	(остаток обработчика не выполняется), а после шага (Step) процесс p падает целиком, как Crash.
	Крючок отладки у ActorV один: пока Install не снят Uninstall, ActorVDebug рядом ставить нельзя. *)

	IMPORT S := SYSTEM, Kernel, ActorV;

	CONST
		mod = 2147483648;	(* 2^31 *)
		maxNodes* = 16;	(** узлов модельной сети *)
		maxPending* = 256;	(** писем в пуле сети и таймеров вместе *)
		slotBytes = 512;	(* наибольшая запись письма в пуле *)
		slotWords = slotBytes DIV 8;
		maxFrames* = 64;	(** кадров провода в сети одновременно *)
		frameBytes* = 4096;	(** наибольший кадр провода, байт *)
		maxJumps = 100000;	(* скачков времени в Settle: периодический таймер не даёт покоя *)
		kSend = 1; kDrop = 2; kCut = 3; kDup = 4; kDeliver = 5; kTimer = 6;	(* события для хеша сети *)
		(** переключатели мутаций — только для тестов *)
		mutNoCut* = 0;	(** разрыв связи не учитывается: письмо идёт сквозь Cut и Split *)
		mutFifo* = 1;	(** доставка по порядку постановки, а не по сроку: задержки не переставляют письма *)
		mutNoLoss* = 2;	(** потеря не срабатывает: loss игнорируется *)
		mutNoClock* = 3;	(** часы таймеров ActorV не ведутся: таймеры стоят на нуле и не наступают *)
		mutNoEpoch* = 4;	(** письмо или кадр прежнему воплощению процесса доходит до нового *)
		mutCrashKeeps* = 5;	(** Crash не останавливает акторы процесса *)
		mutDieLate* = 6;	(** Hazard не обрывает обработчик: процесс падает только после шага, между письмами *)
		mutCrashStops* = 7;	(** Crash при SetKill останавливает акторы Stop: обработчик Stopping упавшего выполняется *)
		dieTrap* = 125;	(** трап Receive: процесс умер посреди обработчика (Hazard) *)
		maxOwned* = 256;	(** акторов, отмеченных Own, во всех процессах вместе *)
		kCrash = 7; kStart = 8; kDead = 9; kDie = 10;
		hmod = 1099511627776;	(* 2^40: след — по модулю степени двойки (деление не на степень двойки на i386 — трап 143) *)

	TYPE
		Pkt = RECORD
			used: BOOLEAN;
			due, ord: LONGINT;	(* срок (модельное время) и порядковый номер постановки *)
			to, from: ActorV.Ref;
			t: Kernel.Type;
			fr, dst, flen: INTEGER;	(* кадр провода: номер в frames (-1 — письмо), узел-получатель (-1 — таймер), длина *)
			ep: INTEGER;	(* воплощение процесса-получателя при отправке *)
			w: ARRAY slotWords OF LONGINT
		END;

		(** Сценарий для Hunt: TRUE — свойство выполнено на этом зерне. *)
		Scenario* = PROCEDURE (seed: LONGINT): BOOLEAN;

		(** Получатель кадров узла сети: кадр b[0 .. len-1], доставленный по сроку. *)
		Receiver* = PROCEDURE (IN b: ARRAY OF BYTE; len: INTEGER);
		(** Подъём процесса p: завести его акторы (Own) и получателя кадров (Bind). *)
		Boot* = PROCEDURE (p: INTEGER);
		Owned = RECORD p: INTEGER; r: ActorV.Ref END;

	VAR
		mutations*: SET;	(** включённые мутации; пусто в рабочем пути *)
		on: BOOLEAN;
		pkt: ARRAY maxPending OF Pkt;
		frames: ARRAY maxFrames OF ARRAY frameBytes OF BYTE;
		fused: ARRAY maxFrames OF BOOLEAN;
		rx: ARRAY maxNodes OF Receiver;
		fbuf: ARRAY frameBytes OF BYTE;
		simClock: BOOLEAN;
		unbound-: LONGINT;	(** кадров доставлено узлу без получателя (Bind) *)
		rxNode-: INTEGER;	(** узел, которому отдаётся кадр, — пока зовётся его получатель (Receiver); иначе -1 *)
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
		up: ARRAY maxNodes OF BOOLEAN;
		epoch: ARRAY maxNodes OF INTEGER;
		machine: ARRAY maxNodes OF INTEGER;
		boot: ARRAY maxNodes OF Boot;
		own: ARRAY maxOwned OF Owned;
		nOwn: INTEGER;
		crashes-, starts-, deadDropped-: LONGINT;	(** падений и подъёмов процессов; писем и кадров, потерянных из-за мёртвого процесса *)
		dieRate: INTEGER;	(* из 10000 на точку Hazard; 0 — не умирают *)
		dying: INTEGER;	(* процесс, умерший в текущем шаге; -1 — нет *)
		dies-: LONGINT;	(** смертей посреди обработчика с Begin *)
		kill: BOOLEAN;	(* Crash — ActorV.Kill (без Stopping), а не Stop; Begin сбрасывает (ADR 0161) *)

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
	(** Пост: крючок снят, часы таймеров ActorV снова реальные; steps и trace остаются для чтения. *)
	BEGIN
		IF simClock THEN ActorV.SimClockOff; simClock := FALSE END;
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

	PROCEDURE ^ Crash* (p: INTEGER);

	PROCEDURE Step* (): BOOLEAN;
	(** Пред: Install — 20; вызов не из обработчика (Run не идёт) — 22.
		Пост: FALSE — готовых писем не было; TRUE — разобрано одно письмо первого готового актора; процесс, умерший в
		этом письме (Hazard), упал (Crash). *)
		VAR got: BOOLEAN; p: INTEGER;
	BEGIN
		ASSERT(on, 20);
		got := ActorV.Run(1) > 0;
		IF dying >= 0 THEN p := dying; dying := -1; Crash(p) END;
		RETURN got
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
		FOR i := 0 TO maxPending - 1 DO pkt[i].used := FALSE; pkt[i].fr := -1 END;
		FOR i := 0 TO maxFrames - 1 DO fused[i] := FALSE END;
		FOR i := 0 TO maxNodes - 1 DO rx[i] := NIL END;
		unbound := 0; rxNode := -1;
		FOR i := 0 TO maxNodes - 1 DO cut[i] := {} END;
		pending := 0; clock := 0; order := 0; netTrace := 0;
		sent := 0; delivered := 0; dropped := 0; cutOff := 0; duplicated := 0;
		minDelay := 0; maxDelay := 0; loss := 0; dup := 0;
		FOR i := 0 TO maxNodes - 1 DO up[i] := TRUE; epoch[i] := 0; machine[i] := i; boot[i] := NIL END;
		nOwn := 0; crashes := 0; starts := 0; deadDropped := 0;
		dieRate := 0; dying := -1; dies := 0; kill := FALSE
	END NetReset;

	PROCEDURE Begin* (seed: LONGINT);
	(** Пост: новый прогон: крючок поставлен заново (счёт шагов и след обнулены), генератор — с зерна seed, сеть пуста и
		исправна (задержка 0, потерь и дублей нет, разрывов нет, получатели кадров сняты), все процессы подняты, без
		Boot, каждый на своей машине, воплощение 0, отмеченных акторов нет; модельное время 0; часы таймеров
		ActorV — модельные, с нуля (заведённые таймеры сохраняют остаток до срока). Пред — как у Install. *)
	BEGIN
		Uninstall; Install; Seed(seed); seed0 := seed; NetReset;
		IF ~(mutNoClock IN mutations) THEN ActorV.SetSimClock(0) END;
		simClock := TRUE
	END Begin;

	PROCEDURE Sync;
	(* Часы ActorV — на модельное время. *)
	BEGIN
		IF simClock & ~(mutNoClock IN mutations) THEN ActorV.SetSimClock(clock) END
	END Sync;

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

	PROCEDURE Put (due: LONGINT; dst: INTEGER; IN to: ActorV.Ref; IN m: ActorV.Msg; IN from: ActorV.Ref): BOOLEAN;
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
		pkt[i].to := to; pkt[i].from := from; pkt[i].t := t; pkt[i].fr := -1; pkt[i].dst := dst;
		IF dst >= 0 THEN pkt[i].ep := epoch[dst] ELSE pkt[i].ep := 0 END;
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
		Упавший отправитель (Crash) — письмо потеряно (deadDropped), Rand не зовётся.
		Пост: TRUE — сеть приняла письмо (в том числе тут же потеряла); FALSE — не принято: пул полон, запись длиннее
		slotBytes или не кодируется (указатель в записи), узел вне 0..maxNodes-1. *)
		VAR d: INTEGER;
	BEGIN
		IF (src < 0) OR (src >= maxNodes) OR (dst < 0) OR (dst >= maxNodes) THEN RETURN FALSE END;
		INC(sent);
		IF ~up[src] THEN INC(deadDropped); Mix(kDead, src, dst, clock); RETURN TRUE END;
		IF (dst IN cut[src]) & ~(mutNoCut IN mutations) THEN INC(cutOff); Mix(kCut, src, dst, clock); RETURN TRUE END;
		IF (loss > 0) & ~(mutNoLoss IN mutations) & Chance(loss) THEN INC(dropped); Mix(kDrop, src, dst, clock); RETURN TRUE END;
		d := Delay();
		IF ~Put(clock + d, dst, to, m, from) THEN DEC(sent); RETURN FALSE END;
		Mix(kSend, src, dst, clock + d);
		IF (dup > 0) & Chance(dup) THEN
			d := Delay();
			IF Put(clock + d, dst, to, m, from) THEN INC(duplicated); Mix(kDup, src, dst, clock + d) END
		END;
		RETURN TRUE
	END Send;

	PROCEDURE Bind* (node: INTEGER; r: Receiver);
	(** Получатель кадров узла node (NIL — снять). Begin снимает всех.
		Пред: узел в 0..maxNodes-1 — 20. *)
	BEGIN
		ASSERT((node >= 0) & (node < maxNodes), 20);
		rx[node] := r
	END Bind;

	PROCEDURE PutFrame (due: LONGINT; dst: INTEGER; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
		VAR i, f: INTEGER;
	BEGIN
		i := 0; WHILE (i < maxPending) & pkt[i].used DO INC(i) END;
		IF i = maxPending THEN RETURN FALSE END;
		f := 0; WHILE (f < maxFrames) & fused[f] DO INC(f) END;
		IF f = maxFrames THEN RETURN FALSE END;
		IF len > 0 THEN S.MOVE(S.ADR(b[0]), S.ADR(frames[f][0]), len) END;
		fused[f] := TRUE;
		pkt[i].used := TRUE; pkt[i].due := due; pkt[i].ord := order; INC(order);
		pkt[i].fr := f; pkt[i].dst := dst; pkt[i].flen := len; pkt[i].ep := epoch[dst];
		INC(pending);
		RETURN TRUE
	END PutFrame;

	PROCEDURE SendFrame* (src, dst: INTEGER; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	(** Кадр b[0 .. len-1] провода от узла src к узлу dst: те же решения, в том же порядке, что у Send (разрыв, потеря,
		задержка, дубль); по сроку кадр отдаётся получателю узла dst (Bind). Пост: TRUE — сеть приняла кадр (в том числе
		тут же потеряла); FALSE — не принят: len < 0 или больше frameBytes или len(b), пул кадров полон, узел вне
		0..maxNodes-1. *)
		VAR d: INTEGER;
	BEGIN
		IF (src < 0) OR (src >= maxNodes) OR (dst < 0) OR (dst >= maxNodes) THEN RETURN FALSE END;
		IF (len < 0) OR (len > frameBytes) OR (len > LEN(b)) THEN RETURN FALSE END;
		INC(sent);
		IF ~up[src] THEN INC(deadDropped); Mix(kDead, src, dst, clock); RETURN TRUE END;
		IF (dst IN cut[src]) & ~(mutNoCut IN mutations) THEN INC(cutOff); Mix(kCut, src, dst, clock); RETURN TRUE END;
		IF (loss > 0) & ~(mutNoLoss IN mutations) & Chance(loss) THEN INC(dropped); Mix(kDrop, src, dst, clock); RETURN TRUE END;
		d := Delay();
		IF ~PutFrame(clock + d, dst, b, len) THEN DEC(sent); RETURN FALSE END;
		Mix(kSend, src, dst, clock + d);
		IF (dup > 0) & Chance(dup) THEN
			d := Delay();
			IF PutFrame(clock + d, dst, b, len) THEN INC(duplicated); Mix(kDup, src, dst, clock + d) END
		END;
		RETURN TRUE
	END SendFrame;

	PROCEDURE After* (delay: INTEGER; IN to: ActorV.Ref; IN m: ActorV.Msg; IN from: ActorV.Ref): BOOLEAN;
	(** Модельный таймер: письмо m актору to через delay условных мс; сеть его не теряет и не размножает.
		Пред: delay >= 0 — 20. Пост: FALSE — пул полон или запись не помещается. *)
	BEGIN
		ASSERT(delay >= 0, 20);
		IF ~Put(clock + delay, -1, to, m, from) THEN RETURN FALSE END;
		Mix(kTimer, delay, 0, clock);
		RETURN TRUE
	END After;

	PROCEDURE Spend* (ms: INTEGER);
	(** Обработчик тратит ms модельных мс: время и часы ActorV идут вперёд, ничего не доставляется (доставит следующий
		скачок водителя). Зовётся из Receive: так сторож Receive (ActorV.SetReceiveLimit) видит долгий обработчик по
		модельным часам. Пред: Begin — 20; ms >= 0 — 21. *)
	BEGIN
		ASSERT(on & simClock, 20); ASSERT(ms >= 0, 21);
		INC(clock, ms); Sync
	END Spend;

	(* --- процессы и машины (ADR 0151) ------------------------------------------------------------ *)

	PROCEDURE SetProc* (p, m: INTEGER; b: Boot);
	(** Процесс p на машине m, подъём — b (NIL — без своих акторов); процесс опущен до Start.
		Пред: p в 0..maxNodes-1, m >= 0 — 20. *)
	BEGIN
		ASSERT((p >= 0) & (p < maxNodes) & (m >= 0), 20);
		machine[p] := m; boot[p] := b; up[p] := FALSE
	END SetProc;

	PROCEDURE Up* (p: INTEGER): BOOLEAN;
	BEGIN
		RETURN (p >= 0) & (p < maxNodes) & up[p]
	END Up;

	PROCEDURE Epoch* (p: INTEGER): INTEGER;
	(** Пост: номер воплощения процесса p: столько раз он падал с Begin. Пред: p в 0..maxNodes-1 — 20. *)
	BEGIN
		ASSERT((p >= 0) & (p < maxNodes), 20);
		RETURN epoch[p]
	END Epoch;

	PROCEDURE Own* (p: INTEGER; IN r: ActorV.Ref): BOOLEAN;
	(** Актор r принадлежит процессу p: Crash его остановит. Пред: p в 0..maxNodes-1 — 20.
		Пост: FALSE — таблица полна (maxOwned). *)
	BEGIN
		ASSERT((p >= 0) & (p < maxNodes), 20);
		IF nOwn = maxOwned THEN RETURN FALSE END;
		own[nOwn].p := p; own[nOwn].r := r; INC(nOwn);
		RETURN TRUE
	END Own;

	PROCEDURE Start* (p: INTEGER): BOOLEAN;
	(** Подъём процесса p: он снова шлёт и принимает, зовётся его Boot. Пред: p в 0..maxNodes-1 — 20; не из Receive.
		Пост: FALSE — процесс уже поднят. *)
	BEGIN
		ASSERT((p >= 0) & (p < maxNodes), 20);
		IF up[p] THEN RETURN FALSE END;
		up[p] := TRUE; INC(starts); Mix(kStart, p, epoch[p], clock);
		IF boot[p] # NIL THEN boot[p](p) END;
		RETURN TRUE
	END Start;

	PROCEDURE Crash* (p: INTEGER);
	(** Падение процесса p целиком: его акторы (Own) останавливаются, номер воплощения растёт; письма и кадры к нему в
		пути не дойдут ни до мёртвого, ни до следующего воплощения. Уже упавший — ничего. Пред: p в 0..maxNodes-1 — 20. *)
		VAR i, j: INTEGER; ok: BOOLEAN;
	BEGIN
		ASSERT((p >= 0) & (p < maxNodes), 20);
		IF ~up[p] THEN RETURN END;
		up[p] := FALSE; INC(epoch[p]); INC(crashes); Mix(kCrash, p, epoch[p], clock);
		i := 0; j := 0;
		WHILE i < nOwn DO
			IF own[i].p = p THEN
				IF ~(mutCrashKeeps IN mutations) & ActorV.Alive(own[i].r) THEN
					IF kill & ~(mutCrashStops IN mutations) THEN ok := ActorV.Kill(own[i].r) ELSE ok := ActorV.Stop(own[i].r) END
				END
			ELSE own[j] := own[i]; INC(j)
			END;
			INC(i)
		END;
		nOwn := j
	END Crash;

	PROCEDURE SetKill* (on: BOOLEAN);
	(** on: Crash останавливает акторы процесса ActorV.Kill — их обработчики Stopping не выполняются (процесс умер, его
		код больше не идёт); off (по умолчанию, Begin сбрасывает) — ActorV.Stop, как раньше: прежние прогоны по зерну не
		меняются (ADR 0161). *)
	BEGIN
		kill := on
	END SetKill;

	PROCEDURE SetDie* (per10k: INTEGER);
	(** Частота смерти процесса в точке Hazard: per10k из 10000 (0 — не умирают). Begin сбрасывает в 0.
		Пред: 0 <= per10k <= 10000 — 20. *)
	BEGIN
		ASSERT((per10k >= 0) & (per10k <= 10000), 20);
		dieRate := per10k
	END SetDie;

	PROCEDURE Hazard* (p: INTEGER);
	(** Точка в обработчике процесса p, где он может умереть: с частотой SetDie (по зерну) остаток обработчика не
		выполняется (трап dieTrap), процесс падает после шага (Step). Rand зовётся, только если частота не 0 и p поднят.
		Пред: зов из Receive актора процесса p. *)
	BEGIN
		IF on & (dieRate > 0) & (p >= 0) & (p < maxNodes) & up[p] & (dying < 0) & (Rand(10000) < dieRate) THEN
			dying := p; INC(dies); Mix(kDie, p, epoch[p], clock);
			IF ~(mutDieLate IN mutations) THEN HALT(dieTrap) END
		END
	END Hazard;

	PROCEDURE CrashMachine* (m: INTEGER);
	(** Падение машины m: Crash всех её процессов по возрастанию номера. *)
		VAR p: INTEGER;
	BEGIN
		FOR p := 0 TO maxNodes - 1 DO IF machine[p] = m THEN Crash(p) END END
	END CrashMachine;

	PROCEDURE StartMachine* (m: INTEGER);
	(** Подъём машины m: Start всех её опущенных процессов по возрастанию номера. *)
		VAR p: INTEGER; ok: BOOLEAN;
	BEGIN
		FOR p := 0 TO maxNodes - 1 DO IF machine[p] = m THEN ok := Start(p) END END
	END StartMachine;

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
	(* Доставить письма и кадры со сроком <= upTo по порядку (срок, постановка); поставленное при доставке и уже
		созревшее идёт в тот же проход. Получатель упал или поднят заново после отправки — потеря (deadDropped). *)
		VAR i, f, n, dst: INTEGER; due: LONGINT; ok: BOOLEAN; to, from: ActorV.Ref; t: Kernel.Type; r: Receiver;
	BEGIN
		i := Next(due);
		WHILE (i >= 0) & (due <= upTo) DO
			IF due > clock THEN clock := due END;
			dst := pkt[i].dst;
			IF (dst >= 0) & (~up[dst] OR (pkt[i].ep # epoch[dst]) & ~(mutNoEpoch IN mutations)) THEN
				IF pkt[i].fr >= 0 THEN fused[pkt[i].fr] := FALSE; pkt[i].fr := -1 END;
				pkt[i].used := FALSE; DEC(pending);
				INC(deadDropped); Mix(kDead, dst, pkt[i].ep, due)
			ELSIF pkt[i].fr >= 0 THEN
				f := pkt[i].fr; n := pkt[i].flen; dst := pkt[i].dst;
				S.MOVE(S.ADR(frames[f][0]), S.ADR(fbuf[0]), n);
				fused[f] := FALSE; pkt[i].fr := -1; pkt[i].used := FALSE; DEC(pending);
				r := rx[dst];
				INC(delivered); Mix(kDeliver, dst, n, due);
				IF r # NIL THEN Sync; rxNode := dst; r(fbuf, n); rxNode := -1 ELSE INC(unbound) END
			ELSE
				to := pkt[i].to; from := pkt[i].from; t := pkt[i].t;
				pkt[i].used := FALSE; DEC(pending);
				ok := ActorV.TellFrom(to, S.THISRECORD(S.ADR(pkt[i].w[0]), S.VAL(S.ADDRESS, t)), from);
				INC(delivered); Mix(kDeliver, to.kind, to.i, due)
			END;
			i := Next(due)
		END
	END DeliverDue;

	PROCEDURE NextEvent (OUT t: LONGINT): BOOLEAN;
	(* Ближайший срок: письмо или кадр пула, таймер ActorV (его часы — модельные). FALSE — событий нет. *)
		VAR i: INTEGER; dl: LONGINT; has: BOOLEAN;
	BEGIN
		i := Next(t); has := i >= 0;
		IF simClock & ~(mutNoClock IN mutations) THEN
			dl := ActorV.NextDeadline();
			IF (dl >= 0) & (~has OR (dl < t)) THEN t := dl; has := TRUE END
		END;
		RETURN has
	END NextEvent;

	PROCEDURE Jump (t: LONGINT);
	(* Время — к t (назад не идёт); созревшее: письма и кадры сети доставлены, таймеры ActorV сработали. *)
	BEGIN
		IF t > clock THEN clock := t END;
		Sync; DeliverDue(clock); Sync;
		IF simClock & ~(mutNoClock IN mutations) THEN ActorV.FireDueTimers END
	END Jump;

	PROCEDURE Advance* (dt: INTEGER);
	(** Пост: модельное время увеличено на dt, доставлены созревшие письма и кадры, сработали созревшие таймеры ActorV (разбор
		письма акторами — Step или Drain). Пред: dt >= 0 — 20. *)
		VAR t: LONGINT;
	BEGIN
		ASSERT(dt >= 0, 20);
		t := clock + dt; DeliverDue(t); Jump(t)
	END Advance;

	PROCEDURE RunTo* (t: LONGINT; max: INTEGER): BOOLEAN;
	(** Прогон до модельного времени t: акторы разбирают готовые письма (не больше max шагов на отрезок), время
		перескакивает к ближайшему сроку не дальше t (пул сети или таймер ActorV), созревшее доставляется. Пост: время = t
		(или позже, если доставка поставила письмо на срок раньше); TRUE — готовых писем нет. Пред: Install — 20. *)
		VAR e: LONGINT; idle: BOOLEAN;
	BEGIN
		ASSERT(on, 20);
		idle := Drain(max);
		WHILE NextEvent(e) & (e <= t) DO
			Jump(e); idle := Drain(max)
		END;
		IF clock < t THEN clock := t; Sync END;
		RETURN idle
	END RunTo;

	PROCEDURE Settle* (max: INTEGER): BOOLEAN;
	(** Прогон до покоя: разбор готовых писем и скачок времени к срокам пула и таймеров ActorV, пока что-то есть. Пост: TRUE —
		готовых писем нет, пул пуст, таймеров нет (покой); FALSE — упёрлись в max шагов на отрезок или актор заводит таймер
		за таймером без конца (предел скачков — 100000). Пред: Install — 20. *)
		VAR e: LONGINT; idle: BOOLEAN; n: INTEGER;
	BEGIN
		ASSERT(on, 20);
		idle := Drain(max); n := 0;
		WHILE idle & NextEvent(e) & (n < maxJumps) DO
			Jump(e); idle := Drain(max); INC(n)
		END;
		RETURN idle & ~NextEvent(e)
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
		Txt(s, at, " без получателя="); Num(s, at, unbound);
		Txt(s, at, " падений="); Num(s, at, crashes);
		Txt(s, at, " смертей в обработчике="); Num(s, at, dies);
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

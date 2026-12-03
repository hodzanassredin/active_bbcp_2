MODULE ActorVTask;
(** Интерфейс согласован владельцем 03.12.2026 (ADR 0091).

	Актор-задача: задача Tasks со своим стеком и ящиком — обычной ячейкой ActorV. Код ждёт письма посреди
	обработки (Wait), спрашивает с ожиданием (Ask), не останавливая ни главный цикл, ни исполнитель ActorV, ни
	остальные задачи. Это последовательный стиль нового ядра: Main читается сверху вниз, а не разбит на Receive.

	Устройство. Ящик задачи — ячейка вида Box (состояние с указателем на задачу); её Receive кладёт копию письма в
	кольцо задачи (не больше slotMax байт на письмо, mailCap писем; лишнее — в счёт Dropped) и будит задачу:
	- последовательный исполнитель — прямо Tasks.Unpark (нить одна);
	- многонитевой (StartWorkers): письмо принимает рабочая нить, а Tasks однонитевые — кольцо под спин-замком, а
	  будит задачу действие Services на главной нити (опрос через ActorV.Poll раз в 1 мс, пока есть задачи).
	Тайм-аут Wait — письмо Tick от таймера ActorV.After самому ящику, поэтому он не зависит от режима.
	Ask идёт через вторую ячейку, посредника (Asker): вопрос уходит ей обычным Tell, её Receive зовёт ActorV.Request
	(он допустим только из Receive), ответ или Timeout приходят ей же и ложатся в ячейку ответа задачи. Посредник — ребёнок
	ящика: остановка ящика останавливает и его.
	Надзор: ящик — обычный ребёнок parent; трап в Main или отмена задачи останавливает ящик (наблюдатели
	получают Terminated). Перезапуска по стратегии нет: упавшую задачу родитель заводит заново новым Start.

	Задачу зовёт и пользуется ею только её собственный стек (Wait, Get, Ask, Tell, Reply, After), кроме Self, Stopped,
	Dropped и Stop; StartWorkers зовут до Start или после, но с главной нити. *)

	IMPORT S := SYSTEM, Kernel, Services, Tasks, ActorV;

	CONST
		(** результаты Wait и Ask **)
		ok* = 0; timeout* = 1; stopped* = 2; wrongType* = 3; refused* = 4;
		slotMax* = 256;	(** наибольшая запись письма, которую принимает ящик задачи, байт *)

		kLetter = 1; kTick = 2;
		aNone = 0; aAnswer = 1; aTimeout = 2; aRefused = 3;

	TYPE
		Tick = RECORD (ActorV.Msg) seq, pad: INTEGER END;
		Arg = RECORD (ActorV.Msg) a, b: INTEGER END;

		Slot = RECORD kind, len, rid: INTEGER; typ: S.ADDRESS; from: ActorV.Ref END;
		Slots = POINTER TO ARRAY OF Slot;
		Bytes = POINTER TO ARRAY OF BYTE;

		Task* = POINTER TO ABSTRACT RECORD (Tasks.Task)
			box, asker: ActorV.Ref;
			w, head, count, cap, dropped: INTEGER;	(* кольцо под спин-замком w *)
			slots: Slots; data: Bytes;
			waiting: BOOLEAN; stopFlag: INTEGER; finished: BOOLEAN;
			curTyp: S.ADDRESS; curLen, curRid: INTEGER; curFrom: ActorV.Ref; cur: ARRAY slotMax OF BYTE;
			ansKind, ansLen: INTEGER; ansTyp: S.ADDRESS; ans: ARRAY slotMax OF BYTE;
			tickSeq: INTEGER
		END;

		Box = RECORD (ActorV.State) t: Task END;
		Asker = RECORD (ActorV.State) t: Task; phase, id, ms: INTEGER; to: ActorV.Ref END;
		AskSet = RECORD (ActorV.Visitor) to: ActorV.Ref; ms: INTEGER END;

		Poller = POINTER TO RECORD (Services.Action) END;
		Cleaner = POINTER TO RECORD (Kernel.TrapCleaner) t: Task END;
		List = POINTER TO ARRAY OF Task;

	VAR
		boxKind, askerKind: ActorV.Kind;
		sBox: Box; sAsker: Asker;
		tasks: List; nTasks: INTEGER;
		poller: Poller; pollerOn: BOOLEAN;

	PROCEDURE (VAR s: Box) Init (IN self: ActorV.Ref; obj: ANYPTR);
	BEGIN
		s.t := obj(Task)
	END Init;

	PROCEDURE (VAR s: Asker) Init (IN self: ActorV.Ref; obj: ANYPTR);
	BEGIN
		s.t := obj(Task); s.phase := 0
	END Init;

	(* --- кольцо ------------------------------------------------------------------------------------------ *)

	PROCEDURE Wake (t: Task);
	BEGIN
		IF (ActorV.Workers() = 0) & t.waiting THEN Tasks.Unpark(t) END
	END Wake;

	PROCEDURE Push (t: Task; kind: INTEGER; IN m: ActorV.Msg; rid: INTEGER);
		VAR n, i: INTEGER; from: ActorV.Ref;
	BEGIN
		n := ActorV.Length(m);
		IF n > slotMax THEN ActorV.AtomicAdd(t.dropped, 1); RETURN END;
		ActorV.Sender(m, from);
		ActorV.SpinLock(t.w);
		IF t.count >= t.cap THEN ActorV.SpinUnlock(t.w); ActorV.AtomicAdd(t.dropped, 1); RETURN END;
		i := (t.head + t.count) MOD t.cap;
		t.slots[i].kind := kind; t.slots[i].len := n; t.slots[i].rid := rid;
		t.slots[i].typ := S.VAL(S.ADDRESS, Kernel.TypeOf(m)); t.slots[i].from := from;
		IF n > 0 THEN S.MOVE(S.ADR(m), S.ADR(t.data[i * slotMax]), n) END;
		INC(t.count);
		ActorV.SpinUnlock(t.w);
		Wake(t)
	END Push;

	PROCEDURE Pop (t: Task): INTEGER;
	(* Пост: вид письма (kLetter, kTick) — оно в cur…; 0 — кольцо пусто. *)
		VAR k, i: INTEGER;
	BEGIN
		ActorV.SpinLock(t.w);
		IF t.count = 0 THEN ActorV.SpinUnlock(t.w); RETURN 0 END;
		i := t.head; k := t.slots[i].kind;
		t.curTyp := t.slots[i].typ; t.curLen := t.slots[i].len; t.curRid := t.slots[i].rid; t.curFrom := t.slots[i].from;
		IF t.curLen > 0 THEN S.MOVE(S.ADR(t.data[i * slotMax]), S.ADR(t.cur), t.curLen) END;
		t.head := (t.head + 1) MOD t.cap; DEC(t.count);
		ActorV.SpinUnlock(t.w);
		RETURN k
	END Pop;

	PROCEDURE (VAR s: Box) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: ActorV.Started DO
		| m: Arg DO
		| m: ActorV.Stopping DO s.t.stopFlag := 1; Wake(s.t)
		| m: Tick DO Push(s.t, kTick, m, m.seq)
		ELSE Push(s.t, kLetter, m, ActorV.RequestId(m))
		END
	END Receive;

	PROCEDURE Answer (t: Task; kind: INTEGER; IN m: ActorV.Msg);
	(* Ответ посредника — в ячейку ответа задачи. *)
		VAR n: INTEGER;
	BEGIN
		ActorV.SpinLock(t.w);
		t.ansLen := 0; t.ansTyp := 0;
		IF kind = aAnswer THEN
			n := ActorV.Length(m);
			IF n > slotMax THEN kind := aRefused
			ELSE t.ansLen := n; t.ansTyp := S.VAL(S.ADDRESS, Kernel.TypeOf(m)); IF n > 0 THEN S.MOVE(S.ADR(m), S.ADR(t.ans), n) END END
		END;
		t.ansKind := kind;
		ActorV.SpinUnlock(t.w);
		Wake(t)
	END Answer;

	PROCEDURE (VAR s: Asker) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR id: INTEGER;
	BEGIN
		IF m IS ActorV.Started THEN RETURN END;
		IF m IS ActorV.Stopping THEN RETURN END;
		IF s.phase = 1 THEN
			IF (ActorV.RequestId(m) # 0) OR (m IS ActorV.Timeout) THEN RETURN END;	(* опоздавший ответ прошлого вопроса *)
			IF ActorV.Request(s.to, m, s.ms, id) THEN s.id := id; s.phase := 2
			ELSE s.phase := 3; Answer(s.t, aRefused, m)
			END
		ELSIF s.phase = 2 THEN
			WITH m: ActorV.Timeout DO
				IF m.id = s.id THEN s.phase := 3; Answer(s.t, aTimeout, m) END
			ELSE
				IF ActorV.RequestId(m) = s.id THEN s.phase := 3; Answer(s.t, aAnswer, m) END
			END
		END
	END Receive;

	PROCEDURE (VAR v: AskSet) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		WITH s: Asker DO s.phase := 1; s.to := v.to; s.ms := v.ms; s.id := 0 END
	END Do;

	(* --- опрос на главной нити (режим нитей) ------------------------------------------------------------- *)

	PROCEDURE (p: Poller) Do;
		VAR i: INTEGER; t: Task;
	BEGIN
		FOR i := 0 TO nTasks - 1 DO
			t := tasks[i];
			IF t.waiting & ((t.count > 0) OR (t.ansKind # aNone) OR (t.stopFlag # 0)) THEN Tasks.Unpark(t) END
		END;
		IF nTasks > 0 THEN ActorV.Poll(p, 1) ELSE pollerOn := FALSE; ActorV.PollEnd END
	END Do;

	PROCEDURE EnsurePoller;
	BEGIN
		IF ~pollerOn & (ActorV.Workers() > 0) & (nTasks > 0) THEN
			IF poller = NIL THEN NEW(poller) END;
			pollerOn := TRUE; ActorV.Poll(poller, 1)
		END
	END EnsurePoller;

	PROCEDURE Add (t: Task);
		VAR n: List; i: INTEGER;
	BEGIN
		IF (tasks = NIL) OR (nTasks = LEN(tasks)) THEN
			NEW(n, 16 + nTasks * 2);
			FOR i := 0 TO nTasks - 1 DO n[i] := tasks[i] END;
			tasks := n
		END;
		tasks[nTasks] := t; INC(nTasks)
	END Add;

	PROCEDURE Remove (t: Task);
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < nTasks) & (tasks[i] # t) DO INC(i) END;
		IF i < nTasks THEN
			tasks[i] := tasks[nTasks - 1]; tasks[nTasks - 1] := NIL; DEC(nTasks)
		END
	END Remove;

	(* --- задача ----------------------------------------------------------------------------------------- *)

	PROCEDURE (t: Task) Main-, NEW, ABSTRACT;
	(** Тело задачи на её стеке: читает письма (Wait, Get), спрашивает (Ask), шлёт (Tell). Вернулась — задача кончилась,
		ящик остановлен. *)

	PROCEDURE Finish (t: Task);
		VAR r: BOOLEAN;
	BEGIN
		IF t.finished THEN RETURN END;
		t.finished := TRUE; Remove(t);
		r := ActorV.Stop(t.box)	(* дети (посредник) останавливаются первыми *)
	END Finish;

	PROCEDURE (c: Cleaner) Cleanup;
	BEGIN
		Finish(c.t)
	END Cleanup;

	PROCEDURE (t: Task) Run*;
		VAR c: Cleaner;
	BEGIN
		NEW(c); c.t := t;
		Kernel.PushTrapCleaner(c);
		t.Main;
		Kernel.PopTrapCleaner(c);
		Finish(t)
	END Run;

	PROCEDURE Register (OUT res: INTEGER);
	BEGIN
		res := ActorV.ok;
		IF boxKind = NIL THEN ActorV.RegisterKind(sBox, boxKind, res) END;
		IF (res = ActorV.ok) & (askerKind = NIL) THEN ActorV.RegisterKind(sAsker, askerKind, res) END
	END Register;

	PROCEDURE Start* (t: Task; IN parent: ActorV.Ref; mailCap: INTEGER): BOOLEAN;
	(** Заводит ящик и посредника и ставит задачу в Tasks (она начнёт на ближайшем шаге планировщика). Вызов с главной
		нити, один раз на задачу.
		Пред: t # NIL, mailCap > 0 — 20.
		Пост: TRUE — задача пущена, t.Self — её адрес; FALSE — нет памяти (ActorV.lastRes). *)
		VAR res: INTEGER; arg: Arg;
	BEGIN
		ASSERT((t # NIL) & (mailCap > 0), 20);
		Register(res); IF res # ActorV.ok THEN RETURN FALSE END;
		NEW(t.slots, mailCap); NEW(t.data, mailCap * slotMax);
		t.cap := mailCap; t.head := 0; t.count := 0; t.w := 0; t.dropped := 0; t.waiting := FALSE; t.stopFlag := 0;
		t.finished := FALSE; t.ansKind := aNone; t.tickSeq := 0;
		IF ~ActorV.SpawnWith(boxKind, parent, arg, t, t.box) THEN RETURN FALSE END;
		IF ~ActorV.SpawnWith(askerKind, t.box, arg, t, t.asker) THEN
			IF ActorV.Stop(t.box) THEN END; RETURN FALSE
		END;
		Add(t); EnsurePoller;
		Tasks.Start(t);
		RETURN TRUE
	END Start;

	PROCEDURE (t: Task) Self* (OUT r: ActorV.Ref), NEW;
	(** Адрес ящика: ему шлют письма Tell. *)
	BEGIN
		r := t.box
	END Self;

	PROCEDURE (t: Task) Stopped* (): BOOLEAN, NEW;
	BEGIN
		RETURN (t.stopFlag # 0) OR t.finished
	END Stopped;

	PROCEDURE (t: Task) Dropped* (): INTEGER, NEW;
	(** Писем отброшено: ящик полон или письмо длиннее slotMax. *)
	BEGIN
		RETURN t.dropped
	END Dropped;

	PROCEDURE Stop* (IN r: ActorV.Ref): BOOLEAN;
	(** Просит задачу остановиться: Wait и Ask вернут stopped, Main кончается сам. Пост: TRUE — адрес был жив. *)
	BEGIN
		RETURN ActorV.Stop(r)
	END Stop;

	PROCEDURE Park (t: Task);
	BEGIN
		EnsurePoller;
		t.waiting := TRUE;
		Tasks.ParkExternal;
		t.waiting := FALSE
	END Park;

	PROCEDURE (t: Task) Wait* (timeoutMs: INTEGER): INTEGER, NEW;
	(** Ждёт письма, не останавливая главный цикл и исполнитель. Пост: ok — письмо принято, его читают Get, Sender,
		RequestId; timeout — за timeoutMs мс письма нет (0 — только проверка); stopped — ящик остановлен (Stop или родитель);
		refused — нет памяти под таймер. timeoutMs < 0 — без срока. Пред: вызов из своей задачи — 20. *)
		VAR k, res, seq, id: INTEGER; tk: Tick; timer: BOOLEAN;
	BEGIN
		ASSERT(Tasks.Current() = t, 20);
		timer := FALSE; seq := 0;
		IF timeoutMs > 0 THEN
			INC(t.tickSeq); seq := t.tickSeq; tk.seq := seq;
			IF ~ActorV.After(t.box, timeoutMs, tk, id) THEN RETURN refused END;
			timer := TRUE
		END;
		LOOP
			IF t.stopFlag # 0 THEN res := stopped; EXIT END;
			k := Pop(t);
			IF k = kLetter THEN res := ok; EXIT
			ELSIF k = kTick THEN
				IF t.curRid = seq THEN res := timeout; EXIT END	(* чужие (устаревшие) Tick пропускаем *)
			ELSIF timeoutMs = 0 THEN res := timeout; EXIT
			ELSE Park(t)
			END
		END;
		IF timer & (res # timeout) THEN IF ActorV.Cancel(id) THEN END END;
		RETURN res
	END Wait;

	PROCEDURE (t: Task) Get* (VAR m: ActorV.Msg): BOOLEAN, NEW;
	(** Копия принятого письма в m, если тип m совпадает с типом письма (m — запись нужного типа заранее).
		Пост: TRUE — m заполнена; FALSE — тип другой, m не тронута. *)
	BEGIN
		IF t.curTyp # S.VAL(S.ADDRESS, Kernel.TypeOf(m)) THEN RETURN FALSE END;
		IF t.curLen > 0 THEN S.MOVE(S.ADR(t.cur), S.ADR(m), t.curLen) END;
		RETURN TRUE
	END Get;

	PROCEDURE (t: Task) Sender* (OUT r: ActorV.Ref), NEW;
	(** Отправитель принятого письма (пустой — не актор). *)
	BEGIN
		r := t.curFrom
	END Sender;

	PROCEDURE (t: Task) RequestId* (): INTEGER, NEW;
	(** Номер запроса принятого письма; 0 — обычное письмо. *)
	BEGIN
		RETURN t.curRid
	END RequestId;

	PROCEDURE (t: Task) Reply* (IN answer: ActorV.Msg): BOOLEAN, NEW;
	(** Ответ на принятое письмо-запрос (ActorV.Request) — отправителю, с номером запроса. Пост: как ActorV.ReplyTo. *)
	BEGIN
		RETURN ActorV.ReplyTo(t.curFrom, t.curRid, answer)
	END Reply;

	PROCEDURE (t: Task) Tell* (IN to: ActorV.Ref; IN m: ActorV.Msg): BOOLEAN, NEW;
	(** Как ActorV.Tell; отправитель — ящик задачи (ответ на запрос придёт ей). *)
	BEGIN
		RETURN ActorV.TellFrom(to, m, t.box)
	END Tell;

	PROCEDURE (t: Task) After* (ms: INTEGER; IN m: ActorV.Msg; OUT id: INTEGER): BOOLEAN, NEW;
	(** Через ms мс письмо m придёт самой задаче (Wait). Отмена — ActorV.Cancel(id). *)
	BEGIN
		RETURN ActorV.After(t.box, ms, m, id)
	END After;

	PROCEDURE (t: Task) Ask* (IN to: ActorV.Ref; IN q: ActorV.Msg; ms: INTEGER; VAR a: ActorV.Msg): INTEGER, NEW;
	(** Вопрос с ожиданием ответа (to отвечает ActorV.Reply или Task.Reply); задача спит в Tasks, остальное работает.
		Пост: ok — ответ в a (тип a совпал с типом ответа); timeout — ответа нет за ms мс; wrongType — ответ другого типа;
		refused — вопрос не принят (мёртвый адресат, нет памяти, ответ длиннее slotMax); stopped — ящик остановлен.
		Письма, пришедшие за время ожидания, ждут в Wait. Пред: вызов из своей задачи — 20. *)
		VAR set: AskSet; res: INTEGER;
	BEGIN
		ASSERT(Tasks.Current() = t, 20);
		ActorV.SpinLock(t.w); t.ansKind := aNone; ActorV.SpinUnlock(t.w);
		set.to := to; set.ms := ms;
		IF ~ActorV.With(t.asker, set) THEN RETURN refused END;
		IF ~ActorV.Tell(t.asker, q) THEN RETURN refused END;
		WHILE (t.ansKind = aNone) & (t.stopFlag = 0) DO Park(t) END;
		IF t.ansKind = aNone THEN RETURN stopped END;
		CASE t.ansKind OF
		| aAnswer:
			IF t.ansTyp = S.VAL(S.ADDRESS, Kernel.TypeOf(a)) THEN
				IF t.ansLen > 0 THEN S.MOVE(S.ADR(t.ans), S.ADR(a), t.ansLen) END;
				res := ok
			ELSE res := wrongType
			END
		| aTimeout: res := timeout
		ELSE res := refused
		END;
		t.ansKind := aNone;
		RETURN res
	END Ask;

END ActorVTask.

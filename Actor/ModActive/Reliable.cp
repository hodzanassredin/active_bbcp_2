MODULE ActorReliable;
(** Надёжная доставка писем между узлами поверх ActorNet.

	ActorNet доставляет письмо не более одного раза: потерянный кадр не
	повторяется. Этого довольно, когда повтор делает само приложение (сага,
	запрос с тайм-аутом). Тому, кому нужно «дошло, и ровно один раз»,
	служит эта пара акторов — её ставят на те связи, где это нужно, а
	транспорт остаётся прежним.

	Отправитель (Sender) нумерует письма связи и держит неподтверждённые в
	окне: кадр несёт воплощение отправителя epoch, номер seq и нижний край
	окна base. Раз в retryTicks тиков он шлёт неподтверждённое снова, пока
	не придёт подтверждение или не выйдет maxRetries повторов.

	Получатель (Receiver) ведёт по каждому отправителю ожидаемый номер:
	письмо с ним отдаётся адресату target, меньший номер — дубль, больший
	— пропуск (кадр отбрасывается, отправитель повторит). Письма одной
	связи адресат получает по порядку и по одному разу. На каждый кадр
	получатель отвечает подтверждением: «получено всё до номера next».

	Границы памяти. Окно отправителя — не больше maxWindow писем; письмо
	сверх окна возвращается владельцу письмом Undelivered (full). Письмо,
	не подтверждённое за maxRetries повторов, отправитель бросает,
	возвращает владельцу (lost) и сдвигает base: получатель не ждёт
	брошенного номера. Получатель помнит не больше maxLinks отправителей;
	кадр от лишнего отбрасывается без подтверждения.

	Границы гарантии. Память получателя — в его ОЗУ: получатель, поднятый
	заново, начинает с края окна отправителя, и письмо, доставленное до
	падения, но не подтверждённое, придёт ещё раз. Стойкому эффекту нужен
	номер операции в журнале адресата (так сделано в ObxCluster).
	Отправитель, поднятый заново, начинает новое воплощение: его epoch
	больше прежнего, если воплощение узла (ActorNet.Node.incarnation)
	растёт от запуска к запуску процесса, — это условие владельца узла.
	Письма прежнего воплощения, не подтверждённые к падению, потеряны.

	Часы: tickMs > 0 — свои (Services), tickMs = 0 — тики шлёт владелец
	(Tick), так идут детерминированные прогоны. *)

	IMPORT Services, Stores, ActorCore, ActorNet;

	CONST
		maxWindow* = 256;	(** предел окна отправителя *)
		maxLinks* = 64;	(** стольких отправителей помнит получатель *)
		(** причина возврата письма (Undelivered.reason) *)
		full* = 1;	(** окно отправителя полно *)
		lost* = 2;	(** подтверждение не пришло за maxRetries повторов *)
		(** переключатели мутаций — только для тестов *)
		mutNoDedup* = 0;	(** получатель отдаёт адресату и дубли *)
		mutNoRetry* = 1;	(** отправитель не повторяет *)
		mutNoOrder* = 2;	(** получатель отдаёт письмо с номером больше ожидаемого *)
		mutNoEpoch* = 3;	(** получатель не замечает нового воплощения отправителя *)
		mutNoBase* = 4;	(** получатель не сдвигает ожидаемый номер по краю окна отправителя *)
		epochShift = 20;	(* воплощение узла в старших разрядах epoch, счётчик отправителей — в младших *)

	TYPE
		Name = ActorCore.Name;

		(** Письмо владельцу отправителя: m не доставлено. *)
		Undelivered* = POINTER TO RECORD (ActorCore.Msg)
			m*: ActorNet.Msg;
			reason*: INTEGER	(** full или lost *)
		END;

		(* кадр связи: письмо m от from с номером seq; base — нижний край окна отправителя *)
		Env = POINTER TO RECORD (ActorNet.Msg)
			epoch, seq, base: LONGINT; from: ActorCore.Ref; m: ActorNet.Msg
		END;
		(* подтверждение: получены все номера воплощения epoch до next *)
		Ack = POINTER TO RECORD (ActorNet.Msg) epoch, next: LONGINT END;

		Post = POINTER TO RECORD (ActorCore.Msg) m: ActorNet.Msg END;
		TickMsg = POINTER TO RECORD (ActorCore.Msg) END;

		Clock = POINTER TO RECORD (Services.Action) to: ActorCore.Ref; ms: INTEGER; dead: BOOLEAN END;

		Slot = RECORD
			m: ActorNet.Msg; from: ActorCore.Ref;
			age, tries: INTEGER;	(* тиков с последней отправки; сделано повторов *)
			gone: BOOLEAN	(* брошено: подтверждения ждать незачем *)
		END;

		(** Отправитель связи. Счётчики меняет только его актор. *)
		Sender* = POINTER TO LIMITED RECORD
			ref-: ActorCore.Ref;	(** адрес актора-отправителя *)
			window-, retryTicks-, maxRetries-: INTEGER;
			epoch-: LONGINT;	(** воплощение отправителя *)
			accepted-, acked-, resent-, undelivered-: LONGINT;	(** принято в окно, подтверждено, повторено, возвращено владельцу *)
			pending-: INTEGER;	(** писем в окне сейчас *)
			to, owner: ActorCore.Ref; tickMs: INTEGER
		END;

		Link = RECORD
			used: BOOLEAN; node, name: Name;
			epoch, expected: LONGINT
		END;

		(** Получатель: все связи к одному адресату. Счётчики меняет только его актор. *)
		Receiver* = POINTER TO LIMITED RECORD
			ref-: ActorCore.Ref;	(** адрес актора-получателя: его пропуск отдают отправителям *)
			delivered-, duplicates-, gaps-, stale-, refused-: LONGINT;	(** отдано адресату; дублей; пропусков; кадров прежнего воплощения; кадров сверх maxLinks *)
			links-: INTEGER;	(** отправителей в памяти *)
			target: ActorCore.Ref
		END;

		Out = POINTER TO RECORD (ActorCore.Actor)
			s: Sender;
			base, next: LONGINT;	(* окно: номера [base, next) *)
			slot: POINTER TO ARRAY OF Slot;
			clock: Clock
		END;

		In = POINTER TO RECORD (ActorCore.Actor)
			r: Receiver;
			link: ARRAY maxLinks OF Link
		END;

	VAR
		mutations*: SET;	(** порчи для тестов; в работе пусто *)
		pendingS: Sender; pendingR: Receiver;
		senders: INTEGER;	(* отправителей, созданных в этом процессе *)

	(* --- кадры ------------------------------------------------------------------ *)

	PROCEDURE (e: Env) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteLong(e.epoch); wr.WriteLong(e.seq); wr.WriteLong(e.base);
		ActorNet.WriteRef(wr, e.from); ActorNet.WriteMsg(wr, e.m)
	END Write;

	PROCEDURE (e: Env) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadLong(e.epoch); rd.ReadLong(e.seq); rd.ReadLong(e.base);
		ActorNet.ReadRef(rd, e.from); ActorNet.ReadMsg(rd, e.m)
	END Read;

	PROCEDURE (a: Ack) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteLong(a.epoch); wr.WriteLong(a.next)
	END Write;

	PROCEDURE (a: Ack) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadLong(a.epoch); rd.ReadLong(a.next)
	END Read;

	PROCEDURE (k: Clock) Do;
		VAR t: TickMsg;
	BEGIN
		IF ~k.dead THEN
			NEW(t); ActorCore.Tell(k.to, t);
			Services.DoLater(k, Services.Ticks() + k.ms)
		END
	END Do;

	(* --- отправитель ------------------------------------------------------------ *)

	PROCEDURE (o: Out) Transmit (c: ActorCore.Context; seq: LONGINT), NEW;
		VAR e: Env; i: INTEGER;
	BEGIN
		i := SHORT(seq MOD o.s.window);
		NEW(e); e.epoch := o.s.epoch; e.seq := seq; e.base := o.base;
		e.from := o.slot[i].from; e.m := o.slot[i].m;
		o.slot[i].age := 0;
		c.Tell(o.s.to, e)
	END Transmit;

	PROCEDURE (o: Out) Return (m: ActorNet.Msg; reason: INTEGER), NEW;
		VAR u: Undelivered;
	BEGIN
		INC(o.s.undelivered);
		IF o.s.owner # NIL THEN
			NEW(u); u.m := m; u.reason := reason; o.s.owner.Post(u, o.s.ref)
		END
	END Return;

	PROCEDURE (o: Out) Trim, NEW;
	(* Край окна проходит брошенные номера: ждать их подтверждения незачем. *)
		VAR i: INTEGER;
	BEGIN
		i := SHORT(o.base MOD o.s.window);
		WHILE (o.base < o.next) & o.slot[i].gone DO
			o.slot[i].gone := FALSE; INC(o.base); DEC(o.s.pending);
			i := SHORT(o.base MOD o.s.window)
		END
	END Trim;

	PROCEDURE (o: Out) OnPost (c: ActorCore.Context; p: Post), NEW;
		VAR i: INTEGER;
	BEGIN
		IF o.next - o.base >= o.s.window THEN o.Return(p.m, full)
		ELSE
			i := SHORT(o.next MOD o.s.window);
			o.slot[i].m := p.m; o.slot[i].from := c.Sender(); o.slot[i].tries := 0; o.slot[i].gone := FALSE;
			INC(o.next); INC(o.s.accepted); INC(o.s.pending);
			o.Transmit(c, o.next - 1)
		END
	END OnPost;

	PROCEDURE (o: Out) OnAck (a: Ack), NEW;
		VAR i: INTEGER;
	BEGIN
		IF (a.epoch # o.s.epoch) OR (a.next <= o.base) OR (a.next > o.next) THEN RETURN END;
		WHILE o.base < a.next DO
			i := SHORT(o.base MOD o.s.window);
			IF ~o.slot[i].gone THEN INC(o.s.acked) END;
			o.slot[i].m := NIL; o.slot[i].from := NIL; o.slot[i].gone := FALSE;
			INC(o.base); DEC(o.s.pending)
		END;
		o.Trim
	END OnAck;

	PROCEDURE (o: Out) OnTick (c: ActorCore.Context), NEW;
		VAR seq: LONGINT; i: INTEGER; m: ActorNet.Msg;
	BEGIN
		seq := o.base;
		WHILE seq < o.next DO
			i := SHORT(seq MOD o.s.window);
			IF ~o.slot[i].gone THEN
				INC(o.slot[i].age);
				IF o.slot[i].age >= o.s.retryTicks THEN
					IF o.slot[i].tries >= o.s.maxRetries THEN
						m := o.slot[i].m;
						o.slot[i].gone := TRUE; o.slot[i].m := NIL; o.slot[i].from := NIL;
						o.Return(m, lost)
					ELSIF ~(mutNoRetry IN mutations) THEN
						INC(o.slot[i].tries); INC(o.s.resent);
						o.Transmit(c, seq)
					END
				END
			END;
			INC(seq)
		END;
		o.Trim
	END OnTick;

	PROCEDURE (o: Out) Receive* (c: ActorCore.Context; m: ActorCore.Msg);
	BEGIN
		WITH m: Post DO o.OnPost(c, m)
		| m: Ack DO o.OnAck(m)
		| m: TickMsg DO o.OnTick(c)
		| m: ActorCore.Started DO
			IF o.s.tickMs > 0 THEN
				NEW(o.clock); o.clock.to := o.s.ref; o.clock.ms := o.s.tickMs;
				Services.DoLater(o.clock, Services.Ticks() + o.s.tickMs)
			END
		ELSE
			IF (m IS ActorCore.Stopping) OR (m IS ActorCore.Stopped) THEN
				IF o.clock # NIL THEN o.clock.dead := TRUE END
			END
		END
	END Receive;

	PROCEDURE NewOut (): ActorCore.Actor;
		VAR o: Out;
	BEGIN
		NEW(o); o.s := pendingS; o.base := 0; o.next := 0;
		NEW(o.slot, o.s.window);
		RETURN o
	END NewOut;

	PROCEDURE NewSender* (node: ActorNet.Node; IN name: ARRAY OF CHAR; to, owner: ActorCore.Ref;
		window, retryTicks, maxRetries, tickMs: INTEGER): Sender;
	(** Отправитель связи name узла node к получателю to (адрес из пропуска
		актора Receiver.ref). Пред: node # NIL, to # NIL — 20; 0 < window <=
		maxWindow — 21; retryTicks > 0, maxRetries >= 0, tickMs >= 0 — 22;
		актора "<узел>/$out.<name>" нет — трап Spawn 24. Пост: корневой актор
		"<узел>/$out.<name>" работает; письма, которые не удалось доставить,
		получит owner (NIL — никто). Воплощение отправителя новое: больше
		прежних этого процесса и, если воплощение узла растёт от запуска к
		запуску, больше прежних запусков. *)
		VAR s: Sender; full: Name;
	BEGIN
		ASSERT((node # NIL) & (to # NIL), 20);
		ASSERT((window > 0) & (window <= maxWindow), 21);
		ASSERT((retryTicks > 0) & (maxRetries >= 0) & (tickMs >= 0), 22);
		NEW(s); s.to := to; s.owner := owner; s.window := window;
		s.retryTicks := retryTicks; s.maxRetries := maxRetries; s.tickMs := tickMs;
		INC(senders); s.epoch := ASH(node.incarnation, epochShift) + senders;
		pendingS := s;
		full := node.name$ + "/$out." + name$;
		s.ref := ActorCore.Spawn(NIL, ActorCore.NewProps(NewOut), full);
		pendingS := NIL;
		RETURN s
	END NewSender;

	PROCEDURE Send* (s: Sender; m: ActorNet.Msg; from: ActorCore.Ref);
	(** Пред: s # NIL — 20; m # NIL — 21. Пост: письмо m от имени from
		(может быть NIL) отдано отправителю: оно дойдёт до адресата один раз
		и в порядке вызовов Send, либо вернётся владельцу письмом
		Undelivered. Не ждёт. *)
		VAR p: Post;
	BEGIN
		ASSERT(s # NIL, 20); ASSERT(m # NIL, 21);
		NEW(p); p.m := m; s.ref.Post(p, from)
	END Send;

	PROCEDURE Tick* (s: Sender);
	(** Тик от владельца (tickMs = 0): отправитель считает время до повтора.
		Пред: s # NIL — 20. *)
		VAR t: TickMsg;
	BEGIN
		ASSERT(s # NIL, 20);
		NEW(t); ActorCore.Tell(s.ref, t)
	END Tick;

	PROCEDURE StopSender* (s: Sender);
	(** Пред: s # NIL — 20. Пост: актор отправителя остановлен; письма в окне
		брошены без возврата. *)
	BEGIN
		ASSERT(s # NIL, 20);
		ActorCore.StopActor(s.ref)
	END StopSender;

	(* --- получатель ------------------------------------------------------------- *)

	PROCEDURE (a: In) Find (IN node, name: ARRAY OF CHAR): INTEGER, NEW;
	(* Пост: место связи отправителя; нет — новое место; мест нет — -1. *)
		VAR i, free: INTEGER;
	BEGIN
		free := -1; i := 0;
		WHILE (i < maxLinks) & ~(a.link[i].used & (a.link[i].node = node) & (a.link[i].name = name)) DO
			IF ~a.link[i].used & (free < 0) THEN free := i END;
			INC(i)
		END;
		IF i < maxLinks THEN RETURN i END;
		IF free >= 0 THEN
			a.link[free].used := TRUE; a.link[free].node := node$; a.link[free].name := name$;
			a.link[free].epoch := -1; a.link[free].expected := 0;
			INC(a.r.links)
		END;
		RETURN free
	END Find;

	PROCEDURE (a: In) OnEnv (c: ActorCore.Context; e: Env), NEW;
		VAR s: ActorCore.Ref; i: INTEGER; k: Ack;
	BEGIN
		s := c.Sender();
		IF (s = NIL) OR (e.m = NIL) OR (e.seq < 0) OR (e.base < 0) THEN RETURN END;
		i := a.Find(s.node, s.name);
		IF i < 0 THEN INC(a.r.refused); RETURN END;
		IF e.epoch < a.link[i].epoch THEN INC(a.r.stale); RETURN END;
		IF e.epoch > a.link[i].epoch THEN	(* новое воплощение отправителя: счёт с его края *)
			IF (a.link[i].epoch < 0) OR ~(mutNoEpoch IN mutations) THEN a.link[i].expected := e.base END;
			a.link[i].epoch := e.epoch
		END;
		IF (e.base > a.link[i].expected) & ~(mutNoBase IN mutations) THEN	(* отправитель бросил номера до base *)
			a.link[i].expected := e.base
		END;
		IF e.seq = a.link[i].expected THEN
			INC(a.link[i].expected); INC(a.r.delivered);
			a.r.target.Post(e.m, e.from)
		ELSIF e.seq < a.link[i].expected THEN
			INC(a.r.duplicates);
			IF mutNoDedup IN mutations THEN a.r.target.Post(e.m, e.from) END
		ELSE
			INC(a.r.gaps);
			IF mutNoOrder IN mutations THEN
				a.link[i].expected := e.seq + 1; a.r.target.Post(e.m, e.from)
			END
		END;
		NEW(k); k.epoch := a.link[i].epoch; k.next := a.link[i].expected;
		c.Respond(k)
	END OnEnv;

	PROCEDURE (a: In) Receive* (c: ActorCore.Context; m: ActorCore.Msg);
	BEGIN
		WITH m: Env DO a.OnEnv(c, m) ELSE END
	END Receive;

	PROCEDURE NewIn (): ActorCore.Actor;
		VAR a: In;
	BEGIN
		NEW(a); a.r := pendingR; RETURN a
	END NewIn;

	PROCEDURE NewReceiver* (node: ActorNet.Node; IN name: ARRAY OF CHAR; target: ActorCore.Ref): Receiver;
	(** Получатель name узла node с адресатом target. Пред: node # NIL,
		target # NIL — 20; актора "<узел>/$in.<name>" нет — трап Spawn 24.
		Пост: корневой актор "<узел>/$in.<name>" работает; его пропуск
		(ActorNet.Export(node, r.ref, cap)) отдают отправителям. *)
		VAR r: Receiver; full: Name;
	BEGIN
		ASSERT((node # NIL) & (target # NIL), 20);
		NEW(r); r.target := target;
		pendingR := r;
		full := node.name$ + "/$in." + name$;
		r.ref := ActorCore.Spawn(NIL, ActorCore.NewProps(NewIn), full);
		pendingR := NIL;
		RETURN r
	END NewReceiver;

	PROCEDURE StopReceiver* (r: Receiver);
	(** Пред: r # NIL — 20. Пост: актор получателя остановлен; память о
		связях потеряна. *)
	BEGIN
		ASSERT(r # NIL, 20);
		ActorCore.StopActor(r.ref)
	END StopReceiver;

END ActorReliable.

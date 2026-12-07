MODULE RaftVNode;
(** Узел Raft — актор нового ядра ActorV (ADR 0091).

	Водитель автомата RaftCore на ActorV: состояние узла — вид с указателями
	(ядро Raft, автомат, ожидания клиентов), входы — письма без указателей. После каждого входа
	водитель выполняет Ready: сохранить (RaftStorage.Save), отправить, применить (RaftSm.Sessions),
	ответить клиентам, Advance.

	Письма Raft между узлами — кадры байтов. Узел отдаёт кадр проводу Config.wire (Wire.Send, номер
	соседа); провод доставляет его узлу-получателю вызовом Deliver. Кадр кладётся в очередь узла под
	замком и будит актор письмом, поэтому Deliver можно звать с любой нити. Провод в памяти — в тестах
	(Raft_devVNode), провод TCP — у процессов.

	Клиент шлёт Propose (сеанс RaftSm: client > 0, seq > 0) или Query письмом из своего Receive; ответ
	Reply уходит отправителю: ok — команда применена на этом узле (результат автомата в data);
	notLeader — подсказка leader; lost — под индексом команды чужая запись, повторить с тем же
	номером; tooBig — результат длиннее bodyCap. Тело команды и ответа — до bodyCap байтов в письме.

	Часы: Config.tickMs > 0 — таймер ActorV.After; 0 — тики шлёт владелец (Tick). Отказ хранилища:
	узел останавливает себя (broken), поднимают его новым Start из того же хранилища. Состав — в
	ядре (AddServer/RemoveServer, исполняет лидер). *)

	IMPORT ActorV, Core := RaftCore, RaftSm, RaftStorage;

	CONST
		(** Reply.res *)
		ok* = 0;
		notLeader* = 1;
		lost* = 2;
		tooBig* = 3;
		bodyCap* = 3968;	(** наибольшее тело команды, чтения и ответа, байт *)
		(** переключатели мутаций — только для тестов *)
		mutSendFirst* = 0;	(** отправить письма до сохранения *)
		mutEarlyReply* = 1;	(** ответить клиенту сразу, до фиксации *)
		mutLocalQuery* = 2;	(** Query отвечает любой узел по своей копии *)
		mutFrameNoCheck* = 3;	(** кадр не проверяется на «кому» и вид *)
		mutStopAny* = 4;	(** Stopping любого воплощения снимает running текущего *)
		confAdd = 1; confRemove = 2;
		maxEnts = 65536;
		frameHead = 48;

	TYPE
		Bytes* = Core.Bytes;

		(** Провод: доставляет кадр узлу номер to (тем, что вызовет у него Deliver). *)
		Wire* = POINTER TO ABSTRACT RECORD END;

		Tracer* = POINTER TO ABSTRACT RECORD END;

		Config* = POINTER TO ConfigDesc;

		Frame = POINTER TO RECORD b: Bytes; len: INTEGER; next: Frame END;

		Waiter = POINTER TO RECORD
			read: BOOLEAN;
			index, client, seq, ctx, tag, term, blen: INTEGER;
			body: Bytes;
			to: ActorV.Ref;
			next: Waiter
		END;

		ConfigDesc* = RECORD
			ref-: ActorV.Ref;	(** адрес актора последнего Start *)
			id-, n-: INTEGER;	(** номер узла, начальное число избирателей 0 .. n-1 *)
			wire*: Wire;
			storage*: RaftStorage.Storage;
			newSm*: PROCEDURE (): RaftSm.StateMachine;
			electionTicks*, tickMs*, sessionExpiry*, compactEvery*: INTEGER;
			seed*: LONGINT;
			tracer*: Tracer;
			nd-: Core.Node;	(** ядро последнего воплощения; NIL до Started *)
			sm-: RaftSm.Sessions;
			broken-, running-: BOOLEAN;
			starts-, frames-, badFrames-: INTEGER;	(** воплощений; кадров принято; отвергнуто *)
			lock: INTEGER;
			head, tail: Frame;
			out: Bytes
		END;

		(** Письма клиента и узла. *)
		Propose* = RECORD (ActorV.Msg)
			client*, seq*, len*, pad: INTEGER;	(* длина записи кратна 8: раскладка i386 = amd64 *)
			body*: ARRAY bodyCap OF BYTE
		END;
		Query* = RECORD (ActorV.Msg)
			tag*, len*: INTEGER;
			body*: ARRAY bodyCap OF BYTE
		END;
		Reply* = RECORD (ActorV.Msg)
			res*, tag*, leader*, index*, len*, client*: INTEGER;	(** tag — Propose.seq или Query.tag; client — Propose.client, у Query 0 *)
			data*: ARRAY bodyCap OF BYTE
		END;
		Beat = RECORD (ActorV.Msg) END;
		Conf = RECORD (ActorV.Msg) op, id: INTEGER END;
		Inbox = RECORD (ActorV.Msg) END;

		Node = RECORD (ActorV.State)
			cfg: Config;
			nd: Core.Node;
			sm: RaftSm.Sessions;
			waits: Waiter;
			ctx: INTEGER;
			self: ActorV.Ref
		END;

	VAR
		mutations*: SET;
		tracer*: Tracer;
		kind: ActorV.Kind;
		none: ActorV.Ref;

	PROCEDURE (w: Wire) Send* (from, to: INTEGER; IN b: ARRAY OF BYTE; len: INTEGER), NEW, ABSTRACT;
	(** Кадр b[0 .. len-1] от узла from узлу to; потеря допустима. *)

	PROCEDURE (t: Tracer) Applied* (id, index: INTEGER; IN e: Core.Entry), NEW, ABSTRACT;

	PROCEDURE (IN m: Propose) Used* (): INTEGER;
	BEGIN RETURN 16 + m.len END Used;

	PROCEDURE (IN m: Query) Used* (): INTEGER;
	BEGIN RETURN 8 + m.len END Used;

	PROCEDURE (IN m: Reply) Used* (): INTEGER;
	BEGIN RETURN 24 + m.len END Used;

	(* --- кадр ----------------------------------------------------------------- *)

	PROCEDURE Room (c: Config; n: INTEGER);
		VAR nb: Bytes; k, sz: INTEGER;
	BEGIN
		IF (c.out = NIL) OR (LEN(c.out^) < n) THEN
			sz := 4096; WHILE sz < n DO sz := sz * 2 END;
			NEW(nb, sz);
			IF c.out # NIL THEN FOR k := 0 TO LEN(c.out^) - 1 DO nb[k] := c.out[k] END END;
			c.out := nb
		END
	END Room;

	PROCEDURE Byte (v: INTEGER): BYTE;
	(* v MOD 256 как BYTE со знаком: 128 .. 255 — отрицательные, иначе SHORT — трап 134 *)
	BEGIN
		v := v MOD 256; IF v > 127 THEN DEC(v, 256) END;
		RETURN SHORT(SHORT(v))
	END Byte;

	PROCEDURE PutInt (c: Config; VAR p: INTEGER; x: INTEGER);
	BEGIN
		Room(c, p + 4);
		c.out[p] := Byte(x); c.out[p + 1] := Byte(x DIV 256);
		c.out[p + 2] := Byte(x DIV 10000H); c.out[p + 3] := Byte(ASH(x, -24));
		INC(p, 4)
	END PutInt;

	PROCEDURE PutBytes (c: Config; VAR p: INTEGER; b: Bytes);
		VAR k: INTEGER;
	BEGIN
		IF b = NIL THEN PutInt(c, p, -1)
		ELSE
			PutInt(c, p, LEN(b^)); Room(c, p + LEN(b^));
			FOR k := 0 TO LEN(b^) - 1 DO c.out[p + k] := b[k] END;
			INC(p, LEN(b^))
		END
	END PutBytes;

	PROCEDURE SetToInt (s: SET): INTEGER;
		VAR i, x: INTEGER;
	BEGIN
		x := 0; FOR i := 0 TO Core.maxNodes - 1 DO IF i IN s THEN x := x + ASH(1, i) END END;
		RETURN x
	END SetToInt;

	PROCEDURE IntToSet (x: INTEGER): SET;
		VAR i: INTEGER; s: SET;
	BEGIN
		s := {}; FOR i := 0 TO Core.maxNodes - 1 DO IF ASH(x, -i) MOD 2 # 0 THEN INCL(s, i) END END;
		RETURN s
	END IntToSet;

	PROCEDURE Encode (c: Config; m: Core.Msg): INTEGER;
		VAR p, k: INTEGER;
	BEGIN
		p := 0;
		PutInt(c, p, m.kind); PutInt(c, p, m.from); PutInt(c, p, m.to); PutInt(c, p, m.term);
		PutInt(c, p, m.index); PutInt(c, p, m.logTerm); PutInt(c, p, m.commit);
		IF m.ok THEN PutInt(c, p, 1) ELSE PutInt(c, p, 0) END;
		PutInt(c, p, m.match); PutInt(c, p, m.ctx); PutInt(c, p, SetToInt(m.voters)); PutInt(c, p, SetToInt(m.learners));
		ASSERT(p = frameHead, 100);
		PutInt(c, p, m.n);
		FOR k := 0 TO m.n - 1 DO
			PutInt(c, p, m.ents[k].term); PutInt(c, p, m.ents[k].kind); PutInt(c, p, m.ents[k].node);
			PutBytes(c, p, m.ents[k].data)
		END;
		PutBytes(c, p, m.snap);
		RETURN p
	END Encode;

	PROCEDURE GetInt (IN b: ARRAY OF BYTE; len: INTEGER; VAR p: INTEGER; VAR good: BOOLEAN): INTEGER;
		VAR x: INTEGER;
	BEGIN
		IF ~good OR (p + 4 > len) THEN good := FALSE; RETURN 0 END;
		x := b[p] MOD 256 + b[p + 1] MOD 256 * 100H + b[p + 2] MOD 256 * 10000H + ASH(LONG(b[p + 3]), 24);
		INC(p, 4); RETURN x
	END GetInt;

	PROCEDURE GetBytes (IN b: ARRAY OF BYTE; len: INTEGER; VAR p: INTEGER; VAR good: BOOLEAN): Bytes;
		VAR n, k: INTEGER; r: Bytes;
	BEGIN
		n := GetInt(b, len, p, good);
		IF ~good OR (n = -1) THEN RETURN NIL END;
		IF (n <= 0) OR (p + n > len) THEN good := FALSE; RETURN NIL END;	(* длины 0 кодер не даёт: NEW(r, 0) — трап *)
		NEW(r, n); FOR k := 0 TO n - 1 DO r[k] := b[p + k] END;
		INC(p, n); RETURN r
	END GetBytes;

	PROCEDURE Decode (IN b: ARRAY OF BYTE; len: INTEGER; OUT m: Core.Msg): BOOLEAN;
		VAR p, k: INTEGER; good: BOOLEAN;
	BEGIN
		NEW(m); p := 0; good := TRUE;
		m.kind := GetInt(b, len, p, good); m.from := GetInt(b, len, p, good); m.to := GetInt(b, len, p, good);
		m.term := GetInt(b, len, p, good); m.index := GetInt(b, len, p, good); m.logTerm := GetInt(b, len, p, good);
		m.commit := GetInt(b, len, p, good); m.ok := GetInt(b, len, p, good) # 0;
		m.match := GetInt(b, len, p, good); m.ctx := GetInt(b, len, p, good);
		m.voters := IntToSet(GetInt(b, len, p, good)); m.learners := IntToSet(GetInt(b, len, p, good));
		m.n := GetInt(b, len, p, good);
		IF ~good OR (m.n < 0) OR (m.n > maxEnts) OR (m.n > (len - p) DIV 16) THEN RETURN FALSE END;
		IF m.n > 0 THEN NEW(m.ents, m.n) END;
		k := 0;
		WHILE good & (k < m.n) DO
			m.ents[k].term := GetInt(b, len, p, good); m.ents[k].kind := GetInt(b, len, p, good);
			m.ents[k].node := GetInt(b, len, p, good); m.ents[k].data := GetBytes(b, len, p, good); INC(k)
		END;
		m.snap := GetBytes(b, len, p, good);
		RETURN good & (p = len)
	END Decode;

	(* --- ответы ----------------------------------------------------------------- *)

	PROCEDURE Answer (IN to: ActorV.Ref; client, tag, res, leader, index: INTEGER; data: Bytes);
		VAR r: Reply; k: INTEGER;
	BEGIN
		IF ~ActorV.Same(to, none) THEN
			r.res := res; r.tag := tag; r.client := client; r.leader := leader; r.index := index; r.len := 0;
			IF data # NIL THEN
				IF LEN(data^) > bodyCap THEN r.res := tooBig
				ELSE r.len := LEN(data^); FOR k := 0 TO r.len - 1 DO r.data[k] := data[k] END
				END
			END;
			IF ActorV.Tell(to, r) THEN END
		END
	END Answer;

	PROCEDURE Copy (IN b: ARRAY OF BYTE; len: INTEGER): Bytes;
		VAR r: Bytes; k: INTEGER;
	BEGIN
		IF len <= 0 THEN RETURN NIL END;	(* NEW(r, 0) — трап 134 *)
		NEW(r, len); FOR k := 0 TO len - 1 DO r[k] := b[k] END; RETURN r
	END Copy;

	PROCEDURE (VAR a: Node) Applied (k: INTEGER; data, out: Bytes), NEW;
		VAR w, p, nx: Waiter; cl, sq: INTEGER;
	BEGIN
		RaftSm.Decode(data, cl, sq);
		p := NIL; w := a.waits;
		WHILE w # NIL DO
			nx := w.next;
			IF ~w.read & (w.index = k) THEN
				IF (cl = w.client) & (sq = w.seq) THEN Answer(w.to, w.client, w.tag, ok, a.cfg.id, k, out)
				ELSE Answer(w.to, w.client, w.tag, lost, a.nd.leader, k, NIL)
				END;
				IF p = NIL THEN a.waits := nx ELSE p.next := nx END
			ELSE p := w
			END;
			w := nx
		END
	END Applied;

	PROCEDURE (VAR a: Node) Settle (snapIndex: INTEGER), NEW;
		VAR w, p, nx: Waiter; done: BOOLEAN; empty: ARRAY 1 OF BYTE; d: Bytes;
	BEGIN
		p := NIL; w := a.waits;
		WHILE w # NIL DO
			nx := w.next; done := FALSE;
			IF w.read THEN
				IF (w.index >= 0) & (a.nd.applied >= w.index) THEN
					IF w.body = NIL THEN d := a.sm.sm.Query(empty, 0) ELSE d := a.sm.sm.Query(w.body, w.blen) END;
					Answer(w.to, 0, w.tag, ok, a.cfg.id, w.index, d); done := TRUE
				ELSIF (w.index < 0) & ((a.nd.role # Core.leader) OR (a.nd.term # w.term)) THEN
					Answer(w.to, 0, w.tag, notLeader, a.nd.leader, 0, NIL); done := TRUE
				END
			ELSIF w.index <= snapIndex THEN Answer(w.to, w.client, w.tag, lost, a.nd.leader, w.index, NIL); done := TRUE
			END;
			IF done THEN IF p = NIL THEN a.waits := nx ELSE p.next := nx END ELSE p := w END;
			w := nx
		END
	END Settle;

	(* --- Ready ------------------------------------------------------------------ *)

	PROCEDURE (VAR a: Node) Send (m: Core.Msg), NEW;
		VAR nx: Core.Msg; len: INTEGER;
	BEGIN
		WHILE m # NIL DO
			nx := m.next; m.next := NIL;
			IF (m.to >= 0) & (m.to < Core.maxNodes) & (m.to # a.cfg.id) & (a.cfg.wire # NIL) THEN
				len := Encode(a.cfg, m); a.cfg.wire.Send(a.cfg.id, m.to, a.cfg.out, len)
			END;
			m := nx
		END
	END Send;

	PROCEDURE (VAR a: Node) Break, NEW;
	BEGIN
		a.cfg.broken := TRUE; a.cfg.running := FALSE;
		IF ActorV.Stop(a.self) THEN END
	END Break;

	PROCEDURE (VAR a: Node) Pump, NEW;
		VAR r: Core.Ready; nd: Core.Node; k, j, res, snapIndex: INTEGER; first, dup: BOOLEAN; e: Core.Entry;
			out, snap: Bytes; w: Waiter;
	BEGIN
		nd := a.nd; snapIndex := -1;
		WHILE ~a.cfg.broken & Core.HasReady(nd) DO
			Core.GetReady(nd, r);
			first := r.syncFirst & ~(mutSendFirst IN mutations);
			IF ~first THEN a.Send(r.msgs) END;
			a.cfg.storage.Save(nd, r, res);
			IF res # RaftStorage.ok THEN a.Break; RETURN END;
			IF first THEN a.Send(r.msgs) END;
			IF r.snap # NIL THEN a.sm.Restore(r.snap); snapIndex := r.snapIndex END;
			FOR k := r.applyLo TO r.applyHi DO
				Core.EntryAt(nd, k, e);
				a.sm.Apply(k, e.term, e.data, out, dup);
				IF a.cfg.tracer # NIL THEN a.cfg.tracer.Applied(a.cfg.id, k, e)
				ELSIF tracer # NIL THEN tracer.Applied(a.cfg.id, k, e)
				END;
				a.Applied(k, e.data, out)
			END;
			FOR j := 0 TO r.nreads - 1 DO
				w := a.waits;
				WHILE (w # NIL) & ~(w.read & (w.ctx = r.reads[j].ctx)) DO w := w.next END;
				IF w # NIL THEN w.index := r.reads[j].index END
			END;
			Core.Advance(nd, r);
			IF (a.cfg.compactEvery > 0) & (nd.applied = nd.commit) & (nd.applied - nd.snapIndex >= a.cfg.compactEvery) THEN
				snap := a.sm.Snapshot(); Core.Compact(nd, nd.applied, snap);
				a.cfg.storage.Compact(nd.snapIndex, nd.snapTerm, snap, nd.snapVoters, nd.snapLearners, res);
				IF res # RaftStorage.ok THEN a.Break; RETURN END
			END
		END;
		IF ~a.cfg.broken THEN a.Settle(snapIndex) END
	END Pump;

	(* --- входы ------------------------------------------------------------------ *)

	PROCEDURE (VAR a: Node) Init* (IN self: ActorV.Ref; obj: ANYPTR);
	BEGIN
		a.cfg := obj(Config); a.self := self; a.nd := NIL; a.sm := NIL; a.waits := NIL; a.ctx := 0
	END Init;

	PROCEDURE (VAR a: Node) Start, NEW;
		VAR cfg: Config; t, v, cm, si, st, last, res, id: INTEGER; snap: Bytes; log: Core.Entries;
			voters, learners: SET; hasConf: BOOLEAN; tk: Beat;
	BEGIN
		cfg := a.cfg; INC(cfg.starts);
		cfg.storage.Load(t, v, cm, si, st, snap, log, last, res, voters, learners, hasConf);
		IF res # RaftStorage.ok THEN a.Break; RETURN END;
		a.nd := Core.New(cfg.id, cfg.n, cfg.seed * 7919 + cfg.starts * 31, cfg.electionTicks, t, v, si, st, snap, log, last);
		IF hasConf THEN Core.SetConfig(a.nd, voters, learners) END;
		Core.SetCommit(a.nd, cm);
		a.sm := RaftSm.New(cfg.newSm()); a.sm.Restore(snap); a.sm.SetExpiry(cfg.sessionExpiry);
		cfg.nd := a.nd; cfg.sm := a.sm; cfg.running := TRUE;
		IF cfg.tickMs > 0 THEN IF ActorV.After(a.self, cfg.tickMs, tk, id) THEN END END
	END Start;

	PROCEDURE (VAR a: Node) OnPropose (IN m: Propose; IN from: ActorV.Ref), NEW;
		VAR w: Waiter; idx: INTEGER;
	BEGIN
		IF a.nd.role # Core.leader THEN Answer(from, m.client, m.seq, notLeader, a.nd.leader, 0, NIL)
		ELSIF (m.client <= 0) OR (m.seq <= 0) OR (m.len < 0) OR (m.len > bodyCap) THEN Answer(from, m.client, m.seq, lost, a.cfg.id, 0, NIL)
		ELSE
			idx := Core.Propose(a.nd, RaftSm.Encode(m.client, m.seq, m.body, m.len));
			IF mutEarlyReply IN mutations THEN Answer(from, m.client, m.seq, ok, a.cfg.id, idx, NIL)
			ELSIF ~ActorV.Same(from, none) THEN
				NEW(w); w.index := idx; w.client := m.client; w.seq := m.seq; w.tag := m.seq; w.to := from;
				w.next := a.waits; a.waits := w
			END;
			a.Pump
		END
	END OnPropose;

	PROCEDURE (VAR a: Node) OnQuery (IN m: Query; IN from: ActorV.Ref), NEW;
		VAR w: Waiter; d: Bytes; len: INTEGER;
	BEGIN
		len := m.len; IF (len < 0) OR (len > bodyCap) THEN len := 0 END;
		IF (a.nd.role # Core.leader) & (mutLocalQuery IN mutations) THEN
			d := a.sm.sm.Query(m.body, len); Answer(from, 0, m.tag, ok, a.cfg.id, a.nd.applied, d)
		ELSIF a.nd.role # Core.leader THEN Answer(from, 0, m.tag, notLeader, a.nd.leader, 0, NIL)
		ELSE
			INC(a.ctx);
			IF Core.ReadIndex(a.nd, a.ctx) THEN
				NEW(w); w.read := TRUE; w.index := -1; w.ctx := a.ctx; w.term := a.nd.term; w.tag := m.tag;
				w.body := Copy(m.body, len); w.blen := len; w.to := from;
				w.next := a.waits; a.waits := w;
				a.Pump
			ELSE Answer(from, 0, m.tag, notLeader, a.nd.leader, 0, NIL)
			END
		END
	END OnQuery;

	PROCEDURE (VAR a: Node) OnInbox, NEW;
		VAR f: Frame; x: Core.Msg; good: BOOLEAN;
	BEGIN
		LOOP
			ActorV.SpinLock(a.cfg.lock);
			f := a.cfg.head; IF f # NIL THEN a.cfg.head := f.next; IF f.next = NIL THEN a.cfg.tail := NIL END END;
			ActorV.SpinUnlock(a.cfg.lock);
			IF (f = NIL) OR a.cfg.broken THEN EXIT END;
			good := Decode(f.b, f.len, x);
			IF good & ~(mutFrameNoCheck IN mutations) THEN
				good := (x.to = a.cfg.id) & (x.from >= 0) & (x.from < Core.maxNodes) & (x.from # a.cfg.id)
					& (x.kind >= Core.voteReq) & (x.kind <= Core.prevoteResp)
			END;
			IF good THEN INC(a.cfg.frames); Core.Step(a.nd, x); a.Pump ELSE INC(a.cfg.badFrames) END
		END
	END OnInbox;

	PROCEDURE (VAR a: Node) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR from: ActorV.Ref; id: INTEGER; tk: Beat;
	BEGIN
		WITH m: ActorV.Started DO IF ActorV.Same(self, a.cfg.ref) OR (mutStopAny IN mutations) THEN a.Start END	(* воплощение, уже замененное новым Start, не поднимается *)
		| m: ActorV.Stopping DO
			(* Stopping прежнего воплощения может прийти после Started нового (Stop и Start без Run между ними):
				глушить узел может только текущее воплощение *)
			IF ActorV.Same(self, a.cfg.ref) OR (mutStopAny IN mutations) THEN a.cfg.running := FALSE END
		ELSE
			IF (a.nd # NIL) & ~a.cfg.broken THEN
				WITH m: Beat DO
					Core.Tick(a.nd); a.Pump;
					IF (a.cfg.tickMs > 0) & ~a.cfg.broken THEN IF ActorV.After(self, a.cfg.tickMs, tk, id) THEN END END
				| m: Inbox DO a.OnInbox
				| m: Propose DO ActorV.Sender(m, from); a.OnPropose(m, from)
				| m: Query DO ActorV.Sender(m, from); a.OnQuery(m, from)
				| m: Conf DO
					IF a.nd.role = Core.leader THEN
						IF m.op = confAdd THEN IF Core.AddServer(a.nd, m.id) > 0 THEN END
						ELSIF Core.RemoveServer(a.nd, m.id) > 0 THEN
						END;
						a.Pump
					END
				ELSE
				END
			END
		END
	END Receive;

	(* --- интерфейс -------------------------------------------------------------- *)

	PROCEDURE NewConfig* (id, n: INTEGER; wire: Wire; storage: RaftStorage.Storage;
		newSm: PROCEDURE (): RaftSm.StateMachine): Config;
	(** Пред: 0 <= id < RaftCore.maxNodes, 0 < n <= RaftCore.maxNodes — 20; storage, newSm # NIL — 21.
		Пост: electionTicks = 10, сеансы на 1000 сроков, без своих часов и снимков. *)
		VAR c: Config;
	BEGIN
		ASSERT((id >= 0) & (id < Core.maxNodes) & (n > 0) & (n <= Core.maxNodes), 20);
		ASSERT((storage # NIL) & (newSm # NIL), 21);
		NEW(c); c.id := id; c.n := n; c.wire := wire; c.storage := storage; c.newSm := newSm;
		c.electionTicks := 10; c.seed := 1; c.sessionExpiry := 1000; ActorV.Clear(c.ref);
		RETURN c
	END NewConfig;

	PROCEDURE Start* (c: Config; IN parent: ActorV.Ref): BOOLEAN;
	(** Поднять узел актором (ребёнок parent; пустой — корень). Состояние — из c.storage.
		Пред: c # NIL — 20; узел не работает — 21. Пост: TRUE — актор создан, адрес в c.ref. *)
		VAR t: Beat;
	BEGIN
		ASSERT(c # NIL, 20); ASSERT(~c.running, 21);
		c.broken := FALSE; c.nd := NIL;
		ActorV.SpinLock(c.lock); c.head := NIL; c.tail := NIL; ActorV.SpinUnlock(c.lock);
		RETURN ActorV.SpawnWith(kind, parent, t, c, c.ref)
	END Start;

	PROCEDURE Stop* (c: Config);
	(** Остановить узел (как падение процесса: память ядра теряется, хранилище остаётся). *)
	BEGIN
		ASSERT(c # NIL, 20);
		IF ActorV.Stop(c.ref) THEN END; c.running := FALSE
	END Stop;

	PROCEDURE Deliver* (c: Config; IN b: ARRAY OF BYTE; len: INTEGER);
	(** Кадр от провода узлу c; копируется, актор будится письмом. Можно с любой нити.
		Пред: c # NIL — 20; 0 <= len <= LEN(b) — 21. *)
		VAR f: Frame; k: INTEGER; wake: BOOLEAN; x: Inbox;
	BEGIN
		ASSERT(c # NIL, 20); ASSERT((len >= 0) & (len <= LEN(b)), 21);
		IF ~c.running THEN RETURN END;
		NEW(f); NEW(f.b, len); f.len := len; FOR k := 0 TO len - 1 DO f.b[k] := b[k] END;
		ActorV.SpinLock(c.lock);
		wake := c.head = NIL;
		IF c.tail = NIL THEN c.head := f ELSE c.tail.next := f END; c.tail := f;
		ActorV.SpinUnlock(c.lock);
		IF wake THEN IF ActorV.Tell(c.ref, x) THEN END END
	END Deliver;

	PROCEDURE Tick* (c: Config);
	(** Тик часов владельца (tickMs = 0). *)
		VAR t: Beat;
	BEGIN
		ASSERT(c # NIL, 20);
		IF c.running THEN IF ActorV.Tell(c.ref, t) THEN END END
	END Tick;

	PROCEDURE AddServer* (c: Config; id: INTEGER);
	(** Ввести узел id в состав (учеником, затем избирателем); исполняет лидер. *)
		VAR m: Conf;
	BEGIN
		ASSERT(c # NIL, 20);
		m.op := confAdd; m.id := id; IF c.running THEN IF ActorV.Tell(c.ref, m) THEN END END
	END AddServer;

	PROCEDURE RemoveServer* (c: Config; id: INTEGER);
	(** Вывести узел id из состава; исполняет лидер. *)
		VAR m: Conf;
	BEGIN
		ASSERT(c # NIL, 20);
		m.op := confRemove; m.id := id; IF c.running THEN IF ActorV.Tell(c.ref, m) THEN END END
	END RemoveServer;

	PROCEDURE Status* (c: Config; OUT role, term, leader, commit, applied: INTEGER);
	(** Роль (RaftCore.none — не поднят), срок, подсказка о лидере, фиксация и применение.
		Читать при тишине исполнителя (между Run). *)
	BEGIN
		ASSERT(c # NIL, 20);
		role := Core.none; term := 0; leader := Core.none; commit := 0; applied := 0;
		IF c.running & (c.nd # NIL) THEN
			role := c.nd.role; term := c.nd.term; leader := c.nd.leader; commit := c.nd.commit; applied := c.nd.applied
		END
	END Status;

	PROCEDURE Init;
		VAR sample: Node; res: INTEGER; p: Propose; q: Query; r: Reply;
	BEGIN
		ActorV.Clear(none);
		ActorV.RegisterKind(sample, kind, res); ASSERT(res = 0, 60);
		ActorV.RegisterMsg(p, res); ASSERT(res = 0, 61);
		ActorV.RegisterMsg(q, res); ASSERT(res = 0, 62);
		ActorV.RegisterMsg(r, res); ASSERT(res = 0, 63)
	END Init;

BEGIN
	Init
END RaftVNode.

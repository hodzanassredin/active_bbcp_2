MODULE RaftVMembers;
(** Состав кластера ActorVNet из Raft (ADR 0091, этап 3; опытное, интерфейс — на согласование).

	Замена удалённого ActorVNet.Follow: список узлов ActorVNet живёт в журнале Raft (узлы RaftVNode), каждый узел
	сети — участник: вступает, продлевает аренду, читает список через ReadIndex и переносит его в ActorVNet
	(SetAlive; кого в списке нет — мёртв). Ключи переезжают на ActorVNet.Rebalance, который зовёт владелец вне
	обработчика писем.

	Автомат (Machine) хранит запись на участника: имя узла ActorVNet, номер воплощения inc (счётчик вступлений) и
	срок аренды. Команды журнала: Join (вступить или продлить: живой записи номер не меняет), Leave (удалить),
	Purge (удалить записи с арендой, истёкшей не меньше grace назад). Время now приходит в команде и в чтении,
	поэтому автомат детерминирован. Не больше maxMembers записей одновременно.

	Участник (Participant) — актор ActorV: тикает от владельца (Tick с общим временем now), одна операция за
	раз, повтор по тайм-ауту и по подсказке о лидере, сеанс Raft не даёт применить повтор дважды. Живой
	участник с наименьшим именем шлёт Purge(now, purgeAfter), когда в списке есть мёртвые (ADR 0096). Узлы службы —
	местные адреса RaftVNode или заглушки RaftVNodeTcp.StubRef (служба в другом процессе). *)

	IMPORT ActorV, ActorVNet, Core := RaftCore, RaftSm, VN := RaftVNode;

	CONST
		maxMembers* = 32;
		opJoin = 1; opLeave = 2; opPurge = 3; qList = 4;
		(** переключатели мутаций — только для тестов *)
		mutNoExpire* = 0;	(** живость не смотрит на аренду *)
		mutKeepAbsent* = 1;	(** Apply не считает мёртвым того, кого в списке нет *)
		mutSameInc* = 2;	(** повторное вступление получает прежний номер воплощения *)
		mutNoPurge* = 3;	(** участник не шлёт Purge *)
		retryTicks = 5;

	TYPE
		Name* = ActorVNet.Name;

		Member* = RECORD
			name*: Name;
			alive*: BOOLEAN;	(** в списке: аренда не истекла на момент now чтения *)
			inc*: LONGINT;
			leaseUntil*: LONGINT
		END;

		List* = RECORD
			n*: INTEGER;
			m*: ARRAY maxMembers OF Member
		END;

		Machine* = POINTER TO RECORD (RaftSm.StateMachine)
			l: List;
			joins: LONGINT
		END;

		Participant* = POINTER TO RECORD
			name-: Name;
			ref-: ActorV.Ref;
			list-: List;	(** последний прочитанный список *)
			lists-, writes-: INTEGER;	(** прочитано списков; подтверждено записей *)
			left-: BOOLEAN;
			lease*, renewEvery*, listEvery*: INTEGER;	(** в единицах now и тиках *)
		purgeAfter*: INTEGER;	(** уборка записей, чья аренда кончилась столько назад (единицы now); < 0 — не убирать *)
		purges-: INTEGER;	(** подтверждено команд Purge от этого участника *)
			svc: ARRAY Core.maxNodes OF ActorV.Ref;
			ns, leader, client, seq, tag: INTEGER;
			busy, write, leaving, fresh, purge, purging: BOOLEAN;
			now: LONGINT;
			ticks, sentAt, lastRenew, lastList, lastPurge: INTEGER;
			body: ARRAY VN.bodyCap OF BYTE; blen: INTEGER
		END;

		TickMsg = RECORD (ActorV.Msg) now: LONGINT END;
		Agent = RECORD (ActorV.State) p: Participant END;

	VAR
		mutations*: SET;
		kind: ActorV.Kind;
		none: ActorV.Ref;

	(* --- байты ------------------------------------------------------------------ *)

	PROCEDURE Byte (v: INTEGER): BYTE;
	BEGIN
		v := v MOD 256; IF v > 127 THEN DEC(v, 256) END;
		RETURN SHORT(SHORT(v))
	END Byte;

	PROCEDURE Put (VAR b: ARRAY OF BYTE; VAR p: INTEGER; x: INTEGER);
	BEGIN
		b[p] := Byte(x); b[p + 1] := Byte(x DIV 256); b[p + 2] := Byte(x DIV 10000H); b[p + 3] := Byte(ASH(x, -24));
		INC(p, 4)
	END Put;

	PROCEDURE PutL (VAR b: ARRAY OF BYTE; VAR p: INTEGER; x: LONGINT);
	(* 8 байтов от младшего, кусками по 16 бит: деление LONGINT только на степени двойки (на i386 деление
		на 100000000L давало трап 143) *)
		VAR k, v: INTEGER;
	BEGIN
		FOR k := 0 TO 3 DO
			v := SHORT(x MOD 10000H); x := x DIV 10000H;
			b[p] := Byte(v); b[p + 1] := Byte(v DIV 256); INC(p, 2)
		END
	END PutL;

	PROCEDURE PutName (VAR b: ARRAY OF BYTE; VAR p: INTEGER; IN s: ARRAY OF CHAR);
	(* длина байтом, затем символы по байту (имена узлов — латиница) *)
		VAR i, n: INTEGER;
	BEGIN
		n := LEN(s$); b[p] := Byte(n); INC(p);
		FOR i := 0 TO n - 1 DO b[p] := Byte(ORD(s[i])); INC(p) END
	END PutName;

	PROCEDURE Get (IN b: ARRAY OF BYTE; len: INTEGER; VAR p: INTEGER; VAR good: BOOLEAN): INTEGER;
		VAR x: INTEGER;
	BEGIN
		IF ~good OR (p + 4 > len) THEN good := FALSE; RETURN 0 END;
		x := b[p] MOD 256 + b[p + 1] MOD 256 * 100H + b[p + 2] MOD 256 * 10000H + ASH(LONG(b[p + 3]), 24);
		INC(p, 4); RETURN x
	END Get;

	PROCEDURE GetL (IN b: ARRAY OF BYTE; len: INTEGER; VAR p: INTEGER; VAR good: BOOLEAN): LONGINT;
		VAR k, v: INTEGER; x: LONGINT;
	BEGIN
		IF ~good OR (p + 8 > len) THEN good := FALSE; RETURN 0 END;
		x := 0;
		FOR k := 3 TO 0 BY -1 DO
			v := b[p + 2 * k] MOD 256 + b[p + 2 * k + 1] MOD 256 * 256;
			IF (k = 3) & (v >= 8000H) THEN DEC(v, 10000H) END;
			x := x * 10000H + v
		END;
		INC(p, 8); RETURN x
	END GetL;

	PROCEDURE GetName (IN b: ARRAY OF BYTE; len: INTEGER; VAR p: INTEGER; VAR good: BOOLEAN; OUT s: Name);
		VAR i, n: INTEGER;
	BEGIN
		s := "";
		IF ~good OR (p >= len) THEN good := FALSE; RETURN END;
		n := b[p] MOD 256; INC(p);
		IF (n = 0) OR (n >= LEN(s)) OR (p + n > len) THEN good := FALSE; RETURN END;
		FOR i := 0 TO n - 1 DO s[i] := CHR(b[p + i] MOD 256) END; s[n] := 0X; INC(p, n)
	END GetName;

	PROCEDURE Ok (IN s: ARRAY OF CHAR): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		IF (s = "") OR (LEN(s$) >= ActorVNet.nameLen) THEN RETURN FALSE END;
		i := 0; WHILE s[i] # 0X DO IF s[i] >= 100X THEN RETURN FALSE END; INC(i) END;
		RETURN TRUE
	END Ok;

	(* --- команды ---------------------------------------------------------------- *)

	PROCEDURE JoinCmd* (IN name: ARRAY OF CHAR; now, lease: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER);
	(** Вступить или продлить аренду до now + lease. Пред: имя — латиница, короче ActorVNet.nameLen — 20. *)
	BEGIN
		ASSERT(Ok(name), 20);
		len := 0; Put(b, len, opJoin); PutL(b, len, now); PutL(b, len, lease); PutName(b, len, name)
	END JoinCmd;

	PROCEDURE LeaveCmd* (IN name: ARRAY OF CHAR; VAR b: ARRAY OF BYTE; OUT len: INTEGER);
	BEGIN
		ASSERT(Ok(name), 20);
		len := 0; Put(b, len, opLeave); PutName(b, len, name)
	END LeaveCmd;

	PROCEDURE PurgeCmd* (now, grace: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER);
	BEGIN
		len := 0; Put(b, len, opPurge); PutL(b, len, now); PutL(b, len, grace)
	END PurgeCmd;

	PROCEDURE ListQuery* (now: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER);
	BEGIN
		len := 0; Put(b, len, qList); PutL(b, len, now)
	END ListQuery;

	(* --- автомат ---------------------------------------------------------------- *)

	PROCEDURE Find (IN l: List; IN name: ARRAY OF CHAR): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < l.n) & (l.m[i].name # name) DO INC(i) END;
		IF i = l.n THEN RETURN -1 END;
		RETURN i
	END Find;

	PROCEDURE Remove (VAR l: List; i: INTEGER);
	BEGIN
		WHILE i < l.n - 1 DO l.m[i] := l.m[i + 1]; INC(i) END;
		DEC(l.n)
	END Remove;

	PROCEDURE Res (x: INTEGER): RaftSm.Bytes;
		VAR b: RaftSm.Bytes; p: INTEGER;
	BEGIN
		NEW(b, 4); p := 0; Put(b, p, x); RETURN b
	END Res;

	PROCEDURE Sane (x: LONGINT): BOOLEAN;
	(* время и срок из команды: |x| < 2^60, чтобы now + lease и now - grace не переполнялись (i386 ловит переполнение
		LONGINT трапом; испорченная команда не должна ронять узел) *)
	BEGIN
		RETURN (x > -0DE0B6B3A7640000L) & (x < 0DE0B6B3A7640000L)
	END Sane;

	PROCEDURE (m: Machine) Apply* (index: INTEGER; IN cmd: ARRAY OF BYTE; beg, len: INTEGER): RaftSm.Bytes;
		VAR b: ARRAY 256 OF BYTE; p, op, i, k: INTEGER; good: BOOLEAN; now, x: LONGINT; name: Name;
	BEGIN
		IF (len <= 0) OR (len > LEN(b)) THEN RETURN Res(-1) END;
		FOR k := 0 TO len - 1 DO b[k] := cmd[beg + k] END;
		p := 0; good := TRUE; op := Get(b, len, p, good);
		IF op = opJoin THEN
			now := GetL(b, len, p, good); x := GetL(b, len, p, good); GetName(b, len, p, good, name);
			IF ~good OR ~Sane(now) OR ~Sane(x) THEN RETURN Res(-1) END;
			i := Find(m.l, name);
			IF i < 0 THEN
				IF m.l.n = maxMembers THEN RETURN Res(-2) END;
				i := m.l.n; INC(m.l.n); m.l.m[i].name := name;
				IF ~(mutSameInc IN mutations) THEN INC(m.joins) END;
				m.l.m[i].inc := m.joins
			END;
			m.l.m[i].leaseUntil := now + x;
			RETURN Res(i)
		ELSIF op = opLeave THEN
			GetName(b, len, p, good, name);
			IF ~good THEN RETURN Res(-1) END;
			i := Find(m.l, name); IF i >= 0 THEN Remove(m.l, i) END;
			RETURN Res(0)
		ELSIF op = opPurge THEN
			now := GetL(b, len, p, good); x := GetL(b, len, p, good);
			IF ~good OR ~Sane(now) OR ~Sane(x) THEN RETURN Res(-1) END;
			k := 0; i := 0;
			WHILE i < m.l.n DO
				IF m.l.m[i].leaseUntil <= now - x THEN Remove(m.l, i); INC(k) ELSE INC(i) END
			END;
			RETURN Res(k)
		END;
		RETURN Res(-1)
	END Apply;

	PROCEDURE Encode (IN l: List; withLease: BOOLEAN; now, joins: LONGINT): RaftSm.Bytes;
		VAR b: ARRAY 4096 OF BYTE; r: RaftSm.Bytes; p, i: INTEGER;
	BEGIN
		p := 0; Put(b, p, l.n); PutL(b, p, joins);
		FOR i := 0 TO l.n - 1 DO
			IF withLease THEN PutL(b, p, l.m[i].leaseUntil)
			ELSIF (l.m[i].leaseUntil > now) OR (mutNoExpire IN mutations) THEN b[p] := 1; INC(p)
			ELSE b[p] := 0; INC(p)
			END;
			PutL(b, p, l.m[i].inc); PutName(b, p, l.m[i].name)
		END;
		NEW(r, p); FOR i := 0 TO p - 1 DO r[i] := b[i] END;
		RETURN r
	END Encode;

	PROCEDURE (m: Machine) Snapshot* (): RaftSm.Bytes;
	BEGIN
		RETURN Encode(m.l, TRUE, 0, m.joins)
	END Snapshot;

	PROCEDURE (m: Machine) Restore* (b: RaftSm.Bytes);
		VAR p, i, n: INTEGER; good: BOOLEAN;
	BEGIN
		m.l.n := 0; m.joins := 0;
		IF b = NIL THEN RETURN END;
		p := 0; good := TRUE; n := Get(b, LEN(b^), p, good); m.joins := GetL(b, LEN(b^), p, good);
		IF ~good OR (n < 0) OR (n > maxMembers) THEN m.joins := 0; RETURN END;
		i := 0;
		WHILE good & (i < n) DO
			m.l.m[i].leaseUntil := GetL(b, LEN(b^), p, good); m.l.m[i].inc := GetL(b, LEN(b^), p, good);
			GetName(b, LEN(b^), p, good, m.l.m[i].name); INC(i)
		END;
		IF good THEN m.l.n := n END
	END Restore;

	PROCEDURE (m: Machine) Query* (IN q: ARRAY OF BYTE; len: INTEGER): RaftSm.Bytes;
		VAR p, op: INTEGER; good: BOOLEAN; now: LONGINT;
	BEGIN
		p := 0; good := TRUE; op := Get(q, len, p, good); now := GetL(q, len, p, good);
		IF ~good OR (op # qList) THEN RETURN Res(-1) END;
		RETURN Encode(m.l, FALSE, now, m.joins)
	END Query;

	PROCEDURE NewMachine* (): RaftSm.StateMachine;
		VAR m: Machine;
	BEGIN
		NEW(m); RETURN m
	END NewMachine;

	PROCEDURE DecodeList* (IN b: ARRAY OF BYTE; len: INTEGER; OUT l: List): BOOLEAN;
	(** Ответ ListQuery. Пост: FALSE — ответ испорчен. *)
		VAR p, i, n: INTEGER; good: BOOLEAN; j: LONGINT;
	BEGIN
		l.n := 0; p := 0; good := TRUE; n := Get(b, len, p, good); j := GetL(b, len, p, good);
		IF ~good OR (n < 0) OR (n > maxMembers) THEN RETURN FALSE END;
		i := 0;
		WHILE good & (i < n) DO
			IF p >= len THEN good := FALSE
			ELSE l.m[i].alive := b[p] # 0; INC(p);
				l.m[i].inc := GetL(b, len, p, good); GetName(b, len, p, good, l.m[i].name); l.m[i].leaseUntil := 0
			END;
			INC(i)
		END;
		IF good & (p = len) THEN l.n := n; RETURN TRUE END;
		RETURN FALSE
	END DecodeList;

	(* --- перенос в ActorVNet -------------------------------------------------------- *)

	PROCEDURE Apply* (IN l: List): BOOLEAN;
	(** Список — в состав ActorVNet: живые и мёртвые по списку, кого нет в списке — мёртв (себя ActorVNet держит
		живым). Ключи переезжают на ActorVNet.Rebalance (не из обработчика). Пред: узел в сети (ActorVNet.Join) — 20.
		Пост: TRUE — состав изменился. *)
		VAR i: INTEGER; changed: BOOLEAN; nm: Name;
	BEGIN
		ASSERT(ActorVNet.Members() > 0, 20);
		changed := FALSE;
		FOR i := 0 TO l.n - 1 DO IF ActorVNet.SetAlive(l.m[i].name, l.m[i].alive) THEN changed := TRUE END END;
		IF ~(mutKeepAbsent IN mutations) THEN
			FOR i := 0 TO ActorVNet.Members() - 1 DO
				ActorVNet.MemberName(i, nm);
				IF Find(l, nm) < 0 THEN IF ActorVNet.SetAlive(nm, FALSE) THEN changed := TRUE END END
			END
		END;
		RETURN changed
	END Apply;

	(* --- участник ------------------------------------------------------------------- *)

	PROCEDURE (p: Participant) Send, NEW;
		VAR pr: VN.Propose; q: VN.Query; k: INTEGER;
	BEGIN
		p.sentAt := p.ticks;
		IF p.write THEN
			pr.client := p.client; pr.seq := p.seq; pr.len := p.blen;
			FOR k := 0 TO p.blen - 1 DO pr.body[k] := p.body[k] END;
			IF ActorV.TellFrom(p.svc[p.leader], pr, p.ref) THEN END
		ELSE
			q.tag := p.tag; q.len := p.blen;
			FOR k := 0 TO p.blen - 1 DO q.body[k] := p.body[k] END;
			IF ActorV.TellFrom(p.svc[p.leader], q, p.ref) THEN END
		END
	END Send;

	PROCEDURE (p: Participant) Next, NEW;
	(* следующая операция, если ничего не ждём *)
	BEGIN
		IF p.busy OR p.left THEN RETURN END;
		IF p.leaving THEN LeaveCmd(p.name, p.body, p.blen); p.write := TRUE
		ELSIF p.ticks - p.lastRenew >= p.renewEvery THEN JoinCmd(p.name, p.now, p.lease, p.body, p.blen); p.write := TRUE
		ELSIF p.purge THEN PurgeCmd(p.now, p.purgeAfter, p.body, p.blen); p.write := TRUE; p.purge := FALSE; p.purging := TRUE
		ELSIF p.ticks - p.lastList >= p.listEvery THEN ListQuery(p.now, p.body, p.blen); p.write := FALSE
		ELSE RETURN
		END;
		IF p.write THEN INC(p.seq) ELSE INC(p.tag) END;
		p.busy := TRUE; p.Send
	END Next;

	PROCEDURE (p: Participant) ShouldPurge (): BOOLEAN, NEW;
	(* Purge шлёт один участник — живой с наименьшим именем; в списке есть мёртвая запись; не чаще renewEvery тиков.
		Мёртвая по аренде запись может быть моложе purgeAfter — автомат удалит только старые, повтор — позже. *)
		VAR i: INTEGER; me, dead: BOOLEAN;
	BEGIN
		IF (p.purgeAfter < 0) OR p.leaving OR (mutNoPurge IN mutations) OR (p.ticks - p.lastPurge < p.renewEvery) THEN RETURN FALSE END;
		me := FALSE; dead := FALSE;
		FOR i := 0 TO p.list.n - 1 DO
			IF ~p.list.m[i].alive THEN dead := TRUE
			ELSIF p.list.m[i].name < p.name THEN RETURN FALSE
			ELSIF p.list.m[i].name = p.name THEN me := TRUE
			END
		END;
		RETURN me & dead
	END ShouldPurge;

	PROCEDURE (p: Participant) OnReply (IN r: VN.Reply), NEW;
	BEGIN
		IF ~p.busy OR p.write & (r.tag # p.seq) OR ~p.write & (r.tag # p.tag) THEN RETURN END;
		IF r.res = VN.ok THEN
			p.busy := FALSE;
			IF p.write & p.purging THEN INC(p.purges); p.purging := FALSE; p.lastPurge := p.ticks
			ELSIF p.write THEN
				INC(p.writes); p.lastRenew := p.ticks;
				IF p.leaving THEN p.left := TRUE END
			ELSE
				p.lastList := p.ticks;
				IF DecodeList(r.data, r.len, p.list) THEN INC(p.lists); p.fresh := TRUE; p.purge := p.ShouldPurge() END
			END;
			p.Next
		ELSIF (r.res = VN.notLeader) & (r.leader >= 0) & (r.leader < p.ns) & (r.leader # p.leader) THEN
			p.leader := r.leader; p.Send
		ELSE	(* лидера не знают, lost, tooBig: следующий узел и тот же номер — по тайм-ауту тика, не сразу (иначе
			узлы без лидера и участник перебрасываются письмами без конца в одном Run) *)
			p.leader := (p.leader + 1) MOD p.ns; p.sentAt := p.ticks - retryTicks
		END
	END OnReply;

	PROCEDURE (VAR a: Agent) Init* (IN self: ActorV.Ref; obj: ANYPTR);
	BEGIN
		a.p := obj(Participant)
	END Init;

	PROCEDURE (VAR a: Agent) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR p: Participant;
	BEGIN
		p := a.p;
		WITH m: TickMsg DO
			p.now := m.now; INC(p.ticks);
			IF p.busy & (p.ticks - p.sentAt >= retryTicks) THEN p.leader := (p.leader + 1) MOD p.ns; p.Send
			ELSE p.Next
			END
		| m: VN.Reply DO p.OnReply(m)
		ELSE
		END
	END Receive;

	PROCEDURE NewParticipant* (IN name: ARRAY OF CHAR; client: INTEGER): Participant;
	(** Участник name с номером сеанса Raft client (новый для каждого воплощения). Аренда 30, продление каждые 5
		тиков, чтение каждый тик, уборка записей с арендой, кончившейся 30 назад (purgeAfter). Пред: имя — латиница, короче ActorVNet.nameLen — 20; client > 0 — 21. *)
		VAR p: Participant;
	BEGIN
		ASSERT(Ok(name), 20); ASSERT(client > 0, 21);
		NEW(p); p.name := name$; p.client := client; p.lease := 30; p.renewEvery := 5; p.listEvery := 1; p.purgeAfter := 30;
		p.lastRenew := -1000000; p.lastList := -1000000; p.lastPurge := -1000000; ActorV.Clear(p.ref);
		RETURN p
	END NewParticipant;

	PROCEDURE SetService* (p: Participant; id: INTEGER; IN node: ActorV.Ref);
	(** Узел службы номер id (RaftVNode) — местный адрес. Пред: 0 <= id < RaftCore.maxNodes — 20. *)
	BEGIN
		ASSERT((id >= 0) & (id < Core.maxNodes), 20);
		p.svc[id] := node; IF id >= p.ns THEN p.ns := id + 1 END
	END SetService;

	PROCEDURE Start* (p: Participant; IN parent: ActorV.Ref): BOOLEAN;
	(** Пред: служба задана — 20. Пост: TRUE — актор участника создан. *)
		VAR t: TickMsg;
	BEGIN
		ASSERT(p.ns > 0, 20);
		t.now := 0;	(* первое письмо после Started — этот тик: без нуля аренда считалась от мусора стека *)
		RETURN ActorV.SpawnWith(kind, parent, t, p, p.ref)
	END Start;

	PROCEDURE Tick* (p: Participant; now: LONGINT);
	(** Тик владельца с общим временем now (те же единицы, что lease). *)
		VAR t: TickMsg;
	BEGIN
		t.now := now; IF ActorV.Tell(p.ref, t) THEN END
	END Tick;

	PROCEDURE Leave* (p: Participant);
	(** Выйти: следующей операцией — Leave; после подтверждения left = TRUE и участник молчит. *)
	BEGIN
		p.leaving := TRUE
	END Leave;

	PROCEDURE Sync* (p: Participant): BOOLEAN;
	(** Владелец, вне обработчика: свежий список — в ActorVNet (Apply). Пост: TRUE — состав изменился,
		пора ActorVNet.Rebalance. *)
	BEGIN
		IF ~p.fresh THEN RETURN FALSE END;
		p.fresh := FALSE;
		RETURN Apply(p.list)
	END Sync;

	PROCEDURE Init;
		VAR a: Agent; t: TickMsg; res: INTEGER;
	BEGIN
		ActorV.Clear(none);
		ActorV.RegisterKind(a, kind, res); ASSERT(res = 0, 60);
		ActorV.RegisterMsg(t, res); ASSERT(res = 0, 61)
	END Init;

BEGIN
	Init
END RaftVMembers.

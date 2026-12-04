MODULE RaftVNodeTcp;
(** Провод TCP для узлов RaftVNode и клиент службы из другого процесса (ADR 0096).

	Провод (Wire) — один на процесс. Узлы этого процесса (AddNode) получают кадры соседей прямо (RaftVNode.Deliver),
	узлы других процессов — по TCP: у каждого соседа (Peer: номер и адрес) одно исходящее соединение, открывается в
	Poll, когда к нему есть что отправить; входящие соединения принимает Poll. Соединения двусторонние: по ним же идут
	запросы клиентов и ответы. Запись на проводе: заголовок 28 байт (длина записи, вид, пять чисел) и байты. Виды:
	кадр Raft (кому), Propose и Query клиента (кому, ячейка, сеанс), ответ (ячейка, Reply). Испорченная запись
	(длина или вид вне допустимого) закрывает соединение (bad). Доставка «не более одного раза»: буфер полон, сосед
	не отвечает, обрыв — записи теряются, Raft и клиенты повторяют сами.

	Клиент службы из другого процесса — два вида.
	- Заглушки (Stub): актор на каждый узел службы; письма RaftVNode.Propose и Query, отправленные заглушке, уходят
		узлу службы, ответ Reply приходит отправителю письма. Так RaftVMembers.Participant работает с удалённой
		службой без изменений: SetService(p, id, StubRef(w, id)).
	- Синхронный вызов Call — для кода вне обработчика (журнал RaftVLog): шлёт команду или чтение, крутит Poll (и
		pump владельца) до ответа, идёт по подсказке о лидере, повторяет по тайм-ауту, сдаётся через giveUpMs.

	На стороне службы запросы соединения отдаёт узлу актор-ретранслятор соединения (Relay); ответ узла он кладёт в то
	же соединение с ячейкой запроса. Ответ команды ретранслятор узнаёт по сеансу и номеру (Reply.client, tag), ответ
	чтения — по своему тегу, которым он подменяет тег клиента (теги разных клиентов одного соединения совпадают).

	Poll зовёт главный цикл процесса (не из обработчика). Обработчики (узлы, заглушки, ретрансляторы) только кладут
	записи в буферы под замком провода; сокеты трогает Poll.

	Защищённый канал (Secure, ADR 0099): каждое соединение ведёт канал ActorVSec (ActorVTls — TLS 1.3 со взаимной
	проверкой сертификатов). Буферы провода держат открытый текст; канал шифрует его и сам пишет в сокет, записи
	разбираются только после проверки второй стороны. Исходящее соединение к соседу id ждёт сертификата с именем,
	заданным PeerAs; принятое — любого сертификата от корня кластера (узлы и клиенты службы). *)

	IMPORT S := SYSTEM, Os, ActorV, ActorVSec, Core := RaftCore, VN := RaftVNode;

	CONST
		maxConns = 64;
		maxSlots = 64;
		maxPend = 64;
		head = 28;
		recCap* = 400000H;	(** наибольшая запись, байт *)
		outCap = 2 * recCap;
		tFrame = 1; tPropose = 2; tQuery = 3; tReply = 4;
		syncSlot = 0;
		(** порчи — только для тестов *)
		mutNoRecCheck* = 0;	(** вид записи не проверяется (чужая запись не закрывает соединение) *)

	TYPE
		Bytes = POINTER TO ARRAY OF BYTE;

		(* запрос в узле: сеанс (0 — чтение), ключ ответа (номер команды или свой тег чтения), исходный тег, ячейка *)
		Relay = POINTER TO RECORD w: Wire; ci, gen: INTEGER; ref: ActorV.Ref;
			client, key, tag, slot: ARRAY maxPend OF INTEGER; used: ARRAY maxPend OF BOOLEAN; next, qn: INTEGER END;

		Conn = RECORD
			fd, peer, gen: INTEGER;	(* peer — номер соседа исходящего соединения, -1 — входящее *)
			in: Bytes; n: INTEGER;
			out: Bytes; beg, end: INTEGER;
			relay: Relay;
			l: ActorVSec.Link	(* канал; NIL — открытый TCP *)
		END;

		Slot = RECORD used: BOOLEAN; tag: INTEGER; to: ActorV.Ref END;

		Stub = POINTER TO RECORD w: Wire; id: INTEGER; ref: ActorV.Ref END;

		Wire* = POINTER TO LIMITED RECORD (VN.Wire)
			sent-, received-, dropped-, bad-, accepted-, lost-: LONGINT;	(** записей ушло, пришло, потеряно; плохих; соединений принято; обрывов *)
			calls-, retries-, gaveUp-: LONGINT;	(** синхронных вызовов; повторов; сдались *)
			timeoutMs*, giveUpMs*: INTEGER;	(** Call: повтор и отказ; по умолчанию 300 и 10000 *)
			pump*: PROCEDURE;	(** Call: что ещё крутить в ожидании (ActorV.Run и т. п.); NIL — ничего *)
			lk: INTEGER;
			ls: INTEGER;
			local: ARRAY Core.maxNodes OF VN.Config;
			ip, port, pc: ARRAY Core.maxNodes OF INTEGER;	(* адрес соседа; pc — номер исходящего соединения или -1 *)
			stub: ARRAY Core.maxNodes OF Stub;
			c: ARRAY maxConns OF Conn; nc, gens: INTEGER;
			slot: ARRAY maxSlots OF Slot; nextSlot: INTEGER;
			fds: ARRAY maxConns + 1 OF Os.PollItem;
			syncDone: BOOLEAN; syncReply: VN.Reply;
			tmp: Bytes;
			dead: ARRAY maxConns OF ActorV.Ref; nDead: INTEGER;
			leader, ns: INTEGER;
			sec: ActorVSec.Config;
			name: ARRAY Core.maxNodes OF ARRAY 64 OF CHAR	(* имя в сертификате соседа (PeerAs) *)
		END;

		Fwd = RECORD (ActorV.Msg)
			kind, to, slot, client, seq, len: INTEGER;
			body: ARRAY VN.bodyCap OF BYTE
		END;
		Hi = RECORD (ActorV.Msg) END;
		RelayState = RECORD (ActorV.State) r: Relay END;
		StubState = RECORD (ActorV.State) s: Stub END;

	VAR
		mutations*: SET;
		relayKind, stubKind: ActorV.Kind;
		none: ActorV.Ref;

	PROCEDURE (IN m: Fwd) Used* (): INTEGER;
	BEGIN RETURN 24 + m.len END Used;

	(* --- адрес ------------------------------------------------------------------- *)

	PROCEDURE ParseAdr* (IN s: ARRAY OF CHAR; OUT ip, port: INTEGER): BOOLEAN;
	(** "a.b.c.d:port": четыре байта адреса в порядке сети (первый — младший) и порт. *)
		VAR i, k, n, digits: INTEGER; x: LONGINT;
	BEGIN
		x := 0; ip := 0; port := 0; i := 0;
		FOR k := 0 TO 3 DO
			n := 0; digits := 0;
			WHILE (i < LEN(s)) & (s[i] >= "0") & (s[i] <= "9") & (digits < 4) DO n := n * 10 + ORD(s[i]) - ORD("0"); INC(i); INC(digits) END;
			IF (digits = 0) OR (n > 255) THEN RETURN FALSE END;
			x := x + LONG(n) * ASH(1, 8 * k);
			IF k < 3 THEN IF (i >= LEN(s)) OR (s[i] # ".") THEN RETURN FALSE END; INC(i) END
		END;
		IF (i >= LEN(s)) OR (s[i] # ":") THEN RETURN FALSE END;
		IF x >= 2147483648 THEN x := x - 4294967296 END;
		ip := SHORT(x);
		INC(i); digits := 0;
		WHILE (i < LEN(s)) & (s[i] >= "0") & (s[i] <= "9") & (digits < 6) DO port := port * 10 + ORD(s[i]) - ORD("0"); INC(i); INC(digits) END;
		RETURN (digits > 0) & (port <= 65535)
	END ParseAdr;

	(* --- буферы (под w.lk) ---------------------------------------------------------- *)

	PROCEDURE Grow (VAR b: Bytes; keep, need: INTEGER);
		VAR nb: Bytes; sz: INTEGER;
	BEGIN
		IF (b # NIL) & (LEN(b^) >= need) THEN RETURN END;
		sz := 65536; WHILE sz < need DO sz := sz * 2 END;
		NEW(nb, sz);
		IF (b # NIL) & (keep > 0) THEN S.MOVE(S.ADR(b[0]), S.ADR(nb[0]), keep) END;
		b := nb
	END Grow;

	PROCEDURE Put (VAR c: Conn; type, f0, f1, f2, f3, f4: INTEGER; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	(* запись в исходящий буфер соединения *)
		VAR p: S.ADDRESS;
	BEGIN
		IF (len < 0) OR (head + len > recCap) THEN RETURN FALSE END;
		IF c.end + head + len > outCap THEN
			IF c.beg > 0 THEN
				IF c.end > c.beg THEN S.MOVE(S.ADR(c.out[c.beg]), S.ADR(c.out[0]), c.end - c.beg) END;
				DEC(c.end, c.beg); c.beg := 0
			END;
			IF c.end + head + len > outCap THEN RETURN FALSE END
		END;
		Grow(c.out, c.end, c.end + head + len);
		p := S.ADR(c.out[c.end]);
		S.PUT(p, head + len); S.PUT(p + 4, type); S.PUT(p + 8, f0); S.PUT(p + 12, f1); S.PUT(p + 16, f2);
		S.PUT(p + 20, f3); S.PUT(p + 24, f4);
		IF len > 0 THEN S.MOVE(S.ADR(b[0]), p + head, len) END;
		INC(c.end, head + len);
		RETURN TRUE
	END Put;

	PROCEDURE NewConn (w: Wire; fd, peer: INTEGER): INTEGER;
		VAR i: INTEGER;
	BEGIN
		IF w.nc = maxConns THEN RETURN -1 END;
		i := w.nc; INC(w.nc); INC(w.gens);
		w.c[i].fd := fd; w.c[i].peer := peer; w.c[i].gen := w.gens; w.c[i].n := 0; w.c[i].beg := 0; w.c[i].end := 0;
		w.c[i].relay := NIL; w.c[i].l := NIL;
		IF (w.sec # NIL) & (fd >= 0) THEN w.c[i].l := w.sec.Server() END;
		IF peer >= 0 THEN w.pc[peer] := i END;
		RETURN i
	END NewConn;

	PROCEDURE PeerConn (w: Wire; to: INTEGER): INTEGER;
	(* исходящее соединение соседа to (сокет откроет Poll); -1 — сосед неизвестен *)
		VAR i: INTEGER;
	BEGIN
		IF (to < 0) OR (to >= Core.maxNodes) OR (w.port[to] <= 0) THEN RETURN -1 END;
		i := w.pc[to];
		IF i < 0 THEN i := NewConn(w, -1, to) END;
		RETURN i
	END PeerConn;

	PROCEDURE Enqueue (w: Wire; to, type, f1, f2, f3, f4: INTEGER; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
		VAR i: INTEGER; done: BOOLEAN;
	BEGIN
		ActorV.SpinLock(w.lk);
		i := PeerConn(w, to); done := (i >= 0) & Put(w.c[i], type, to, f1, f2, f3, f4, b, len);
		IF done THEN INC(w.sent) ELSE INC(w.dropped) END;
		ActorV.SpinUnlock(w.lk);
		RETURN done
	END Enqueue;

	PROCEDURE (w: Wire) Send* (from, to: INTEGER; IN b: ARRAY OF BYTE; len: INTEGER);
	BEGIN
		IF (to >= 0) & (to < Core.maxNodes) & (w.local[to] # NIL) THEN VN.Deliver(w.local[to], b, len)
		ELSIF Enqueue(w, to, tFrame, from, 0, 0, 0, b, len) THEN
		END
	END Send;

	(* --- соединения ------------------------------------------------------------ *)

	PROCEDURE Shut (w: Wire; j: INTEGER);
	(* под w.lk: закрыть соединение j, поставить на его место последнее *)
		VAR t: Conn; r: Relay;
	BEGIN
		IF w.c[j].fd >= 0 THEN Os.hook.NetClose(w.c[j].fd) END;
		r := w.c[j].relay; IF r # NIL THEN r.gen := -1; IF w.nDead < maxConns THEN w.dead[w.nDead] := r.ref; INC(w.nDead) END END;
		IF w.c[j].peer >= 0 THEN w.pc[w.c[j].peer] := -1 END;
		DEC(w.nc);
		IF j # w.nc THEN
			t := w.c[j]; w.c[j] := w.c[w.nc]; w.c[w.nc] := t;
			IF w.c[j].peer >= 0 THEN w.pc[w.c[j].peer] := j END;
			IF w.c[j].relay # NIL THEN w.c[j].relay.ci := j END
		END;
		w.c[w.nc].relay := NIL; w.c[w.nc].fd := -1; w.c[w.nc].l := NIL
	END Shut;

	PROCEDURE Push (w: Wire; j: INTEGER): BOOLEAN;
	(* под w.lk: отдать сокету, что влезет; FALSE — обрыв *)
		VAR k: INTEGER; l: ActorVSec.Link;
	BEGIN
		l := w.c[j].l;
		IF l # NIL THEN
			(* открытый текст — каналу, как только он проверил вторую сторону; шифрованное он пишет в сокет сам *)
			IF (w.c[j].beg < w.c[j].end) & l.Ready() & l.Write(w.c[j].out^, w.c[j].beg, w.c[j].end - w.c[j].beg) THEN
				w.c[j].beg := 0; w.c[j].end := 0
			END;
			RETURN (l.Flush(w.c[j].fd) # -2) & ~l.Failed()
		END;
		WHILE w.c[j].beg < w.c[j].end DO
			k := Os.hook.NetSend(w.c[j].fd, S.ADR(w.c[j].out[w.c[j].beg]), w.c[j].end - w.c[j].beg);
			IF k > 0 THEN INC(w.c[j].beg, k)
			ELSIF k < 0 THEN RETURN FALSE
			ELSE RETURN TRUE
			END
		END;
		w.c[j].beg := 0; w.c[j].end := 0;
		RETURN TRUE
	END Push;

	PROCEDURE CopyReply (IN b: ARRAY OF BYTE; at, len, res, tag, leader, index: INTEGER; VAR r: VN.Reply);
	BEGIN
		r.res := res; r.tag := tag; r.leader := leader; r.index := index;
		IF len > VN.bodyCap THEN len := 0; r.res := VN.tooBig END;
		r.len := len; IF len > 0 THEN S.MOVE(S.ADR(b[at]), S.ADR(r.data[0]), len) END
	END CopyReply;

	PROCEDURE OnRecord (w: Wire; j: INTEGER; IN b: ARRAY OF BYTE; at, len: INTEGER): BOOLEAN;
	(* под w.lk (снимается на время писем акторам); запись b[at .. at+len-1] с заголовком; FALSE — испорчена *)
		VAR type, f0, f1, f2, f3, f4, dl: INTEGER; f: Fwd; r: VN.Reply; s, to: ActorV.Ref; ok: BOOLEAN; rl: Relay; h: Hi;
			c: VN.Config;
	BEGIN
		S.GET(S.ADR(b[at + 4]), type); S.GET(S.ADR(b[at + 8]), f0); S.GET(S.ADR(b[at + 12]), f1);
		S.GET(S.ADR(b[at + 16]), f2); S.GET(S.ADR(b[at + 20]), f3); S.GET(S.ADR(b[at + 24]), f4);
		dl := len - head; INC(w.received);
		IF (type = tFrame) & (f0 >= 0) & (f0 < Core.maxNodes) THEN
			c := w.local[f0];
			IF (c # NIL) & (dl > 0) THEN
				Grow(w.tmp, 0, dl); S.MOVE(S.ADR(b[at + head]), S.ADR(w.tmp[0]), dl);
				ActorV.SpinUnlock(w.lk); VN.Deliver(c, w.tmp, dl); ActorV.SpinLock(w.lk)
			END;
			RETURN TRUE
		ELSIF ((type = tPropose) OR (type = tQuery)) & (f0 >= 0) & (f0 < Core.maxNodes) & (dl <= VN.bodyCap) THEN
			rl := w.c[j].relay;
			IF rl = NIL THEN
				NEW(rl); rl.w := w; rl.ci := j; rl.gen := w.c[j].gen; w.c[j].relay := rl;
				ActorV.SpinUnlock(w.lk); ok := ActorV.SpawnWith(relayKind, none, h, rl, rl.ref); ActorV.SpinLock(w.lk);
				IF ~ok THEN rl.gen := -1; RETURN TRUE END
			END;
			f.kind := type; f.to := f0; f.slot := f1; f.client := f2; f.seq := f3; f.len := dl;
			IF dl > 0 THEN S.MOVE(S.ADR(b[at + head]), S.ADR(f.body[0]), dl) END;
			to := rl.ref;
			ActorV.SpinUnlock(w.lk); ok := ActorV.Tell(to, f); ActorV.SpinLock(w.lk);
			RETURN TRUE
		ELSIF (type = tReply) & (f0 >= 0) & (f0 < maxSlots) THEN
			IF w.slot[f0].used & (w.slot[f0].tag = f2) THEN
				CopyReply(b, at + head, dl, f1, f2, f3, f4, r);
				IF f0 = syncSlot THEN w.syncReply := r; w.syncDone := TRUE; w.slot[f0].used := FALSE
				ELSE s := w.slot[f0].to; w.slot[f0].used := FALSE;
					ActorV.SpinUnlock(w.lk); ok := ActorV.Tell(s, r); ActorV.SpinLock(w.lk)
				END
			END;
			RETURN TRUE
		END;
		RETURN mutNoRecCheck IN mutations
	END OnRecord;

	PROCEDURE Records (w: Wire; j: INTEGER): BOOLEAN;
	(* под w.lk: разобрать целые записи входного буфера j; FALSE — закрыть *)
		VAR pos, len, n, gen: INTEGER; in: Bytes;
	BEGIN
		pos := 0; gen := w.c[j].gen; in := w.c[j].in;
		LOOP
			n := w.c[j].n;
			IF n - pos < 4 THEN EXIT END;
			S.GET(S.ADR(in[pos]), len);
			IF (len < head) OR (len > recCap) THEN INC(w.bad); RETURN FALSE END;
			IF n - pos < len THEN Grow(w.c[j].in, n, pos + len); in := w.c[j].in; EXIT END;
			IF ~OnRecord(w, j, in^, pos, len) THEN INC(w.bad); RETURN FALSE END;
			IF (j >= w.nc) OR (w.c[j].gen # gen) THEN RETURN TRUE END;	(* закрыто, пока замок был снят *)
			INC(pos, len)
		END;
		IF pos > 0 THEN
			IF w.c[j].n > pos THEN S.MOVE(S.ADR(in[pos]), S.ADR(in[0]), w.c[j].n - pos) END;
			DEC(w.c[j].n, pos)
		END;
		RETURN TRUE
	END Records;

	PROCEDURE StopDead (w: Wire);
	(* остановить ретрансляторы закрытых соединений (вне замка) *)
		VAR r: ActorV.Ref; more: BOOLEAN;
	BEGIN
		LOOP
			ActorV.SpinLock(w.lk);
			more := w.nDead > 0; IF more THEN DEC(w.nDead); r := w.dead[w.nDead] END;
			ActorV.SpinUnlock(w.lk);
			IF ~more THEN EXIT END;
			IF ActorV.Stop(r) THEN END
		END
	END StopDead;

	PROCEDURE Poll* (w: Wire; ms: INTEGER): INTEGER;
	(** Ждёт сокеты до ms мс: открывает исходящие, принимает соединения, читает записи, дописывает исходящие
		буферы. Не из обработчика. Пост: событий обработано. *)
		VAR nf, j, r, fd, k, did, room, b0: INTEGER; map: ARRAY maxConns + 1 OF INTEGER; tls: BOOLEAN;
			l: ActorVSec.Link;
	BEGIN
		did := 0; tls := FALSE;
		ActorV.SpinLock(w.lk);
		(* исходящие без сокета, но с данными — открыть; не открылся — данные теряются *)
		j := w.nc - 1;
		WHILE j >= 0 DO
			IF (w.c[j].fd < 0) & (w.c[j].peer >= 0) & (w.c[j].end > w.c[j].beg) THEN
				fd := Os.hook.NetConnect(w.ip[w.c[j].peer], w.port[w.c[j].peer]);
				IF fd < 0 THEN INC(w.dropped); w.c[j].beg := 0; w.c[j].end := 0
				ELSE
					w.c[j].fd := fd;
					IF w.sec # NIL THEN w.c[j].l := w.sec.Client(w.name[w.c[j].peer]) END
				END
			END;
			IF (w.c[j].fd >= 0) & ((w.c[j].end > w.c[j].beg) OR (w.c[j].l # NIL)) & ~Push(w, j) THEN INC(w.lost); Shut(w, j) END;
			DEC(j)
		END;
		(* слушающий сокет — первым, если есть: у клиента без него (Windows WSAPoll не любит -1) *)
		nf := 0; IF w.ls >= 0 THEN w.fds[0].fd := w.ls; w.fds[0].events := Os.evIn; w.fds[0].revents := 0; nf := 1 END;
		b0 := nf;
		FOR j := 0 TO w.nc - 1 DO
			IF w.c[j].fd >= 0 THEN
				map[nf] := j; w.fds[nf].fd := w.c[j].fd; w.fds[nf].events := Os.evIn; w.fds[nf].revents := 0;
				IF (w.c[j].l = NIL) & (w.c[j].end > w.c[j].beg) OR (w.c[j].l # NIL) & (w.c[j].l.Pending() > 0) THEN
					w.fds[nf].events := Os.evIn + Os.evOut
				END;
				IF (w.c[j].l # NIL) & (w.c[j].l.Buffered() OR w.c[j].l.Failed()) THEN ms := 0; tls := TRUE END;
				INC(nf)
			END
		END;
		ActorV.SpinUnlock(w.lk);
		StopDead(w);
		IF nf = 0 THEN IF ms > 0 THEN Os.hook.SleepUs(ms * 1000) END; RETURN 0 END;
		r := Os.hook.NetPoll(w.fds, nf, ms);
		IF (r <= 0) & ~tls THEN RETURN 0 END;
		ActorV.SpinLock(w.lk);
		(* с конца: Shut ставит на место закрытого последнее соединение, а оно уже пройдено *)
		k := nf - 1;
		WHILE k >= b0 DO
			j := map[k];
			l := NIL; IF j < w.nc THEN l := w.c[j].l END;
			IF (j < w.nc) & (w.c[j].fd = w.fds[k].fd)
				& ((w.fds[k].revents # 0) OR (l # NIL) & (l.Buffered() OR l.Failed())) THEN
				IF (w.c[j].end > w.c[j].beg) & ~Push(w, j) THEN INC(w.lost); Shut(w, j)
				ELSE
					Grow(w.c[j].in, w.c[j].n, w.c[j].n + 65536);
					room := LEN(w.c[j].in^) - w.c[j].n;
					IF l = NIL THEN r := Os.hook.NetRecv(w.c[j].fd, S.ADR(w.c[j].in[w.c[j].n]), room)
					ELSE r := l.Recv(w.c[j].fd, w.c[j].in^, w.c[j].n, room);
						IF (r = -1) & ~Push(w, j) THEN r := -2 END	(* проверка прошла — отдать накопленное *)
					END;
					IF r > 0 THEN
						INC(w.c[j].n, r); INC(did);
						IF ~Records(w, j) & (j < w.nc) THEN Shut(w, j) END
					ELSIF r # -1 THEN INC(w.lost); Shut(w, j)	(* 0 — закрыто, -2 — ошибка, -1 — нечего читать *)
					END
				END
			END;
			DEC(k)
		END;
		IF (b0 = 1) & (w.ls >= 0) & (w.fds[0].revents # 0) THEN
			fd := Os.hook.NetAccept(w.ls);
			IF fd >= 0 THEN
				IF NewConn(w, fd, -1) >= 0 THEN INC(w.accepted); INC(did) ELSE Os.hook.NetClose(fd) END
			END
		END;
		ActorV.SpinUnlock(w.lk);
		StopDead(w);
		RETURN did
	END Poll;

	(* --- ретранслятор (служба) ---------------------------------------------------- *)

	PROCEDURE (VAR a: RelayState) Init* (IN self: ActorV.Ref; obj: ANYPTR);
	BEGIN
		a.r := obj(Relay)
	END Init;

	PROCEDURE (VAR a: RelayState) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR r: Relay; w: Wire; p: VN.Propose; q: VN.Query; i, k, slot, tag: INTEGER; ok: BOOLEAN;
	BEGIN
		r := a.r; w := r.w;
		WITH m: Fwd DO
			IF (m.kind # tPropose) & (m.kind # tQuery) THEN RETURN END;
			IF (m.to < 0) OR (m.to >= Core.maxNodes) OR (w.local[m.to] = NIL) OR ~w.local[m.to].running THEN
				IF m.kind = tPropose THEN k := m.seq ELSE k := m.client END;
				ActorV.SpinLock(w.lk);
				IF (r.gen >= 0) & (r.ci < w.nc) & (w.c[r.ci].gen = r.gen) THEN
					ok := Put(w.c[r.ci], tReply, m.slot, VN.notLeader, k, Core.none, 0, p.body, 0)
				END;
				ActorV.SpinUnlock(w.lk);
				RETURN
			END;
			i := r.next; r.next := (r.next + 1) MOD maxPend;
			r.used[i] := TRUE; r.slot[i] := m.slot;
			IF m.kind = tPropose THEN
				p.client := m.client; p.seq := m.seq; p.len := m.len;
				r.client[i] := m.client; r.key[i] := m.seq; r.tag[i] := m.seq;
				IF m.len > 0 THEN S.MOVE(S.ADR(m.body[0]), S.ADR(p.body[0]), m.len) END;
				ok := ActorV.TellFrom(w.local[m.to].ref, p, self)
			ELSE	(* тег чтения — свой: теги разных клиентов одного соединения совпадают *)
				r.qn := r.qn MOD 7FFFFFFEH + 1;
				q.tag := r.qn; q.len := m.len;
				r.client[i] := 0; r.key[i] := r.qn; r.tag[i] := m.client;
				IF m.len > 0 THEN S.MOVE(S.ADR(m.body[0]), S.ADR(q.body[0]), m.len) END;
				ok := ActorV.TellFrom(w.local[m.to].ref, q, self)
			END
		| m: VN.Reply DO
			slot := -1; k := 0; i := r.next;
			WHILE (slot < 0) & (k < maxPend) DO
				i := (i + maxPend - 1) MOD maxPend;	(* от свежих к старым *)
				IF r.used[i] & (r.client[i] = m.client) & (r.key[i] = m.tag) THEN slot := r.slot[i]; tag := r.tag[i]; r.used[i] := FALSE END;
				INC(k)
			END;
			IF slot >= 0 THEN
				ActorV.SpinLock(w.lk);
				IF (r.gen >= 0) & (r.ci < w.nc) & (w.c[r.ci].gen = r.gen) THEN
					ok := Put(w.c[r.ci], tReply, slot, m.res, tag, m.leader, m.index, m.data, m.len)
				END;
				ActorV.SpinUnlock(w.lk)
			END
		ELSE
		END
	END Receive;

	(* --- заглушка (клиент) -------------------------------------------------------- *)

	PROCEDURE TakeSlot (w: Wire; tag: INTEGER; IN to: ActorV.Ref): INTEGER;
	(* под w.lk: ячейка для ответа; занятые переиспользуются по кругу (ответ на старый запрос потерян) *)
		VAR i: INTEGER;
	BEGIN
		i := w.nextSlot; w.nextSlot := w.nextSlot MOD (maxSlots - 1) + 1;	(* 1 .. maxSlots-1; 0 — Call *)
		w.slot[i].used := TRUE; w.slot[i].tag := tag; w.slot[i].to := to;
		RETURN i
	END TakeSlot;

	PROCEDURE (VAR a: StubState) Init* (IN self: ActorV.Ref; obj: ANYPTR);
	BEGIN
		a.s := obj(Stub)
	END Init;

	PROCEDURE (VAR a: StubState) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR s: Stub; w: Wire; from: ActorV.Ref; i: INTEGER; ok: BOOLEAN;
	BEGIN
		s := a.s; w := s.w;
		WITH m: VN.Propose DO
			ActorV.Sender(m, from);
			IF (m.len < 0) OR (m.len > VN.bodyCap) THEN RETURN END;
			ActorV.SpinLock(w.lk); i := TakeSlot(w, m.seq, from); ActorV.SpinUnlock(w.lk);
			ok := Enqueue(w, s.id, tPropose, i, m.client, m.seq, 0, m.body, m.len)
		| m: VN.Query DO
			ActorV.Sender(m, from);
			IF (m.len < 0) OR (m.len > VN.bodyCap) THEN RETURN END;
			ActorV.SpinLock(w.lk); i := TakeSlot(w, m.tag, from); ActorV.SpinUnlock(w.lk);
			ok := Enqueue(w, s.id, tQuery, i, m.tag, 0, 0, m.body, m.len)
		ELSE
		END
	END Receive;

	(* --- интерфейс ---------------------------------------------------------------- *)

	PROCEDURE New* (IN listen: ARRAY OF CHAR; OUT w: Wire; OUT res: INTEGER);
	(** Провод процесса, слушающий listen ("a.b.c.d:port"); listen = "" — только исходящие (клиент).
		Пост: res = 0 — w готов; иначе w = NIL: 1 — адрес, 2 — сокет, 3 — bind/listen. *)
		VAR ip, port, ls, i: INTEGER;
	BEGIN
		w := NIL; ls := -1;
		IF listen # "" THEN
			IF ~ParseAdr(listen, ip, port) THEN res := 1; RETURN END;
			ls := Os.hook.NetListen(ip, port, 64);
			IF ls = -2 THEN res := 2; RETURN END;
			IF ls < 0 THEN res := 3; RETURN END
		END;
		NEW(w); w.ls := ls; w.nc := 0; w.nextSlot := 1; w.timeoutMs := 300; w.giveUpMs := 10000;
		FOR i := 0 TO Core.maxNodes - 1 DO w.pc[i] := -1 END;
		res := 0
	END New;

	PROCEDURE Peer* (w: Wire; id: INTEGER; IN adr: ARRAY OF CHAR);
	(** Адрес процесса узла id. Пред: 0 <= id < RaftCore.maxNodes — 20; адрес разбирается — 21. *)
	BEGIN
		ASSERT((id >= 0) & (id < Core.maxNodes), 20);
		ActorV.SpinLock(w.lk);
		IF ~ParseAdr(adr, w.ip[id], w.port[id]) THEN ActorV.SpinUnlock(w.lk); HALT(21) END;
		IF id >= w.ns THEN w.ns := id + 1 END;
		ActorV.SpinUnlock(w.lk)
	END Peer;

	PROCEDURE Secure* (w: Wire; c: ActorVSec.Config);
	(** Все соединения провода — через каналы c (ActorVTls.Config); соседи — PeerAs. Пред: соединений нет — 20. *)
	BEGIN
		ASSERT(w.nc = 0, 20);
		w.sec := c
	END Secure;

	PROCEDURE PeerAs* (w: Wire; id: INTEGER; IN adr, name: ARRAY OF CHAR);
	(** Как Peer; при Secure сертификат соседа id обязан нести имя name. *)
	BEGIN
		Peer(w, id, adr);
		ActorV.SpinLock(w.lk); w.name[id] := name$; ActorV.SpinUnlock(w.lk)
	END PeerAs;

	PROCEDURE AddNode* (w: Wire; c: VN.Config);
	(** Узел этого процесса: кадры к нему — прямо, запросы клиентов — его актору. Пред: c.wire = w — 20. *)
	BEGIN
		ASSERT(c.wire = w, 20);
		w.local[c.id] := c; IF c.id >= w.ns THEN w.ns := c.id + 1 END
	END AddNode;

	PROCEDURE StubRef* (w: Wire; id: INTEGER; OUT r: ActorV.Ref);
	(** Адрес заглушки узла службы id (создаётся при первом вызове): Propose и Query ей уходят узлу id, ответ —
		отправителю. Пред: адрес узла задан (Peer) — 20. *)
		VAR s: Stub; h: Hi;
	BEGIN
		ASSERT((id >= 0) & (id < Core.maxNodes) & (w.port[id] > 0), 20);
		IF w.stub[id] = NIL THEN
			NEW(s); s.w := w; s.id := id;
			IF ActorV.SpawnWith(stubKind, none, h, s, s.ref) THEN w.stub[id] := s END
		END;
		IF w.stub[id] = NIL THEN ActorV.Clear(r) ELSE r := w.stub[id].ref END
	END StubRef;

	PROCEDURE Call* (w: Wire; write: BOOLEAN; client, seq: INTEGER; IN body: ARRAY OF BYTE; len: INTEGER;
		VAR r: VN.Reply): BOOLEAN;
	(** Синхронно, не из обработчика: команда (write: сеанс client, номер seq) или чтение (тег seq) узлу, которого
		считаем лидером; ждёт ответа, крутя Poll и pump; notLeader — к подсказке или к следующему узлу; lost — повтор
		тем же номером. Пред: 0 <= len <= bodyCap — 20; узлы заданы (Peer) — 21.
		Пост: TRUE — r.res = ok; FALSE — не дождались за giveUpMs или tooBig (r.res). *)
		VAR t0, t1, now: LONGINT; type, f2, f3, i: INTEGER; sent: BOOLEAN;
	BEGIN
		ASSERT((len >= 0) & (len <= VN.bodyCap), 20); ASSERT(w.ns > 0, 21);
		INC(w.calls);
		IF write THEN type := tPropose; f2 := client; f3 := seq ELSE type := tQuery; f2 := seq; f3 := 0 END;
		t0 := Os.hook.NowMs();
		LOOP
			i := 0; WHILE (i < w.ns) & (w.port[w.leader MOD w.ns] <= 0) DO w.leader := (w.leader + 1) MOD w.ns; INC(i) END;
			ActorV.SpinLock(w.lk);
			w.syncDone := FALSE; w.slot[syncSlot].used := TRUE; w.slot[syncSlot].tag := seq;
			ActorV.SpinUnlock(w.lk);
			sent := Enqueue(w, w.leader MOD w.ns, type, syncSlot, f2, f3, 0, body, len);
			t1 := Os.hook.NowMs();
			REPEAT
				IF w.pump # NIL THEN w.pump END;
				IF Poll(w, 1) = 0 THEN END;
				now := Os.hook.NowMs()
			UNTIL w.syncDone OR (now - t1 >= w.timeoutMs);
			IF w.syncDone THEN
				r := w.syncReply;
				IF r.res = VN.ok THEN RETURN TRUE
				ELSIF r.res = VN.tooBig THEN RETURN FALSE
				ELSIF (r.res = VN.notLeader) & (r.leader >= 0) & (r.leader < w.ns) & (r.leader # w.leader MOD w.ns) THEN
					w.leader := r.leader
				ELSE
					w.leader := (w.leader + 1) MOD w.ns;
					REPEAT IF w.pump # NIL THEN w.pump END; IF Poll(w, 5) = 0 THEN END UNTIL Os.hook.NowMs() - t1 >= 20
				END
			ELSE w.leader := (w.leader + 1) MOD w.ns
			END;
			IF Os.hook.NowMs() - t0 >= w.giveUpMs THEN
				ActorV.SpinLock(w.lk); w.slot[syncSlot].used := FALSE; ActorV.SpinUnlock(w.lk);
				INC(w.gaveUp); r.res := VN.lost; RETURN FALSE
			END;
			INC(w.retries)
		END
	END Call;

	PROCEDURE Pending* (w: Wire): INTEGER;
	(** Пост: байт в исходящих буферах. *)
		VAR i, s: INTEGER;
	BEGIN
		ActorV.SpinLock(w.lk);
		s := 0;
		FOR i := 0 TO w.nc - 1 DO
			INC(s, w.c[i].end - w.c[i].beg);
			IF w.c[i].l # NIL THEN INC(s, w.c[i].l.Pending()) END
		END;
		ActorV.SpinUnlock(w.lk);
		RETURN s
	END Pending;

	PROCEDURE Shutdown* (w: Wire);
	(** Закрыть все сокеты (как падение процесса для соседей). *)
		VAR i: INTEGER;
	BEGIN
		ActorV.SpinLock(w.lk);
		IF w.ls >= 0 THEN Os.hook.NetClose(w.ls); w.ls := -1 END;
		WHILE w.nc > 0 DO Shut(w, w.nc - 1) END;
		ActorV.SpinUnlock(w.lk);
		StopDead(w);
		FOR i := 0 TO Core.maxNodes - 1 DO
			IF w.stub[i] # NIL THEN IF ActorV.Stop(w.stub[i].ref) THEN END; w.stub[i] := NIL END
		END
	END Shutdown;

	PROCEDURE Init;
		VAR rs: RelayState; ss: StubState; res: INTEGER; f: Fwd;
	BEGIN
		ActorV.Clear(none);
		ActorV.RegisterKind(rs, relayKind, res); ASSERT(res = 0, 60);
		ActorV.RegisterKind(ss, stubKind, res); ASSERT(res = 0, 61);
		ActorV.RegisterMsg(f, res); ASSERT(res = 0, 62)
	END Init;

BEGIN
	Init
END RaftVNodeTcp.

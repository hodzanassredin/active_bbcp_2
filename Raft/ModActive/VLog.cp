MODULE RaftVLog;
(** Журнал пачек ActorVGrain на Raft (ADR 0096). Журнальный вид ActorVGrain пишет пачки в RaftVLog.Log
	(ActorVGrain.SetLog), запись стойкая, когда большинство узлов службы зафиксировало её.

	Автомат (Machine) на узлах RaftVNode держит записи журнала: основание base (срезано по него) и записи base+1 ..
	last. Тело команды Raft — не больше RaftVNode.bodyCap байт, поэтому пачка идёт кусками: Frag (сеанс, смещение,
	байты) копит пачку у сеанса, Commit (сеанс, длина) делает из неё следующую запись и отвечает её номером. Повтор
	куска тем же номером сеанса отсекает RaftSm, повтор того же смещения — сам автомат. Trim(upto) срезает записи.
	Чтение Read(seq, off) отдаёт кусок записи seq (или первой после base) через ReadIndex. Снимок — основание,
	записи и недособранные пачки.

	Клиент (Log) — для кода вне обработчика (ActorVGrain.Flush, Replay): синхронные вызовы RaftVNodeTcp.Call к
	службе в других процессах (или в этом же, через провод с pump). Номер сеанса client — новый для каждого
	воплощения Log. Append = FALSE — «не записано или неизвестно»: ActorVGrain считает это отказом журнала. *)

	IMPORT S := SYSTEM, RaftSm, VN := RaftVNode, T := RaftVNodeTcp, VG := ActorVGrain;

	CONST
		opFrag = 1; opCommit = 2; opTrim = 3; qRead = 4;
		maxPend = 64;
		fragCap = VN.bodyCap - 16;
		readHead = 32;
		chunkCap = VN.bodyCap - readHead;
		(** порчи — только для тестов *)
		mutNoOffCheck* = 0;	(** Frag не сверяет смещение: повтор куска дописывается дважды *)
		mutTrimKeep* = 1;	(** Trim не двигает основание *)

	TYPE
		Bytes = RaftSm.Bytes;
		Recs = POINTER TO ARRAY OF Bytes;

		Pend = RECORD client, n: INTEGER; b: Bytes END;

		Machine* = POINTER TO RECORD (RaftSm.StateMachine)
			base-, last-: LONGINT;
			r: Recs;	(* r[k] — запись base + 1 + k *)
			p: ARRAY maxPend OF Pend; np: INTEGER
		END;

		Log* = POINTER TO LIMITED RECORD (VG.Log)
			w-: T.Wire;
			client-, seq: INTEGER;
			tag: INTEGER;
			appended-, failed-: LONGINT;
			buf: Bytes;
			body: ARRAY VN.bodyCap OF BYTE
		END;

	VAR
		mutations*: SET;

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
	(* кусками по 16 бит: на i386 деление LONGINT не на степень двойки — трап 143 *)
		VAR k, v: INTEGER;
	BEGIN
		FOR k := 0 TO 3 DO
			v := SHORT(x MOD 10000H); x := x DIV 10000H;
			b[p] := Byte(v); b[p + 1] := Byte(v DIV 256); INC(p, 2)
		END
	END PutL;

	PROCEDURE Get (IN b: ARRAY OF BYTE; len: INTEGER; VAR p: INTEGER; VAR good: BOOLEAN): INTEGER;
		VAR x: INTEGER;
	BEGIN
		IF ~good OR (p < 0) OR (p + 4 > len) THEN good := FALSE; RETURN 0 END;
		x := b[p] MOD 256 + b[p + 1] MOD 256 * 100H + b[p + 2] MOD 256 * 10000H + ASH(LONG(b[p + 3]), 24);
		INC(p, 4); RETURN x
	END Get;

	PROCEDURE GetL (IN b: ARRAY OF BYTE; len: INTEGER; VAR p: INTEGER; VAR good: BOOLEAN): LONGINT;
		VAR k, v: INTEGER; x: LONGINT;
	BEGIN
		IF ~good OR (p < 0) OR (p + 8 > len) THEN good := FALSE; RETURN 0 END;
		x := 0;
		FOR k := 3 TO 0 BY -1 DO
			v := b[p + 2 * k] MOD 256 + b[p + 2 * k + 1] MOD 256 * 256;
			IF (k = 3) & (v >= 8000H) THEN DEC(v, 10000H) END;
			x := x * 10000H + v
		END;
		INC(p, 8); RETURN x
	END GetL;

	PROCEDURE ResL (x: LONGINT): Bytes;
		VAR b: Bytes; p: INTEGER;
	BEGIN
		NEW(b, 8); p := 0; PutL(b, p, x); RETURN b
	END ResL;

	(* --- автомат ---------------------------------------------------------------- *)

	PROCEDURE (m: Machine) Count (): INTEGER, NEW;
	BEGIN
		RETURN SHORT(m.last - m.base)
	END Count;

	PROCEDURE (m: Machine) Pend (client: INTEGER; make: BOOLEAN): INTEGER, NEW;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < m.np) & (m.p[i].client # client) DO INC(i) END;
		IF i < m.np THEN RETURN i END;
		IF ~make THEN RETURN -1 END;
		IF m.np = maxPend THEN	(* вытеснить самую старую недособранную пачку *)
			FOR i := 0 TO maxPend - 2 DO m.p[i] := m.p[i + 1] END;
			DEC(m.np)
		END;
		i := m.np; INC(m.np); m.p[i].client := client; m.p[i].n := 0; m.p[i].b := NIL;
		RETURN i
	END Pend;

	PROCEDURE (m: Machine) Add (b: Bytes), NEW;
		VAR nr: Recs; k, n: INTEGER;
	BEGIN
		n := m.Count();
		IF (m.r = NIL) OR (n = LEN(m.r^)) THEN
			IF m.r = NIL THEN NEW(nr, 16) ELSE NEW(nr, 2 * LEN(m.r^)) END;
			FOR k := 0 TO n - 1 DO nr[k] := m.r[k] END;
			m.r := nr
		END;
		m.r[n] := b; INC(m.last)
	END Add;

	PROCEDURE (m: Machine) Trim (upto: LONGINT), NEW;
		VAR d, k, n: INTEGER;
	BEGIN
		IF upto > m.last THEN upto := m.last END;
		IF (upto <= m.base) OR (mutTrimKeep IN mutations) THEN RETURN END;
		d := SHORT(upto - m.base); n := m.Count();
		FOR k := 0 TO n - d - 1 DO m.r[k] := m.r[k + d] END;
		FOR k := n - d TO n - 1 DO m.r[k] := NIL END;
		m.base := upto
	END Trim;

	PROCEDURE (m: Machine) Apply* (index: INTEGER; IN cmd: ARRAY OF BYTE; beg, len: INTEGER): Bytes;
		VAR p, op, client, off, i, n, k: INTEGER; good: BOOLEAN; nb, b: Bytes; x: LONGINT;
	BEGIN
		p := beg; good := TRUE; op := Get(cmd, beg + len, p, good);
		IF op = opFrag THEN
			client := Get(cmd, beg + len, p, good); off := Get(cmd, beg + len, p, good);
			n := beg + len - p;
			IF ~good OR (n <= 0) OR (off < 0) THEN RETURN ResL(-1) END;
			i := m.Pend(client, TRUE);
			IF off = 0 THEN m.p[i].n := 0 END;
			IF (off < m.p[i].n) & ~(mutNoOffCheck IN mutations) THEN RETURN ResL(m.p[i].n) END;	(* повтор куска *)
			IF (off > m.p[i].n) & ~(mutNoOffCheck IN mutations) THEN RETURN ResL(-1) END;
			IF m.p[i].n > MAX(INTEGER) DIV 2 - n THEN RETURN ResL(-1) END;	(* пачка до 1 ГиБ: k * 2 ниже не переносится *)
			b := m.p[i].b;
			IF (b = NIL) OR (LEN(b^) < m.p[i].n + n) THEN
				k := 4096; WHILE k < m.p[i].n + n DO k := k * 2 END;
				NEW(nb, k); IF m.p[i].n > 0 THEN S.MOVE(S.ADR(b[0]), S.ADR(nb[0]), m.p[i].n) END;
				m.p[i].b := nb; b := nb
			END;
			S.MOVE(S.ADR(cmd[p]), S.ADR(b[m.p[i].n]), n); INC(m.p[i].n, n);
			RETURN ResL(m.p[i].n)
		ELSIF op = opCommit THEN
			client := Get(cmd, beg + len, p, good); n := Get(cmd, beg + len, p, good);
			i := m.Pend(client, FALSE);
			IF ~good OR (i < 0) OR (n <= 0) OR (m.p[i].n # n) THEN RETURN ResL(-1) END;
			NEW(nb, n); S.MOVE(S.ADR(m.p[i].b[0]), S.ADR(nb[0]), n);
			m.p[i].n := 0;
			m.Add(nb);
			RETURN ResL(m.last)
		ELSIF op = opTrim THEN
			x := GetL(cmd, beg + len, p, good);
			IF ~good THEN RETURN ResL(-1) END;
			m.Trim(x);
			RETURN ResL(m.base)
		END;
		RETURN ResL(-1)
	END Apply;

	PROCEDURE (m: Machine) Query* (IN q: ARRAY OF BYTE; len: INTEGER): Bytes;
	(* ответ: base, last, seq (8 байт), длина записи (-1 — записи нет), смещение, кусок *)
		VAR p, op, off, total, n: INTEGER; good: BOOLEAN; seq: LONGINT; b, rec: Bytes;
	BEGIN
		p := 0; good := TRUE; op := Get(q, len, p, good); seq := GetL(q, len, p, good); off := Get(q, len, p, good);
		IF ~good OR (op # qRead) THEN RETURN ResL(-1) END;
		IF seq <= m.base THEN seq := m.base + 1; off := 0 END;
		IF seq > m.last THEN total := -1; rec := NIL ELSE rec := m.r[SHORT(seq - m.base - 1)]; total := LEN(rec^) END;
		IF (off < 0) OR (total >= 0) & (off > total) THEN off := 0 END;
		n := 0; IF total > 0 THEN n := total - off; IF n > chunkCap THEN n := chunkCap END END;
		NEW(b, readHead + n);
		p := 0; PutL(b, p, m.base); PutL(b, p, m.last); PutL(b, p, seq); Put(b, p, total); Put(b, p, off);
		IF n > 0 THEN S.MOVE(S.ADR(rec[off]), S.ADR(b[readHead]), n) END;
		RETURN b
	END Query;

	PROCEDURE (m: Machine) Snapshot* (): Bytes;
		VAR size, k, p: INTEGER; b: Bytes;
	BEGIN
		size := 20;
		FOR k := 0 TO m.Count() - 1 DO INC(size, 4 + LEN(m.r[k]^)) END;
		FOR k := 0 TO m.np - 1 DO INC(size, 8 + m.p[k].n) END;
		NEW(b, size); p := 0;
		PutL(b, p, m.base); Put(b, p, m.Count()); Put(b, p, m.np);
		FOR k := 0 TO m.Count() - 1 DO
			Put(b, p, LEN(m.r[k]^)); S.MOVE(S.ADR(m.r[k][0]), S.ADR(b[p]), LEN(m.r[k]^)); INC(p, LEN(m.r[k]^))
		END;
		FOR k := 0 TO m.np - 1 DO
			Put(b, p, m.p[k].client); Put(b, p, m.p[k].n);
			IF m.p[k].n > 0 THEN S.MOVE(S.ADR(m.p[k].b[0]), S.ADR(b[p]), m.p[k].n); INC(p, m.p[k].n) END
		END;
		Put(b, p, 0);
		RETURN b
	END Snapshot;

	PROCEDURE (m: Machine) Restore* (b: Bytes);
	(** Испорченный или чужой снимок (длина вне остатка, отрицательная, лишние пачки) — отказ: пустое
		состояние (base = last = 0, нет пачек), как у b = NIL. Длины сверяются с остатком снимка
		len > LEN(b) - p, без переноса p + len через MAX(INTEGER). *)
		VAR p, n, np, k, len: INTEGER; good: BOOLEAN; x: Bytes;
	BEGIN
		m.base := 0; m.last := 0; m.r := NIL; m.np := 0;
		IF b = NIL THEN RETURN END;
		p := 0; good := TRUE;
		m.base := GetL(b, LEN(b^), p, good); n := Get(b, LEN(b^), p, good); np := Get(b, LEN(b^), p, good);
		IF ~good OR (n < 0) OR (np < 0) OR (np > maxPend) OR (m.base < 0) THEN m.base := 0; RETURN END;
		m.last := m.base;
		k := 0;
		WHILE good & (k < n) DO
			len := Get(b, LEN(b^), p, good);
			IF ~good OR (len <= 0) OR (len > LEN(b^) - p) THEN good := FALSE
			ELSE NEW(x, len); S.MOVE(S.ADR(b[p]), S.ADR(x[0]), len); INC(p, len); m.Add(x)
			END;
			INC(k)
		END;
		k := 0;
		WHILE good & (k < np) DO
			m.p[k].client := Get(b, LEN(b^), p, good); len := Get(b, LEN(b^), p, good); m.p[k].n := 0; m.p[k].b := NIL;
			IF ~good OR (len < 0) OR (len > LEN(b^) - p) THEN good := FALSE
			ELSIF len > 0 THEN
				NEW(x, len); S.MOVE(S.ADR(b[p]), S.ADR(x[0]), len); INC(p, len); m.p[k].b := x; m.p[k].n := len
			END;
			INC(k)
		END;
		IF good THEN m.np := np
		ELSE
			m.base := 0; m.last := 0; m.r := NIL;
			FOR k := 0 TO maxPend - 1 DO m.p[k].client := 0; m.p[k].n := 0; m.p[k].b := NIL END
		END
	END Restore;

	PROCEDURE NewMachine* (): RaftSm.StateMachine;
		VAR m: Machine;
	BEGIN
		NEW(m); RETURN m
	END NewMachine;

	(* --- клиент ------------------------------------------------------------------- *)

	PROCEDURE (l: Log) Write (len: INTEGER; OUT res: LONGINT): BOOLEAN, NEW;
		VAR r: VN.Reply; p: INTEGER; good: BOOLEAN;
	BEGIN
		INC(l.seq);
		IF ~T.Call(l.w, TRUE, l.client, l.seq, l.body, len, r) THEN RETURN FALSE END;
		p := 0; good := TRUE; res := GetL(r.data, r.len, p, good);
		RETURN good
	END Write;

	PROCEDURE (l: Log) Append* (IN b: ARRAY OF BYTE; len: INTEGER; OUT seq: LONGINT): BOOLEAN;
		VAR off, n, p: INTEGER; res: LONGINT;
	BEGIN
		ASSERT((len > 0) & (len <= LEN(b)), 20);
		seq := 0; off := 0;
		WHILE off < len DO
			n := len - off; IF n > fragCap THEN n := fragCap END;
			p := 0; Put(l.body, p, opFrag); Put(l.body, p, l.client); Put(l.body, p, off);
			S.MOVE(S.ADR(b[off]), S.ADR(l.body[p]), n);
			IF ~l.Write(p + n, res) OR (res # off + n) THEN INC(l.failed); RETURN FALSE END;
			INC(off, n)
		END;
		p := 0; Put(l.body, p, opCommit); Put(l.body, p, l.client); Put(l.body, p, len);
		IF ~l.Write(p, res) OR (res <= 0) THEN INC(l.failed); RETURN FALSE END;
		seq := res; INC(l.appended);
		RETURN TRUE
	END Append;

	PROCEDURE (l: Log) Read* (rd: VG.LogReader): BOOLEAN;
		VAR r: VN.Reply; q: ARRAY 16 OF BYTE; p, total, off, n: INTEGER; good: BOOLEAN; seq, s, base, last: LONGINT;
			nb: Bytes;
	BEGIN
		ASSERT(rd # NIL, 20);
		seq := 0; off := 0;
		LOOP
			p := 0; Put(q, p, qRead); PutL(q, p, seq); Put(q, p, off);
			INC(l.tag);
			IF ~T.Call(l.w, FALSE, 0, l.tag, q, p, r) THEN RETURN FALSE END;
			p := 0; good := TRUE;
			base := GetL(r.data, r.len, p, good); last := GetL(r.data, r.len, p, good); s := GetL(r.data, r.len, p, good);
			total := Get(r.data, r.len, p, good); n := Get(r.data, r.len, p, good);
			IF ~good THEN RETURN FALSE END;
			IF total < 0 THEN RETURN TRUE END;
			IF (s # seq) OR (n # off) THEN off := 0; seq := s END;	(* срезано под нами или первое чтение *)
			n := r.len - readHead;
			(* ответ службы: кусок не длиннее остатка записи, длина записи без переноса в NEW *)
			IF (n < 0) OR (n > total - off) OR (total > MAX(INTEGER) - 4096) THEN RETURN FALSE END;
			IF (l.buf = NIL) OR (LEN(l.buf^) < total) THEN
				NEW(nb, total + 4096); IF off > 0 THEN S.MOVE(S.ADR(l.buf[0]), S.ADR(nb[0]), off) END; l.buf := nb
			END;
			IF n > 0 THEN S.MOVE(S.ADR(r.data[readHead]), S.ADR(l.buf[off]), n) END;
			INC(off, n);
			IF off >= total THEN
				IF ~rd.Batch(seq, l.buf, total) THEN RETURN TRUE END;
				INC(seq); off := 0
			ELSIF n <= 0 THEN RETURN FALSE
			END
		END
	END Read;

	PROCEDURE (l: Log) Trim* (upto: LONGINT): BOOLEAN;
		VAR p: INTEGER; res: LONGINT;
	BEGIN
		IF upto <= 0 THEN RETURN TRUE END;
		p := 0; Put(l.body, p, opTrim); PutL(l.body, p, upto);
		RETURN l.Write(p, res) & (res >= 0)
	END Trim;

	PROCEDURE New* (w: T.Wire; client: INTEGER): Log;
	(** Журнал на службе за проводом w (узлы заданы RaftVNodeTcp.Peer); client — номер сеанса Raft, новый для
		каждого воплощения. Пред: w # NIL — 20; client > 0 — 21. *)
		VAR l: Log;
	BEGIN
		ASSERT(w # NIL, 20); ASSERT(client > 0, 21);
		NEW(l); l.w := w; l.client := client;
		RETURN l
	END New;

END RaftVLog.

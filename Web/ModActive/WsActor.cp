MODULE WebWsActor;
(** Мост WebSocket → актор нового ядра (ActorV; ADR 0091): сообщение клиента становится письмом актору,
	ответ актор шлёт по номеру соединения.

	Письма — записи без указателей (ActorV.Msg): номер соединения, длина, признак двоичного и данные
	(до maxData байт; длиннее — соединение закрывается с 1009). Письмо Letter копируется по
	использованной длине (Used): короткое сообщение занимает малый блок и проходит в ящик
	актор-задачи ActorVTask (запись до ActorVTask.slotMax байт, то есть данные до slotMax - 16).
	Адресат получает Opened, Letter и Closed и отвечает Bridge.Send(id, ...) — тем же потоком, в
	котором крутится сервер: последовательный исполнитель ActorV в главном цикле (Attach или Run);
	из рабочих нитей StartWorkers звать Send нельзя.

	Письмо, которое адресат не принял (не жив, ящик полон), не теряется молча: оно в счёте lost.
	Таблица номеров — массив, номер даётся по возрастанию и не повторяется.

	Длинные сообщения актор-задаче. Ящик ActorVTask принимает запись до slotMax (256) байт, а сообщение
	WebSocket бывает длиннее. Мост, созданный NewTask(to, maxLen), сообщение до chunkData (240) байт
	шлёт письмом Letter, как и раньше, а длиннее — нарезкой на письма Chunk: номер куска seq с нуля,
	last у последнего, binary — признак сообщения, id — соединение. Куски одного сообщения идут подряд,
	в порядке. Сообщение длиннее maxLen закрывает соединение кодом 1009. Сообщение, которое адресат
	принял не целиком (не жив, ящик ActorV полон), считается в lost один раз, оставшиеся куски не шлются:
	Куски идут через ящик-актор ActorV задачи, а в её кольцо (mailCap писем) попадают при разборе; кольцо
	переполнилось — кусок в счёте ActorVTask.Dropped задачи, а Assemble видит разрыв (badOrder).
	maxLen держи не больше (mailCap - запас) * chunkData. Обычный актор ActorV берёт любое сообщение до maxData одним Letter (New).
	Сборка у задачи — Assemble без выделений из кучи: состояние Asm (по одному на соединение) и буфер
	задаёт вызывающий:

	  VAR a: Asm; buf: ARRAY 4096 OF BYTE;      (* в Main задачи; Clear(a) один раз *)
	  IF t.Get(ck) THEN
	    CASE Assemble(a, ck, buf) OF
	      done: ... a.len байт в buf, a.binary ...
	    | badOrder, tooBig: (* сообщение потеряно: a.broken, ждём seq 0 *)
	    ELSE (* more *) END
	  END

	Кусок не по порядку (потерян, переставлен) Assemble отбрасывает вместе с начатым сообщением и ждёт
	seq 0; число прерванных сообщений — a.broken. *)

	IMPORT ActorV, WebWsServer;

	CONST
		maxData* = ActorV.maxMsg - 16;	(** наибольшее сообщение: Letter ровно в наибольший блок ActorV *)
		chunkData* = 240;	(** данные куска: Chunk ровно в slotMax (256) ActorVTask; тест сверяет *)
		more* = 0; done* = 1; badOrder* = 2; tooBig* = 3;	(** итог Assemble *)
		head = 16;	(* байт Letter до data: поле от 8 байт — со смещения, кратного 8 (раскладка i386 = amd64) *)

	TYPE
		Opened* = RECORD (ActorV.Msg) id*: INTEGER END;
		Closed* = RECORD (ActorV.Msg) id*, code*: INTEGER END;
		Letter* = RECORD (ActorV.Msg)
			id*, len*: INTEGER;
			binary*: BOOLEAN;
			pad: ARRAY 3 OF BYTE;	(* массив выравнивается на 4: binary на 8, pad на 12, data на 16 *)
			data*: ARRAY maxData OF BYTE
		END;

		Chunk* = RECORD (ActorV.Msg)
			id*, len*, seq*: INTEGER;
			last*, binary*: BOOLEAN;
			pad: ARRAY 2 OF BYTE;	(* last на 12, binary на 13, pad на 14, data на 16 *)
			data*: ARRAY chunkData OF BYTE
		END;

		Asm* = RECORD	(** сборка одного сообщения у задачи; начало — Clear *)
			len-: INTEGER;	(** длина собранного (после done) или набранного *)
			binary-: BOOLEAN;
			next: INTEGER;	(* 0 — ждём seq 0; иначе — какой кусок ждём *)
			broken-: INTEGER	(** сообщений прервано: кусок не по порядку или потерян *)
		END;

		Slot = RECORD id: INTEGER; ws: WebWsServer.Ws END;
		Slots = POINTER TO ARRAY OF Slot;

		Bridge* = POINTER TO RECORD (WebWsServer.Listener)
			to: ActorV.Ref;
			slots: Slots; n: INTEGER;
			nextId: INTEGER;
			limit, chunked: INTEGER;	(* наибольшее сообщение; 1 — адресат принимает куски *)
			lost-: INTEGER	(** писем, которые адресат не принял *)
		END;

	PROCEDURE (IN m: Letter) Used* (): INTEGER;
	BEGIN
		RETURN head + m.len
	END Used;

	PROCEDURE (IN m: Chunk) Used* (): INTEGER;
	BEGIN
		RETURN head + m.len
	END Used;

	PROCEDURE New* (IN to: ActorV.Ref): Bridge;
		(** Адресат — актор ActorV: сообщение до maxData одним письмом Letter. *)
		VAR b: Bridge;
	BEGIN
		NEW(b); b.to := to; NEW(b.slots, 16); b.nextId := 1; b.limit := maxData;
		RETURN b
	END New;

	PROCEDURE NewTask* (IN to: ActorV.Ref; maxLen: INTEGER): Bridge;
		(** Адресат — актор-задача ActorVTask: сообщение до chunkData — Letter, длиннее, до maxLen, — куски Chunk. *)
		VAR b: Bridge;
	BEGIN
		b := New(to); b.chunked := 1;
		IF maxLen > maxData THEN maxLen := maxData END;
		IF maxLen < chunkData THEN maxLen := chunkData END;
		b.limit := maxLen;
		RETURN b
	END NewTask;

	PROCEDURE Clear* (VAR a: Asm);
		(** Начальное состояние: локальная запись без указателей в BlackBox не обнуляется — вызови Clear. *)
	BEGIN
		a.len := 0; a.binary := FALSE; a.next := 0; a.broken := 0
	END Clear;

	PROCEDURE Assemble* (VAR a: Asm; IN c: Chunk; VAR buf: ARRAY OF BYTE): INTEGER;
		(** Кусок c в сборку a, данные в buf (буфер вызывающего). more — ждём следующий; done — сообщение
			целиком в buf[0..a.len-1]; badOrder — кусок не по порядку, начатое сообщение брошено; tooBig —
			не влезает в buf, брошено. После badOrder и tooBig куски до seq 0 игнорируются. *)
		VAR i: INTEGER;
	BEGIN
		IF c.seq = 0 THEN
			IF a.next > 0 THEN INC(a.broken) END;
			a.next := 0; a.len := 0; a.binary := c.binary
		ELSIF c.seq # a.next THEN
			IF a.next > 0 THEN INC(a.broken) END;
			a.next := 0; a.len := 0;
			RETURN badOrder
		END;
		IF a.len + c.len > LEN(buf) THEN a.next := 0; a.len := 0; RETURN tooBig END;
		FOR i := 0 TO c.len - 1 DO buf[a.len + i] := c.data[i] END;
		INC(a.len, c.len);
		IF c.last THEN a.next := 0; RETURN done END;
		a.next := c.seq + 1;
		RETURN more
	END Assemble;

	PROCEDURE (b: Bridge) Find (id: INTEGER): INTEGER, NEW;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO b.n - 1 DO IF b.slots[i].id = id THEN RETURN i END END;
		RETURN -1
	END Find;

	PROCEDURE (b: Bridge) Post (IN m: ActorV.Msg), NEW;
	BEGIN
		IF ~ActorV.Tell(b.to, m) THEN INC(b.lost) END
	END Post;

	PROCEDURE (b: Bridge) PostChunks (id: INTEGER; IN data: ARRAY OF BYTE; beg, len: INTEGER; binary: BOOLEAN), NEW;
		(* кусок не принят — сообщение в lost один раз, остальное не шлём *)
		VAR c: Chunk; pos, n, i: INTEGER;
	BEGIN
		c.id := id; c.binary := binary; c.pad[0] := 0; c.pad[1] := 0; c.seq := 0; pos := 0;
		REPEAT
			n := len - pos; IF n > chunkData THEN n := chunkData END;
			c.len := n; c.last := pos + n >= len;
			FOR i := 0 TO n - 1 DO c.data[i] := data[beg + pos + i] END;
			IF ~ActorV.Tell(b.to, c) THEN INC(b.lost); RETURN END;
			INC(pos, n); INC(c.seq)
		UNTIL pos >= len
	END PostChunks;

	PROCEDURE (b: Bridge) Send* (id: INTEGER; IN x: ARRAY OF BYTE; beg, len: INTEGER; binary: BOOLEAN), NEW;
		(** Ответ клиенту; нет такого соединения — ничего. *)
		VAR i: INTEGER;
	BEGIN
		i := b.Find(id);
		IF i >= 0 THEN b.slots[i].ws.SendBytes(x, beg, len, binary) END
	END Send;

	PROCEDURE (b: Bridge) Kick* (id: INTEGER; code: INTEGER), NEW;
		VAR i: INTEGER;
	BEGIN
		i := b.Find(id);
		IF i >= 0 THEN b.slots[i].ws.Close(code) END
	END Kick;

	PROCEDURE (b: Bridge) Open* (ws: WebWsServer.Ws);
		VAR ns: Slots; i: INTEGER; o: Opened;
	BEGIN
		IF b.n = LEN(b.slots^) THEN
			NEW(ns, 2 * b.n);
			FOR i := 0 TO b.n - 1 DO ns[i] := b.slots[i] END;
			b.slots := ns
		END;
		b.slots[b.n].id := b.nextId; b.slots[b.n].ws := ws; ws.user := b.nextId;
		INC(b.n); INC(b.nextId);
		o.id := ws.user; b.Post(o)
	END Open;

	PROCEDURE (b: Bridge) Message* (ws: WebWsServer.Ws; IN data: ARRAY OF BYTE; beg, len: INTEGER; binary: BOOLEAN);
		VAR l: Letter; i: INTEGER;
	BEGIN
		IF len > b.limit THEN ws.Close(1009); RETURN END;
		IF (b.chunked = 1) & (len > chunkData) THEN b.PostChunks(ws.user, data, beg, len, binary); RETURN END;
		l.id := ws.user; l.binary := binary; l.len := len; l.pad[0] := 0; l.pad[1] := 0; l.pad[2] := 0;
		FOR i := 0 TO len - 1 DO l.data[i] := data[beg + i] END;
		b.Post(l)
	END Message;

	PROCEDURE (b: Bridge) Closed* (ws: WebWsServer.Ws);
		VAR i: INTEGER; c: Closed;
	BEGIN
		i := b.Find(ws.user);
		IF i >= 0 THEN b.slots[i] := b.slots[b.n - 1]; b.slots[b.n - 1].ws := NIL; DEC(b.n) END;
		c.id := ws.user; c.code := ws.closeCode; b.Post(c)
	END Closed;

END WebWsActor.

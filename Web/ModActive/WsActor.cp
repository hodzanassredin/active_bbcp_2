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
	Таблица номеров — массив, номер даётся по возрастанию и не повторяется. *)

	IMPORT ActorV, WebWsServer;

	CONST
		maxData* = ActorV.maxMsg - 16;	(** наибольшее сообщение: Letter ровно в наибольший блок ActorV *)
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

		Slot = RECORD id: INTEGER; ws: WebWsServer.Ws END;
		Slots = POINTER TO ARRAY OF Slot;

		Bridge* = POINTER TO RECORD (WebWsServer.Listener)
			to: ActorV.Ref;
			slots: Slots; n: INTEGER;
			nextId: INTEGER;
			lost-: INTEGER	(** писем, которые адресат не принял *)
		END;

	PROCEDURE (IN m: Letter) Used* (): INTEGER;
	BEGIN
		RETURN head + m.len
	END Used;

	PROCEDURE New* (IN to: ActorV.Ref): Bridge;
		VAR b: Bridge;
	BEGIN
		NEW(b); b.to := to; NEW(b.slots, 16); b.nextId := 1;
		RETURN b
	END New;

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
		IF len > maxData THEN ws.Close(1009); RETURN END;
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

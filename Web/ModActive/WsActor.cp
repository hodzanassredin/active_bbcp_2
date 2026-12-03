MODULE WebWsActor;
(** Мост WebSocket → актор: сообщение клиента становится письмом актору, ответ актор шлёт
	по номеру соединения.

	Письма — записи без указателей: номер соединения, признак двоичного, длина и копия
	данных (до maxData байт; длиннее — соединение закрывается с 1009). Актор получает
	Opened, Letter и Closed и отвечает WebWsActor.Send(id, ...) — тем же потоком, в котором
	крутится сервер (главный цикл, исполнитель акторов на задачах кооперативного ядра:
	исполнитель в других нитях сюда звать нельзя).

	Таблица номеров — массив, номер даётся по возрастанию и не повторяется. *)

	IMPORT ActorCore, WebWsServer;

	CONST
		maxData* = 4096;

	TYPE
		Opened* = POINTER TO RECORD (ActorCore.Msg) id*: INTEGER END;
		Closed* = POINTER TO RECORD (ActorCore.Msg) id*, code*: INTEGER END;
		Letter* = POINTER TO RECORD (ActorCore.Msg)
			id*: INTEGER;
			binary*: BOOLEAN;
			len*: INTEGER;
			data*: ARRAY maxData OF BYTE
		END;

		Slot = RECORD id: INTEGER; ws: WebWsServer.Ws END;
		Slots = POINTER TO ARRAY OF Slot;

		Bridge* = POINTER TO RECORD (WebWsServer.Listener)
			to: ActorCore.Ref;
			slots: Slots; n: INTEGER;
			nextId: INTEGER
		END;

	PROCEDURE New* (to: ActorCore.Ref): Bridge;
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
		NEW(o); o.id := ws.user;
		ActorCore.Tell(b.to, o)
	END Open;

	PROCEDURE (b: Bridge) Message* (ws: WebWsServer.Ws; IN data: ARRAY OF BYTE; beg, len: INTEGER; binary: BOOLEAN);
		VAR l: Letter; i: INTEGER;
	BEGIN
		IF len > maxData THEN ws.Close(1009); RETURN END;
		NEW(l); l.id := ws.user; l.binary := binary; l.len := len;
		FOR i := 0 TO len - 1 DO l.data[i] := data[beg + i] END;
		ActorCore.Tell(b.to, l)
	END Message;

	PROCEDURE (b: Bridge) Closed* (ws: WebWsServer.Ws);
		VAR i: INTEGER; c: Closed;
	BEGIN
		i := b.Find(ws.user);
		IF i >= 0 THEN b.slots[i] := b.slots[b.n - 1]; b.slots[b.n - 1].ws := NIL; DEC(b.n) END;
		NEW(c); c.id := ws.user; c.code := ws.closeCode;
		ActorCore.Tell(b.to, c)
	END Closed;

END WebWsActor.

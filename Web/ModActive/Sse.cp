MODULE WebSse;
(** Server-Sent Events поверх WebServer: поток text/event-stream без Content-Length
	(chunked), рассылка подписчикам (Hub), «сердцебиение» строкой-комментарием,
	догон по Last-Event-ID из кольца последних событий.

	Подписчик — соединение WebServer.Conn в состоянии потока; своих задач нет.
	Hub.Publish формирует событие один раз и пишет его каждому подписчику (StreamWrite
	копирует в буфер соединения; медленный подписчик копит вывод до предела
	WebServer и отключается). Поле Conn.user хранит номер подписчика в таблице:
	снятие — O(1) перестановкой с последним. *)

	IMPORT S := SYSTEM, WebServer, WebHttp, Services;

	CONST
		ringSize = 64;

	TYPE
		Bytes = POINTER TO ARRAY OF BYTE;

		Event = RECORD
			id: LONGINT;
			data: Bytes;		(* готовые байты события, с завершающей пустой строкой *)
			len: INTEGER
		END;

		Subs = POINTER TO ARRAY OF WebServer.Conn;

		Hub* = POINTER TO RECORD
			subs: Subs;
			n-: INTEGER;
			nextId: LONGINT;
			ring: ARRAY ringSize OF Event;
			retryMs*: INTEGER;
			tick: Beat;
			beatMs: LONGINT
		END;

		Beat = POINTER TO RECORD (Services.Action)
			hub: Hub
		END;

		Session = POINTER TO RECORD (WebServer.Session)
			hub: Hub
		END;

		Handler* = POINTER TO RECORD (WebServer.Handler)
			hub: Hub
		END;

	PROCEDURE NewHub* (): Hub;
		VAR h: Hub;
	BEGIN
		NEW(h); NEW(h.subs, 16); h.nextId := 1; h.retryMs := 3000;
		RETURN h
	END NewHub;

	PROCEDURE (h: Hub) Remove (c: WebServer.Conn), NEW;
		VAR i: INTEGER; last: WebServer.Conn;
	BEGIN
		i := c.user;
		IF (i >= 0) & (i < h.n) & (h.subs[i] = c) THEN
			last := h.subs[h.n - 1];
			h.subs[i] := last; last.user := i;
			h.subs[h.n - 1] := NIL; DEC(h.n)
		END
	END Remove;

	PROCEDURE (s: Session) Closed* (c: WebServer.Conn);
	BEGIN
		s.hub.Remove(c)
	END Closed;

	PROCEDURE (h: Hub) Add (c: WebServer.Conn), NEW;
		VAR ns: Subs; i: INTEGER;
	BEGIN
		IF h.n = LEN(h.subs^) THEN
			NEW(ns, 2 * h.n);
			FOR i := 0 TO h.n - 1 DO ns[i] := h.subs[i] END;
			h.subs := ns
		END;
		h.subs[h.n] := c; c.user := h.n; INC(h.n)
	END Add;

	(* Формирование события: [id: N] [event: name] data: строка (по строке на «\n») пустая строка. *)
	PROCEDURE Format (id: LONGINT; IN event: ARRAY OF SHORTCHAR; IN data: ARRAY OF SHORTCHAR;
			OUT b: Bytes; OUT len: INTEGER);
		VAR n, i, lines: INTEGER; pos: INTEGER; t: ARRAY 24 OF BYTE; k: INTEGER; v: LONGINT; ok: BOOLEAN;
	BEGIN
		n := 0; lines := 1;
		WHILE data[n] # 0X DO IF data[n] = 0AX THEN INC(lines) END; INC(n) END;
		NEW(b, n + lines * 7 + LEN(event$) + 64);
		pos := 0;
		ok := WebHttp.Put(b^, pos, "id: "); k := 0; v := id;
		REPEAT t[k] := S.VAL(BYTE, 48 + SHORT(v MOD 10)); v := v DIV 10; INC(k) UNTIL v = 0;
		WHILE k > 0 DO DEC(k); b[pos] := t[k]; INC(pos) END;
		b[pos] := 10; INC(pos);
		IF event # "" THEN
			ok := WebHttp.Put(b^, pos, "event: ") & WebHttp.Put(b^, pos, event); b[pos] := 10; INC(pos)
		END;
		ok := WebHttp.Put(b^, pos, "data: ");
		FOR i := 0 TO n - 1 DO
			IF data[i] = 0AX THEN b[pos] := 10; INC(pos); ok := WebHttp.Put(b^, pos, "data: ")
			ELSE b[pos] := S.VAL(BYTE, ORD(data[i])); INC(pos) END
		END;
		b[pos] := 10; b[pos + 1] := 10; INC(pos, 2);
		len := pos
	END Format;

	PROCEDURE (h: Hub) Publish* (IN event: ARRAY OF SHORTCHAR; IN data: ARRAY OF SHORTCHAR), NEW;
		(** Событие всем подписчикам. event может быть пустым. Многострочные данные
			превращаются в несколько строк data:. *)
		VAR e: Event; i: INTEGER; slot: INTEGER;
	BEGIN
		e.id := h.nextId; INC(h.nextId);
		Format(e.id, event, data, e.data, e.len);
		slot := SHORT((e.id - 1) MOD ringSize);
		h.ring[slot] := e;
		FOR i := h.n - 1 TO 0 BY -1 DO
			IF i < h.n THEN h.subs[i].StreamWrite(e.data^, 0, e.len) END
		END
	END Publish;

	PROCEDURE (h: Hub) Comment* (IN text: ARRAY OF SHORTCHAR), NEW;
		(** Строка-комментарий («: текст»): сердцебиение; клиент её не видит. *)
		VAR b: Bytes; pos, i: INTEGER; ok: BOOLEAN;
	BEGIN
		NEW(b, LEN(text$) + 8); pos := 0;
		ok := WebHttp.Put(b^, pos, ": ") & WebHttp.Put(b^, pos, text);
		b[pos] := 10; b[pos + 1] := 10; INC(pos, 2);
		FOR i := h.n - 1 TO 0 BY -1 DO
			IF i < h.n THEN h.subs[i].StreamWrite(b^, 0, pos) END
		END
	END Comment;

	PROCEDURE (a: Beat) Do;
	BEGIN
		a.hub.Comment("hb");
		IF a.hub.beatMs > 0 THEN Services.DoLater(a, Services.Ticks() + SHORT(a.hub.beatMs * Services.resolution DIV 1000)) END
	END Do;

	PROCEDURE (h: Hub) Heartbeat* (ms: INTEGER), NEW;
		(** Слать комментарий-сердцебиение каждые ms миллисекунд (0 — остановить). *)
	BEGIN
		h.beatMs := ms;
		IF (ms > 0) & (h.tick = NIL) THEN
			NEW(h.tick); h.tick.hub := h;
			Services.DoLater(h.tick, Services.Ticks() + SHORT(LONG(ms) * Services.resolution DIV 1000))
		END;
		IF ms = 0 THEN h.tick := NIL END
	END Heartbeat;

	PROCEDURE (h: Handler) Serve* (c: WebServer.Conn);
		VAR ses: Session; b, l, i: INTEGER; last: LONGINT; w: WebServer.Work; hasLast: BOOLEAN; hh: Hub;
			head: Bytes; pos: INTEGER; ok: BOOLEAN; id: LONGINT; slot: INTEGER;
	BEGIN
		hh := h.hub; w := c.w;
		c.AddHeader("Cache-Control", "no-cache");
		NEW(ses); ses.hub := hh;
		c.BeginStream(200, "text/event-stream", ses);
		(* retry: интервал переподключения для клиента *)
		NEW(head, 32); pos := 0;
		ok := WebHttp.Put(head^, pos, "retry: ") & WebHttp.PutInt(head^, pos, hh.retryMs);
		head[pos] := 10; head[pos + 1] := 10; INC(pos, 2);
		c.StreamWrite(head^, 0, pos);
		(* догон: Last-Event-ID *)
		hasLast := FALSE; last := 0;
		IF c.HeaderValue("last-event-id", b, l) & (l > 0) THEN
			hasLast := TRUE;
			FOR i := b TO b + l - 1 DO
				IF (w.in[i] >= 48) & (w.in[i] <= 57) THEN last := last * 10 + (w.in[i] - 48) ELSE hasLast := FALSE END
			END
		END;
		IF hasLast THEN
			id := hh.nextId - ringSize; IF id <= last THEN id := last + 1 END;
			IF id < 1 THEN id := 1 END;
			WHILE id < hh.nextId DO
				slot := SHORT((id - 1) MOD ringSize);
				IF hh.ring[slot].id = id THEN c.StreamWrite(hh.ring[slot].data^, 0, hh.ring[slot].len) END;
				INC(id)
			END
		END;
		hh.Add(c)
	END Serve;

	PROCEDURE NewHandler* (hub: Hub): Handler;
		VAR h: Handler;
	BEGIN
		NEW(h); h.hub := hub;
		RETURN h
	END NewHandler;

END WebSse.

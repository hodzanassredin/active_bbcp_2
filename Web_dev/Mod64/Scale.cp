MODULE Web_devScale;
(** Замер: сколько стоит простаивающее HTTP-соединение в трёх формах.

	Сервер отвечает на любой запрос 40 байтами ("200 OK", Content-Length: 2, "ok")
	и держит соединение (keep-alive). Форма выбирается переменными окружения:

	  WEB_MODE=task   — задача на соединение (AsyncIO); WEB_STACK — размер стека в
	                    байтах (0 — по умолчанию), WEB_SLAB=1 — плотные стеки без сторожей;
	  WEB_MODE=codec  — без стека: запись состояния (дескриптор и автомат поиска
	                    пустой строки), будится Poller'ом; буфера на соединение нет —
	                    чтение идёт в общий рабочий буфер;
	  WEB_PORT        — порт (по умолчанию 18080).

	Запуск: tools/web-bench/scale.sh. Клиент — tools/web-bench/scale/main.go. *)

	IMPORT S := SYSTEM, Kernel, Tasks, CommStreams, CommTCP, AsyncIO, Poller,
		Libc := LinLibc, Console, Strings;

	CONST
		respLen = 40;
		batch = 256;	(* принятий за один вызов Ready *)

	TYPE
		(* --- форма «задача» --- *)
		Handler = POINTER TO RECORD (Tasks.Task)
			s: CommStreams.Stream
		END;
		Acceptor = POINTER TO RECORD (Tasks.Task)
			l: CommStreams.Listener
		END;

		(* --- форма «автомат» --- *)
		Conn = POINTER TO RECORD (Poller.Waiter)
			s: CommStreams.Stream;
			fd: INTEGER;
			state: INTEGER	(* сколько байт CRLFCRLF уже сошлось *)
		END;
		LWaiter = POINTER TO RECORD (Poller.Waiter)
			l: CommStreams.Listener;
			fd: INTEGER
		END;

	VAR
		resp: ARRAY respLen OF BYTE;
		scratch: ARRAY 4096 OF BYTE;	(* общий рабочий буфер автомата; главная нить *)
		stackSize: INTEGER;
		accepted, closed, requests: INTEGER;

	PROCEDURE EnvStr (IN name: ARRAY OF SHORTCHAR; OUT v: ARRAY OF CHAR);
		VAR p: Libc.PtrSTR; i: INTEGER; n: ARRAY 32 OF SHORTCHAR;
	BEGIN
		n := name$;
		p := Libc.getenv(S.VAL(Libc.PtrSTR, S.ADR(n)));
		v := "";
		IF p # NIL THEN
			i := 0;
			WHILE (i < LEN(v) - 1) & (p[i] # 0X) DO v[i] := p[i]; INC(i) END;
			v[i] := 0X
		END
	END EnvStr;

	PROCEDURE EnvInt (IN name: ARRAY OF SHORTCHAR; def: INTEGER): INTEGER;
		VAR v: ARRAY 32 OF CHAR; r, res: INTEGER;
	BEGIN
		EnvStr(name, v);
		IF v = "" THEN RETURN def END;
		Strings.StringToInt(v, r, res);
		IF res # 0 THEN RETURN def END;
		RETURN r
	END EnvInt;

	PROCEDURE InitResp;
		VAR t: ARRAY 64 OF SHORTCHAR; i: INTEGER;
	BEGIN
		t := "HTTP/1.1 200 OK" + 0DX + 0AX + "Content-Length: 2" + 0DX + 0AX + 0DX + 0AX + "ok";
		FOR i := 0 TO respLen - 1 DO resp[i] := S.VAL(BYTE, ORD(t[i])) END
	END InitResp;

	(* Сколько запросов закончилось в x[0..n); state — автомат CRLFCRLF между чтениями. *)
	PROCEDURE Scan (VAR state: INTEGER; IN x: ARRAY OF BYTE; n: INTEGER): INTEGER;
		VAR i, c, b: INTEGER;
	BEGIN
		c := 0;
		FOR i := 0 TO n - 1 DO
			b := x[i] MOD 256;
			CASE state OF
				0: IF b = 13 THEN state := 1 END
			| 1: IF b = 10 THEN state := 2 ELSIF b # 13 THEN state := 0 END
			| 2: IF b = 13 THEN state := 3 ELSE state := 0 END
			| 3: IF b = 10 THEN INC(c); state := 0 ELSIF b = 13 THEN state := 1 ELSE state := 0 END
			END
		END;
		RETURN c
	END Scan;

	(* ---------- задачи ---------- *)

	PROCEDURE (t: Handler) Run;
		VAR x: ARRAY 512 OF BYTE; n, k, i, w, state: INTEGER;
	BEGIN
		state := 0;
		LOOP
			AsyncIO.Read(t.s, x, 0, LEN(x), n);
			IF n <= 0 THEN EXIT END;
			k := Scan(state, x, n);
			FOR i := 1 TO k DO
				AsyncIO.Write(t.s, resp, 0, respLen, w);
				INC(requests)
			END
		END;
		t.s.Close; INC(closed)
	END Run;

	PROCEDURE (t: Acceptor) Run;
		VAR s: CommStreams.Stream; h: Handler;
	BEGIN
		LOOP
			IF AsyncIO.Accept(t.l, s, -1) THEN
				INC(accepted);
				NEW(h); h.s := s;
				IF stackSize > 0 THEN Tasks.SetStackSize(h, stackSize) END;
				Tasks.Start(h)
			END
		END
	END Run;

	(* ---------- автомат без стека ---------- *)

	PROCEDURE (c: Conn) Ready (events: SET);
		VAR n, k, i, w: INTEGER;
	BEGIN
		c.s.ReadBytes(scratch, 0, LEN(scratch), n);
		IF n > 0 THEN
			k := Scan(c.state, scratch, n);
			FOR i := 1 TO k DO
				c.s.WriteBytes(resp, 0, respLen, w); INC(requests)
			END
		END;
		IF (n = 0) & ~c.s.IsConnected() THEN
			c.s.Close; INC(closed); c.s := NIL
		ELSE
			Poller.Add(c.fd, Poller.In, c)
		END
	END Ready;

	PROCEDURE (w: LWaiter) Ready (events: SET);
		VAR s: CommStreams.Stream; c: Conn; i: INTEGER;
	BEGIN
		i := 0;
		LOOP
			s := NIL;
			w.l.Accept(s);
			IF s = NIL THEN EXIT END;
			INC(accepted);
			NEW(c); c.s := s; c.fd := s.Handle(); c.state := 0;
			Poller.Add(c.fd, Poller.In, c);
			INC(i);
			IF i >= batch THEN EXIT END
		END;
		Poller.Add(w.fd, Poller.In, w)
	END Ready;

	PROCEDURE Serve*;
		VAR l: CommStreams.Listener; res, port: INTEGER; mode: ARRAY 16 OF CHAR;
			a: Acceptor; w: LWaiter; adr: ARRAY 16 OF CHAR; ps: ARRAY 12 OF CHAR;
	BEGIN
		InitResp;
		port := EnvInt("WEB_PORT", 18080);
		stackSize := EnvInt("WEB_STACK", 0);
		IF EnvInt("WEB_SLAB", 0) = 1 THEN Tasks.UseSlabStacks END;
		EnvStr("WEB_MODE", mode);
		Strings.IntToString(port, ps); adr := ps$;
		CommTCP.NewListener(adr, l, res);
		IF (res # CommStreams.done) OR (l = NIL) THEN
			Console.WriteStr("Web_devScale: нет listener"); Console.WriteLn; RETURN
		END;
		IF mode = "codec" THEN
			NEW(w); w.l := l; w.fd := l.Handle();
			Poller.Add(w.fd, Poller.In, w)
		ELSE
			NEW(a); a.l := l; Tasks.Start(a)
		END;
		Console.WriteStr("Web_devScale: ready mode="); Console.WriteStr(mode);
		Console.WriteLn
	END Serve;

	PROCEDURE Stats*;
		VAR s: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(accepted, s); Console.WriteStr("accepted="); Console.WriteStr(s);
		Strings.IntToString(closed, s); Console.WriteStr(" closed="); Console.WriteStr(s);
		Strings.IntToString(requests, s); Console.WriteStr(" requests="); Console.WriteStr(s);
		Console.WriteLn
	END Stats;

END Web_devScale.

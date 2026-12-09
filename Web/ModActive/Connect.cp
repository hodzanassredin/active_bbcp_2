MODULE WebConnect;
(** Прокси по обычному CONNECT (RFC 9110, 9.3.6; RFC 9113, 8.5) для WebServer: обработчик SetConnect, который по решению
	приложения соединяется с целью «хост:порт» и гонит байты в обе стороны (ADR 0184).

	Открытого прокси нет: какие цели разрешены, решает только Policy приложения (Allow); без неё обработчик не создаётся.
	Отказ политики — 403, цель не «хост:порт» — 400, соединение с целью не вышло — 502, не успело за connectMs — 504.
	Принятый CONNECT — Conn.Tunnel: по HTTP/1.1 соединение становится туннелем, по HTTP/2 — поток DATA с окнами WebH2.

	Передача без выделений: у реле два буфера в своей записи (вход клиента, который цель ещё не приняла, и кусок цели),
	вывод клиенту — буфер соединения. Обратное давление в обе стороны: цель не принимает — вход клиента придержан
	(Conn.HoldInput; у h2 окно потока не возвращается); клиент не принимает — цель не читается, пока прежний кусок не
	ушёл из буфера соединения (Session.Flushed): кусок цели (16 КБ) помещается в буфер вывода из пула, и тот не растёт. Полузакрытие: конец входа клиента (FIN, END_STREAM) — FIN цели,
	когда принятое ушло; конец цели — CloseWrite (FIN, END_STREAM клиенту); обе стороны кончились — соединение
	закрывается, сокет цели тоже. Имя цели разрешает CommTCP (getaddrinfo — синхронно, на главной нити), только IPv4.

	Одна нить: всё на главной. *)

	IMPORT S := SYSTEM, Kernel, Services, CommStreams, CommTCP, Poller, Os, WebServer;

	CONST
		upCap = 65536;		(* вход клиента, не принятый целью: больше, чем отдаёт один вызов Data *)
		downCap = 16384;		(* кусок цели за чтение *)

		(* состояние реле *)
		rConnecting = 0; rOpen = 1; rClosed = 2;

		(** порчи — только для тестов (mutations) *)
		mutNoPolicy* = 0;	(** Allow не спрашивается: любая цель *)
		mutNoHold* = 1;	(** вход клиента не придерживается, когда цель не принимает: лишнее теряется *)

	TYPE
		Policy* = POINTER TO ABSTRACT RECORD END;

		Handler* = POINTER TO RECORD (WebServer.Handler)
			policy: Policy;
			connectMs*: INTEGER	(** срок соединения с целью, мс (по умолчанию 10000) *)
		END;

		Relay = POINTER TO RECORD (WebServer.Session)
			c: WebServer.Conn;
			t: CommStreams.Stream;
			fd: INTEGER;
			state: INTEGER;
			tw: TWait;
			timer: Timer;
			busy: BOOLEAN;			(* идёт PumpT: вложенный вызов (через вывод соединения) пропускается *)
			held: BOOLEAN;			(* вход клиента придержан *)
			upEof, upShut: BOOLEAN;	(* клиент кончил; FIN цели послан *)
			tEof: BOOLEAN;			(* цель кончила *)
			upBeg, upEnd: INTEGER;
			up: ARRAY upCap OF BYTE;
			down: ARRAY downCap OF BYTE
		END;

		TWait = POINTER TO RECORD (Poller.Waiter) r: Relay END;
		Timer = POINTER TO RECORD (Services.Action) r: Relay END;

	VAR
		mutations*: SET;	(** порчи для тестов *)
		relays-: INTEGER;	(** живых реле (с сокетом цели) *)

	PROCEDURE (p: Policy) Allow* (c: WebServer.Conn; IN host: ARRAY OF SHORTCHAR; port: INTEGER): BOOLEAN, NEW, ABSTRACT;
	(** Разрешить туннель к host:port для запроса c (адрес клиента — c.Adr(), заголовки — c.HeaderValue). *)

	(* --- сокет цели ------------------------------------------------------------------------------- *)

	PROCEDURE (r: Relay) Arm, NEW;
		(* ждать цель: запись, пока есть непринятый вход клиента; чтение, пока цель не кончила и клиенту есть куда *)
		VAR ev: SET;
	BEGIN
		IF (r.state = rClosed) OR (r.fd < 0) THEN RETURN END;
		ev := {};
		IF (r.state = rConnecting) OR (r.upEnd > r.upBeg) THEN ev := ev + Poller.Out END;
		IF (r.state = rOpen) & ~r.tEof & (r.c.Pending() = 0) THEN ev := ev + Poller.In END;
		IF ev # {} THEN Poller.Add(r.fd, ev, r.tw) ELSE Poller.Remove(r.tw) END
	END Arm;

	PROCEDURE (r: Relay) Drop, NEW;
		(* реле кончилось: сокет цели закрыть *)
	BEGIN
		IF r.state = rClosed THEN RETURN END;
		r.state := rClosed;
		Poller.Remove(r.tw);
		Services.RemoveAction(r.timer);
		IF r.t # NIL THEN r.t.Close; r.t := NIL; DEC(relays) END;
		r.fd := -1
	END Drop;

	PROCEDURE (r: Relay) Abort, NEW;
		(* ошибка цели: туннель оборвать *)
		VAR c: WebServer.Conn;
	BEGIN
		c := r.c; r.Drop;
		c.Close
	END Abort;

	PROCEDURE (r: Relay) Push (): BOOLEAN, NEW;
		(* непринятый вход клиента — цели; TRUE — всё ушло. Ушло всё и клиент кончил — FIN цели *)
		VAR n: INTEGER;
	BEGIN
		WHILE r.upEnd > r.upBeg DO
			r.t.WriteBytes(r.up, r.upBeg, r.upEnd - r.upBeg, n);
			IF n <= 0 THEN
				IF r.t.Handle() < 0 THEN r.Abort END;	(* сокет закрыт ошибкой записи *)
				RETURN FALSE
			END;
			INC(r.upBeg, n)
		END;
		r.upBeg := 0; r.upEnd := 0;
		IF r.upEof & ~r.upShut THEN Os.hook.ShutdownWr(r.fd); r.upShut := TRUE END;
		RETURN TRUE
	END Push;

	PROCEDURE (r: Relay) PumpT, NEW;
		(* продвинуть цель: дописать ей вход клиента, прочитать её в вывод соединения *)
		VAR n: INTEGER; c: WebServer.Conn;
	BEGIN
		IF r.busy OR (r.state # rOpen) THEN RETURN END;
		r.busy := TRUE; c := r.c;
		IF r.Push() & r.held THEN r.held := FALSE; c.HoldInput(FALSE) END;	(* вход снова читается: Data может прийти отсюда *)
		WHILE (r.state = rOpen) & ~r.tEof & (c.Pending() = 0) DO
			r.t.ReadBytes(r.down, 0, downCap, n);
			IF n > 0 THEN c.PutRaw(r.down, 0, n)
			ELSIF r.t.Handle() < 0 THEN r.busy := FALSE; r.Abort; RETURN	(* сброс цели *)
			ELSE
				IF ~r.t.IsConnected() THEN
					r.tEof := TRUE; c.CloseWrite	(* цель кончила: конец своей стороны клиенту *)
				END;
				n := -1
			END;
			IF n < 0 THEN r.Arm; r.busy := FALSE; RETURN END
		END;
		r.Arm;
		r.busy := FALSE
	END PumpT;

	PROCEDURE (w: TWait) Ready* (events: SET);
		VAR r: Relay; c: WebServer.Conn;
	BEGIN
		r := w.r; c := r.c;
		IF r.state = rConnecting THEN
			Services.RemoveAction(r.timer);
			IF c.Adr() = NIL THEN r.Drop	(* соединение клиента уже закрыто *)
			ELSIF r.t.IsConnected() THEN
				r.state := rOpen;
				c.Tunnel(r);
				r.PumpT
			ELSE
				r.Drop; c.ReplyStr(502, "text/plain", "Bad Gateway")
			END
		ELSE r.PumpT
		END
	END Ready;

	PROCEDURE (t: Timer) Do;
		VAR r: Relay;
	BEGIN
		r := t.r;
		IF r.state = rConnecting THEN
			r.Drop;
			IF r.c.Adr() # NIL THEN r.c.ReplyStr(504, "text/plain", "Gateway Timeout") END
		END
	END Do;

	(* --- сторона клиента ------------------------------------------------------------------------- *)

	PROCEDURE (r: Relay) Data* (c: WebServer.Conn; IN x: ARRAY OF BYTE; beg, len: INTEGER);
		VAR n: INTEGER;
	BEGIN
		IF (r.state # rOpen) OR (len <= 0) OR r.upShut THEN RETURN END;
		n := 0;
		IF r.upEnd = r.upBeg THEN
			r.t.WriteBytes(x, beg, len, n);
			IF (n <= 0) & (r.t.Handle() < 0) THEN r.Abort; RETURN END;
			IF n < 0 THEN n := 0 END
		END;
		IF n < len THEN
			(* цель не приняла всё: остаток — в свой буфер, вход придержать до Push *)
			IF r.upEnd + len - n > upCap THEN
				IF r.upBeg > 0 THEN
					S.MOVE(S.ADR(r.up[r.upBeg]), S.ADR(r.up[0]), r.upEnd - r.upBeg);
					DEC(r.upEnd, r.upBeg); r.upBeg := 0
				END;
				IF r.upEnd + len - n > upCap THEN r.Abort; RETURN END
			END;
			S.MOVE(S.ADR(x[beg + n]), S.ADR(r.up[r.upEnd]), len - n); INC(r.upEnd, len - n);
			IF ~(mutNoHold IN mutations) THEN
				IF ~r.held THEN r.held := TRUE; c.HoldInput(TRUE) END
			ELSE r.upBeg := 0; r.upEnd := 0 END;
			r.Arm
		END
	END Data;

	PROCEDURE (r: Relay) Eof* (c: WebServer.Conn);
		(* клиент кончил: FIN цели, когда весь его вход ей ушёл; своя сторона идёт дальше *)
	BEGIN
		IF r.state # rOpen THEN c.CloseWrite; RETURN END;
		r.upEof := TRUE;
		IF r.upEnd = r.upBeg THEN Os.hook.ShutdownWr(r.fd); r.upShut := TRUE END
	END Eof;

	PROCEDURE (r: Relay) Flushed* (c: WebServer.Conn);
		(* вывод клиенту ушёл: читать цель дальше *)
	BEGIN
		IF (r.state = rOpen) & ~r.tEof THEN r.PumpT END
	END Flushed;

	PROCEDURE (r: Relay) Closed* (c: WebServer.Conn);
	BEGIN
		r.Drop
	END Closed;

	(* --- обработчик ------------------------------------------------------------------------------- *)

	PROCEDURE Port (VAR a: ARRAY OF CHAR; port: INTEGER);
		VAR t: ARRAY 8 OF CHAR; i, n: INTEGER;
	BEGIN
		n := 0;
		REPEAT t[n] := CHR(48 + port MOD 10); port := port DIV 10; INC(n) UNTIL port = 0;
		i := 0; WHILE a[i] # 0X DO INC(i) END;
		a[i] := ":"; INC(i);
		WHILE n > 0 DO DEC(n); a[i] := t[n]; INC(i) END;
		a[i] := 0X
	END Port;

	PROCEDURE (h: Handler) Serve* (c: WebServer.Conn);
		VAR host: ARRAY 256 OF SHORTCHAR; port, res: INTEGER; adr: ARRAY 300 OF CHAR; t: CommStreams.Stream; r: Relay;
	BEGIN
		IF ~c.Target(host, port) THEN c.ReplyStr(400, "text/plain", "Bad Request"); RETURN END;
		IF ~(mutNoPolicy IN mutations) & ~h.policy.Allow(c, host, port) THEN
			c.ReplyStr(403, "text/plain", "Forbidden"); RETURN
		END;
		adr := LONG(host$); Port(adr, port);
		CommTCP.NewStream("", adr, t, res);
		IF (res # CommStreams.done) OR (t = NIL) THEN c.ReplyStr(502, "text/plain", "Bad Gateway"); RETURN END;
		NEW(r); r.c := c; r.t := t; r.fd := t.Handle(); r.state := rConnecting; INC(relays);
		NEW(r.tw); r.tw.r := r; NEW(r.timer); r.timer.r := r;
		c.Defer;
		Services.DoLater(r.timer, Services.Ticks() + h.connectMs);
		r.Arm
	END Serve;

	PROCEDURE (h: Handler) Delegates* (mod: Kernel.Module): BOOLEAN;
		(* политика — код приложения: сторож выгрузки держит её модуль, пока обработчик стоит (ADR 0117) *)
	BEGIN
		RETURN Kernel.TypeOf(h.policy^).mod = mod
	END Delegates;

	PROCEDURE New* (p: Policy): Handler;
		(** Обработчик для WebServer.Server.SetConnect с политикой p. Пред: p # NIL — 20. *)
		VAR h: Handler;
	BEGIN
		ASSERT(p # NIL, 20);
		NEW(h); h.policy := p; h.connectMs := 10000;
		RETURN h
	END New;

END WebConnect.

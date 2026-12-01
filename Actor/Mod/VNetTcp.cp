MODULE ActorVNetTcp;
(** ОПЫТНЫЙ МОДУЛЬ: ИНТЕРФЕЙС НЕ СОГЛАСОВАН С ВЛАДЕЛЬЦЕМ.

	Провод ActorVNet на TCP без задач и без выделений на кадр (ADR 0049).
	К каждому узлу — одно исходящее соединение (открывается при первом
	кадре; первое сообщение — ActorVNet.HelloFrame); входящие соединения
	принимает Poll, первое сообщение сверяет ActorVNet.Accept (другой
	отпечаток — соединение закрывается), дальше кадры идут в
	ActorVNet.Deliver. На проводе — длина (4 байта) и кадр.

	Буферы соединений — массивы, взятые при открытии соединения. Send
	кладёт кадр в буфер и пробует отдать сокету без ожидания (MSG_DONTWAIT);
	остаток уходит в Poll. Буфер полон — кадр теряется (сколько — dropped).
	Обрыв — соединение закрывается, следующий кадр откроет новое; доставка
	«не более одного раза». Poll зовёт главный цикл узла. Только Linux. *)

	IMPORT S := SYSTEM, Libc := LinLibc, Net := LinNet, ActorVNet;

	CONST
		maxConns = 64;
		outCap = 8 * ActorVNet.frameCap;
		inCap = ActorVNet.frameCap + 8;
		POLLIN = 1; POLLOUT = 4;
		dontWait = {6}; noSignal = {14};

	TYPE
		Bytes = POINTER TO ARRAY OF BYTE;

		PeerRec = RECORD
			name: ActorVNet.Name;
			adr: Net.sockaddr_in;
			fd: INTEGER;
			out: Bytes; beg, end: INTEGER
		END;

		Conn = RECORD
			fd: INTEGER;
			in: Bytes; n: INTEGER;
			hello: BOOLEAN;
			peer: ActorVNet.Name;
			width: INTEGER
		END;

		Wire* = POINTER TO LIMITED RECORD (ActorVNet.Wire)
			dropped-, lost-, accepted-, refused-: LONGINT;	(** кадров потеряно (буфер полон, нет связи); обрывов; соединений принято; отвергнуто *)
			widths-: SET;	(** ширины адреса принятых узлов: 4 — i386, 8 — amd64 *)
			ls: INTEGER;
			p: ARRAY ActorVNet.maxNodes OF PeerRec; np: INTEGER;
			c: ARRAY maxConns OF Conn; nc: INTEGER;
			fds: ARRAY maxConns + ActorVNet.maxNodes + 1 OF Net.pollfd;
			hello: ARRAY 256 OF BYTE
		END;

	PROCEDURE Close (fd: INTEGER);
		VAR res: INTEGER;
	BEGIN
		IF fd >= 0 THEN res := Libc.close(fd) END
	END Close;

	PROCEDURE ParseAdr (IN s: ARRAY OF CHAR; OUT a: Net.sockaddr_in): BOOLEAN;
	(* "a.b.c.d:port" *)
		VAR i, colon, port: INTEGER; host: ARRAY 64 OF SHORTCHAR;
	BEGIN
		colon := -1; i := 0; WHILE (i < LEN(s)) & (s[i] # 0X) DO IF s[i] = ":" THEN colon := i END; INC(i) END;
		IF (colon <= 0) OR (colon >= LEN(host)) THEN RETURN FALSE END;
		FOR i := 0 TO colon - 1 DO host[i] := SHORT(s[i]) END; host[colon] := 0X;
		port := 0; i := colon + 1;
		WHILE (s[i] >= "0") & (s[i] <= "9") DO port := port * 10 + ORD(s[i]) - ORD("0"); INC(i) END;
		a.sin_family := Net.PF_INET; a.sin_port := Net.htons(SHORT(port));
		a.sin_addr.S_un.S_addr := Net.inet_addr(host);
		RETURN TRUE
	END ParseAdr;

	PROCEDURE NoDelay (fd: INTEGER);
		VAR one, res: INTEGER;
	BEGIN
		one := 1; res := Net.setsockopt(fd, Net.IPPROTO_TCP, {0}, S.ADR(one), 4)	(* TCP_NODELAY *)
	END NoDelay;

	PROCEDURE New* (IN listen: ARRAY OF CHAR; OUT w: Wire; OUT res: INTEGER);
	(** Провод, слушающий listen ("a.b.c.d:port"). Пост: res = 0 — w готов;
		иначе w = NIL: 1 — адрес, 2 — сокет, 3 — bind/listen. *)
		VAR a: Net.sockaddr_in; one, r: INTEGER;
	BEGIN
		w := NIL;
		IF ~ParseAdr(listen, a) THEN res := 1; RETURN END;
		NEW(w); w.np := 0; w.nc := 0;
		w.ls := Net.socket(Net.PF_INET, Net.SOCK_STREAM, Net.IPPROTO_TCP);
		IF w.ls < 0 THEN w := NIL; res := 2; RETURN END;
		one := 1; r := Net.setsockopt(w.ls, Net.SOL_SOCKET, Net.SO_REUSEADDR, S.ADR(one), 4);
		IF (Net.bind(w.ls, S.VAL(Net.sockaddr, a), SIZE(Net.sockaddr_in)) # 0) OR (Net.listen(w.ls, 64) # 0) THEN
			Close(w.ls); w := NIL; res := 3; RETURN
		END;
		res := 0
	END New;

	PROCEDURE Peer* (w: Wire; IN name, adr: ARRAY OF CHAR);
	(** Адрес узла name. Пред: адрес разбирается — 20; узлов не больше maxNodes — 21. *)
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < w.np) & (w.p[i].name # name) DO INC(i) END;
		IF i = w.np THEN ASSERT(w.np < ActorVNet.maxNodes, 21); INC(w.np); w.p[i].fd := -1; w.p[i].out := NIL END;
		w.p[i].name := name$;
		ASSERT(ParseAdr(adr, w.p[i].adr), 20)
	END Peer;

	PROCEDURE Drop (w: Wire; VAR p: PeerRec);
	BEGIN
		Close(p.fd); p.fd := -1; p.beg := 0; p.end := 0; INC(w.lost)
	END Drop;

	PROCEDURE Errno (): INTEGER;
		VAR e: INTEGER;
	BEGIN
		S.GET(Libc.__errno_location(), e); RETURN e
	END Errno;

	PROCEDURE Push (w: Wire; VAR p: PeerRec);
	(* отдать сокету, что влезет, без ожидания *)
		VAR k: S.ADDRESS;
	BEGIN
		WHILE (p.fd >= 0) & (p.beg < p.end) DO
			k := Net.send(p.fd, S.ADR(p.out[p.beg]), p.end - p.beg, dontWait + noSignal);
			IF k > 0 THEN INC(p.beg, S.VAL(INTEGER, k))
			ELSIF k < 0 THEN
				IF Errno() = Libc.EAGAIN THEN RETURN END;
				Drop(w, p)
			ELSE RETURN
			END
		END;
		IF p.beg = p.end THEN p.beg := 0; p.end := 0 END
	END Push;

	PROCEDURE Put (VAR p: PeerRec; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	BEGIN
		IF p.end + 4 + len > outCap THEN
			IF p.beg > 0 THEN S.MOVE(S.ADR(p.out[p.beg]), S.ADR(p.out[0]), p.end - p.beg); DEC(p.end, p.beg); p.beg := 0 END;
			IF p.end + 4 + len > outCap THEN RETURN FALSE END
		END;
		S.PUT(S.ADR(p.out[p.end]), len); S.MOVE(S.ADR(b[0]), S.ADR(p.out[p.end + 4]), len);
		INC(p.end, 4 + len);
		RETURN TRUE
	END Put;

	PROCEDURE Connect (w: Wire; VAR p: PeerRec): BOOLEAN;
		VAR hl: INTEGER; okp: BOOLEAN;
	BEGIN
		p.fd := Net.socket(Net.PF_INET, Net.SOCK_STREAM, Net.IPPROTO_TCP);
		IF p.fd < 0 THEN RETURN FALSE END;
		IF Net.connect(p.fd, S.VAL(Net.sockaddr, p.adr), SIZE(Net.sockaddr_in)) # 0 THEN Close(p.fd); p.fd := -1; RETURN FALSE END;
		NoDelay(p.fd);
		IF p.out = NIL THEN NEW(p.out, outCap) END;
		p.beg := 0; p.end := 0;
		ActorVNet.HelloFrame(w.hello, hl); okp := Put(p, w.hello, hl);
		RETURN TRUE
	END Connect;

	PROCEDURE (w: Wire) Send* (IN to: ARRAY OF CHAR; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < w.np) & (w.p[i].name # to) DO INC(i) END;
		IF (i = w.np) OR (w.p[i].fd < 0) & ~Connect(w, w.p[i]) OR ~Put(w.p[i], b, len) THEN INC(w.dropped); RETURN FALSE END;
		Push(w, w.p[i]);
		RETURN TRUE
	END Send;

	PROCEDURE Shut (w: Wire; j: INTEGER);
		VAR t: Conn;
	BEGIN
		Close(w.c[j].fd); DEC(w.nc);
		t := w.c[j]; w.c[j] := w.c[w.nc]; w.c[w.nc] := t	(* буфер закрытого — месту в конце *)
	END Shut;

	PROCEDURE Frames (w: Wire; j: INTEGER): BOOLEAN;
	(* разобрать целые кадры буфера соединения j; FALSE — закрыть *)
		VAR pos, len: INTEGER;
	BEGIN
		pos := 0;
		LOOP
			IF w.c[j].n - pos < 4 THEN EXIT END;
			S.GET(S.ADR(w.c[j].in[pos]), len);
			IF (len <= 0) OR (len > ActorVNet.frameCap) THEN RETURN FALSE END;
			IF w.c[j].n - pos - 4 < len THEN EXIT END;
			IF ~w.c[j].hello THEN
				IF len > LEN(w.hello) THEN RETURN FALSE END;
				S.MOVE(S.ADR(w.c[j].in[pos + 4]), S.ADR(w.hello[0]), len);
				IF ~ActorVNet.Accept(w.hello, len, w.c[j].peer, w.c[j].width) THEN INC(w.refused); RETURN FALSE END;
				w.c[j].hello := TRUE; INCL(w.widths, w.c[j].width MOD 32)
			ELSE ActorVNet.Deliver(w.c[j].in^, pos + 4, len)
			END;
			INC(pos, 4 + len)
		END;
		IF pos > 0 THEN
			IF w.c[j].n > pos THEN S.MOVE(S.ADR(w.c[j].in[pos]), S.ADR(w.c[j].in[0]), w.c[j].n - pos) END;
			DEC(w.c[j].n, pos)
		END;
		RETURN TRUE
	END Frames;

	PROCEDURE Poll* (w: Wire; ms: INTEGER): INTEGER;
	(** Ждёт сокеты до ms мс: принимает соединения, читает кадры (Deliver),
		дописывает исходящие буферы. Не из обработчика.
		Пост: кадров и соединений обработано (0 — ничего не пришло). *)
		VAR nf, i, j, r, fd, ev: INTEGER; k: S.ADDRESS; a: Net.sockaddr_in; al: Net.socklen_t; did: INTEGER;
	BEGIN
		did := 0;
		w.fds[0].fd := w.ls; w.fds[0].events := POLLIN; w.fds[0].revents := 0; nf := 1;
		FOR j := 0 TO w.nc - 1 DO w.fds[nf].fd := w.c[j].fd; w.fds[nf].events := POLLIN; w.fds[nf].revents := 0; INC(nf) END;
		FOR i := 0 TO w.np - 1 DO
			IF (w.p[i].fd >= 0) & (w.p[i].beg < w.p[i].end) THEN
				w.fds[nf].fd := w.p[i].fd; w.fds[nf].events := POLLOUT; w.fds[nf].revents := 0; INC(nf)
			END
		END;
		r := Net.poll(w.fds, nf, ms);
		IF r <= 0 THEN RETURN 0 END;
		(* исходящие *)
		FOR i := 0 TO w.np - 1 DO IF (w.p[i].fd >= 0) & (w.p[i].beg < w.p[i].end) THEN Push(w, w.p[i]) END END;
		(* входящие: с конца, Shut переставляет *)
		j := w.nc - 1;
		WHILE j >= 0 DO
			ev := w.fds[j + 1].revents;
			IF ev # 0 THEN
				k := Net.recv(w.c[j].fd, S.ADR(w.c[j].in[w.c[j].n]), inCap - w.c[j].n, dontWait);
				IF k > 0 THEN
					INC(w.c[j].n, S.VAL(INTEGER, k)); INC(did);
					IF ~Frames(w, j) THEN Shut(w, j) END
				ELSIF (k = 0) OR (Errno() # Libc.EAGAIN) THEN Shut(w, j); INC(w.lost)
				END
			END;
			DEC(j)
		END;
		IF w.fds[0].revents # 0 THEN
			al := SIZE(Net.sockaddr_in);
			fd := Net.accept(w.ls, S.VAL(Net.sockaddr, a), al);
			IF (fd >= 0) & (w.nc < maxConns) THEN
				NoDelay(fd);
				w.c[w.nc].fd := fd; w.c[w.nc].n := 0; w.c[w.nc].hello := FALSE;
				IF w.c[w.nc].in = NIL THEN NEW(w.c[w.nc].in, inCap) END;
				INC(w.nc); INC(w.accepted); INC(did)
			ELSIF fd >= 0 THEN Close(fd)
			END
		END;
		RETURN did
	END Poll;

	PROCEDURE Pending* (w: Wire): INTEGER;
	(** Пост: байт в исходящих буферах. *)
		VAR i, s: INTEGER;
	BEGIN
		s := 0; FOR i := 0 TO w.np - 1 DO IF w.p[i].fd >= 0 THEN INC(s, w.p[i].end - w.p[i].beg) END END;
		RETURN s
	END Pending;

	PROCEDURE Shutdown* (w: Wire);
		VAR i: INTEGER;
	BEGIN
		Close(w.ls); w.ls := -1;
		FOR i := 0 TO w.np - 1 DO Close(w.p[i].fd); w.p[i].fd := -1 END;
		WHILE w.nc > 0 DO Shut(w, w.nc - 1) END
	END Shutdown;

END ActorVNetTcp.

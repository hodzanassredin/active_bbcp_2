MODULE ActorVNetTcp;
(** Интерфейс одобрен владельцем 03.12.2026.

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
	«не более одного раза». Poll зовёт главный цикл узла. Сокеты — через Os (Linux: poll, Windows: WSAPoll; ADR 0085, 0093).

	Защищённый канал (Secure, ADR 0099): каждое соединение ведёт канал ActorVSec (ActorVTls — TLS 1.3 со взаимной
	проверкой); буферы провода держат открытый текст, канал шифрует его и сам пишет в сокет. Исходящее соединение
	к узлу X ждёт сертификата с именем X; принятое — сверяет имя из ActorVNet.Accept с именем сертификата второй
	стороны (другое — соединение закрывается, forged). Исходящие соединения тогда читаются тоже: по ним идёт
	рукопожатие. *)

	IMPORT S := SYSTEM, Os, ActorVNet, ActorVSec;

	CONST
		maxConns = 64;
		outCap = 8 * ActorVNet.frameCap;
		inCap = ActorVNet.frameCap + 8;
		(** порчи для тестов *)
		mutNoCertName* = 0;	(** имя из рукопожатия провода не сверяется с именем сертификата *)

	TYPE
		Bytes = POINTER TO ARRAY OF BYTE;

		PeerRec = RECORD
			name: ActorVNet.Name;
			ip, port: INTEGER;
			fd: INTEGER;
			out: Bytes; beg, end: INTEGER;
			l: ActorVSec.Link;	(* канал соединения; NIL — открытый TCP *)
			at: INTEGER	(* номер в w.fds последнего Poll; -1 — не ждали *)
		END;

		Conn = RECORD
			fd: INTEGER;
			in: Bytes; n: INTEGER;
			hello: BOOLEAN;
			peer: ActorVNet.Name;
			width: INTEGER;
			l: ActorVSec.Link
		END;

		Wire* = POINTER TO LIMITED RECORD (ActorVNet.Wire)
			dropped-, lost-, accepted-, refused-: LONGINT;	(** кадров потеряно (буфер полон, нет связи); обрывов; соединений принято; отвергнуто *)
			forged-: LONGINT;	(** принятых соединений, где узел назвался не тем именем, что в его сертификате *)
			sec: ActorVSec.Config;
			widths-: SET;	(** ширины адреса принятых узлов: 4 — i386, 8 — amd64 *)
			ls: INTEGER;
			p: ARRAY ActorVNet.maxNodes OF PeerRec; np: INTEGER;
			c: ARRAY maxConns OF Conn; nc: INTEGER;
			fds: ARRAY maxConns + ActorVNet.maxNodes + 1 OF Os.PollItem;
			hello: ARRAY 256 OF BYTE;
			sink: ARRAY 256 OF BYTE	(* открытый текст, пришедший по исходящему соединению, — не нужен *)
		END;

	VAR
		mutations*: SET;

	PROCEDURE Close (fd: INTEGER);
	BEGIN
		Os.hook.NetClose(fd)
	END Close;

	PROCEDURE ParseAdr (IN s: ARRAY OF CHAR; OUT ip, port: INTEGER): BOOLEAN;
	(* "a.b.c.d:port": четыре байта адреса в порядке сети (первый — младший) и порт *)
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

	PROCEDURE New* (IN listen: ARRAY OF CHAR; OUT w: Wire; OUT res: INTEGER);
	(** Провод, слушающий listen ("a.b.c.d:port"). Пост: res = 0 — w готов;
		иначе w = NIL: 1 — адрес, 2 — сокет, 3 — bind/listen. *)
		VAR ip, port, ls: INTEGER;
	BEGIN
		w := NIL;
		IF ~ParseAdr(listen, ip, port) THEN res := 1; RETURN END;
		ls := Os.hook.NetListen(ip, port, 64);
		IF ls = -2 THEN res := 2; RETURN END;
		IF ls < 0 THEN res := 3; RETURN END;
		NEW(w); w.np := 0; w.nc := 0; w.ls := ls;
		res := 0
	END New;

	PROCEDURE Secure* (w: Wire; c: ActorVSec.Config);
	(** Все соединения провода — через каналы c (ActorVTls.Config). Пред: соединений ещё нет — 20. *)
		VAR i: INTEGER;
	BEGIN
		ASSERT(w.nc = 0, 20);
		FOR i := 0 TO w.np - 1 DO ASSERT(w.p[i].fd < 0, 20) END;
		w.sec := c
	END Secure;

	PROCEDURE Peer* (w: Wire; IN name, adr: ARRAY OF CHAR);
	(** Адрес узла name. Пред: адрес разбирается — 20; узлов не больше maxNodes — 21. *)
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < w.np) & (w.p[i].name # name) DO INC(i) END;
		IF i = w.np THEN ASSERT(w.np < ActorVNet.maxNodes, 21); INC(w.np); w.p[i].fd := -1; w.p[i].out := NIL; w.p[i].l := NIL END;
		w.p[i].name := name$;
		ASSERT(ParseAdr(adr, w.p[i].ip, w.p[i].port), 20)
	END Peer;

	PROCEDURE Drop (w: Wire; VAR p: PeerRec);
	BEGIN
		Close(p.fd); p.fd := -1; p.beg := 0; p.end := 0; p.l := NIL; INC(w.lost)
	END Drop;

	PROCEDURE Push (w: Wire; VAR p: PeerRec);
	(* отдать сокету, что влезет, без ожидания *)
		VAR k: INTEGER;
	BEGIN
		IF (p.fd >= 0) & (p.l # NIL) THEN
			(* открытый текст — каналу, как только он проверил сервер; шифрованное он пишет в сокет сам *)
			IF (p.beg < p.end) & p.l.Ready() & p.l.Write(p.out^, p.beg, p.end - p.beg) THEN p.beg := 0; p.end := 0 END;
			IF (p.l.Flush(p.fd) = -2) OR p.l.Failed() THEN Drop(w, p) END;
			RETURN
		END;
		WHILE (p.fd >= 0) & (p.beg < p.end) DO
			k := Os.hook.NetSend(p.fd, S.ADR(p.out[p.beg]), p.end - p.beg);
			IF k > 0 THEN INC(p.beg, k)
			ELSIF k < 0 THEN Drop(w, p)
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
		p.fd := Os.hook.NetConnect(p.ip, p.port);
		IF p.fd < 0 THEN p.fd := -1; RETURN FALSE END;
		IF p.out = NIL THEN NEW(p.out, outCap) END;
		p.beg := 0; p.end := 0;
		IF w.sec # NIL THEN p.l := w.sec.Client(p.name) END;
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
		Close(w.c[j].fd); w.c[j].l := NIL; DEC(w.nc);
		t := w.c[j]; w.c[j] := w.c[w.nc]; w.c[w.nc] := t	(* буфер закрытого — месту в конце *)
	END Shut;

	PROCEDURE Frames (w: Wire; j: INTEGER): BOOLEAN;
	(* разобрать целые кадры буфера соединения j; FALSE — закрыть *)
		VAR pos, len: INTEGER; name: ActorVNet.Name;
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
				IF w.c[j].l # NIL THEN
					w.c[j].l.Peer(name);
					IF (name # w.c[j].peer) & ~(mutNoCertName IN mutations) THEN INC(w.forged); RETURN FALSE END
				END;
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

	PROCEDURE Linked (w: Wire; VAR p: PeerRec);
	(* исходящее соединение с каналом: рукопожатие (ответы сервера), затем отдать накопленное *)
		VAR k: INTEGER;
	BEGIN
		REPEAT k := p.l.Recv(p.fd, w.sink, 0, LEN(w.sink)) UNTIL k <= 0;
		IF (k = 0) OR (k = -2) THEN Drop(w, p) ELSE Push(w, p) END
	END Linked;

	PROCEDURE Readable (w: Wire; j: INTEGER): INTEGER;
	(* прочесть соединение j; пост: как NetRecv — > 0 байт, -1 нечего, 0 закрыто, -2 ошибка *)
	BEGIN
		IF w.c[j].l = NIL THEN RETURN Os.hook.NetRecv(w.c[j].fd, S.ADR(w.c[j].in[w.c[j].n]), inCap - w.c[j].n) END;
		RETURN w.c[j].l.Recv(w.c[j].fd, w.c[j].in^, w.c[j].n, inCap - w.c[j].n)
	END Readable;

	PROCEDURE Poll* (w: Wire; ms: INTEGER): INTEGER;
	(** Ждёт сокеты до ms мс: принимает соединения, читает кадры (Deliver),
		дописывает исходящие буферы. Не из обработчика.
		Пост: кадров и соединений обработано (0 — ничего не пришло). *)
		VAR nf, i, j, r, fd, ev, k: INTEGER; did: INTEGER; l: ActorVSec.Link;
	BEGIN
		did := 0;
		w.fds[0].fd := w.ls; w.fds[0].events := Os.evIn; w.fds[0].revents := 0; nf := 1;
		FOR j := 0 TO w.nc - 1 DO
			w.fds[nf].fd := w.c[j].fd; w.fds[nf].events := Os.evIn; w.fds[nf].revents := 0;
			l := w.c[j].l;
			IF l # NIL THEN
				IF l.Pending() > 0 THEN w.fds[nf].events := Os.evIn + Os.evOut END;
				IF l.Buffered() THEN ms := 0 END
			END;
			INC(nf)
		END;
		FOR i := 0 TO w.np - 1 DO
			w.p[i].at := -1; l := w.p[i].l;
			IF (w.p[i].fd >= 0) & ((w.p[i].beg < w.p[i].end) OR (l # NIL)) THEN
				w.fds[nf].fd := w.p[i].fd; w.fds[nf].events := 0; w.fds[nf].revents := 0;
				IF (l = NIL) & (w.p[i].beg < w.p[i].end) OR (l # NIL) & (l.Pending() > 0) THEN w.fds[nf].events := Os.evOut END;
				IF l # NIL THEN
					IF w.fds[nf].events = 0 THEN w.fds[nf].events := Os.evIn ELSE w.fds[nf].events := Os.evIn + Os.evOut END;
					IF l.Buffered() OR l.Ready() & (w.p[i].beg < w.p[i].end) THEN ms := 0 END
				END;
				w.p[i].at := nf; INC(nf)
			END
		END;
		r := Os.hook.NetPoll(w.fds, nf, ms);
		(* исходящие *)
		FOR i := 0 TO w.np - 1 DO
			IF w.p[i].fd >= 0 THEN
				IF w.p[i].l # NIL THEN
					IF (w.p[i].at >= 0) & (w.fds[w.p[i].at].revents # 0) OR w.p[i].l.Buffered() OR w.p[i].l.Failed()
						OR w.p[i].l.Ready() & (w.p[i].beg < w.p[i].end) THEN Linked(w, w.p[i]) END
				ELSIF (r > 0) & (w.p[i].beg < w.p[i].end) THEN Push(w, w.p[i])
				END
			END
		END;
		(* входящие: с конца, Shut переставляет *)
		j := w.nc - 1;
		WHILE j >= 0 DO
			ev := w.fds[j + 1].revents; l := w.c[j].l;
			IF (ev # 0) OR (l # NIL) & (l.Buffered() OR l.Failed()) THEN
				k := Readable(w, j);
				IF k > 0 THEN
					INC(w.c[j].n, k); INC(did);
					IF ~Frames(w, j) THEN Shut(w, j) END
				ELSIF k # -1 THEN	(* 0 — собеседник закрыл, -2 — ошибка; -1 — нечего читать *)
					IF (l # NIL) & l.Failed() THEN INC(w.refused) ELSE INC(w.lost) END;
					Shut(w, j)
				END
			END;
			DEC(j)
		END;
		IF (r > 0) & (w.fds[0].revents # 0) THEN
			fd := Os.hook.NetAccept(w.ls);
			IF (fd >= 0) & (w.nc < maxConns) THEN
				w.c[w.nc].fd := fd; w.c[w.nc].n := 0; w.c[w.nc].hello := FALSE;
				IF w.c[w.nc].in = NIL THEN NEW(w.c[w.nc].in, inCap) END;
				IF w.sec # NIL THEN w.c[w.nc].l := w.sec.Server() ELSE w.c[w.nc].l := NIL END;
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
		s := 0;
		FOR i := 0 TO w.np - 1 DO
			IF w.p[i].fd >= 0 THEN
				INC(s, w.p[i].end - w.p[i].beg);
				IF w.p[i].l # NIL THEN INC(s, w.p[i].l.Pending()) END
			END
		END;
		RETURN s
	END Pending;

	PROCEDURE PeerLink* (w: Wire; IN name: ARRAY OF CHAR): ActorVSec.Link;
	(** Пост: канал исходящего соединения к узлу name; NIL — соединения нет или провод без Secure. *)
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < w.np) & (w.p[i].name # name) DO INC(i) END;
		IF (i = w.np) OR (w.p[i].fd < 0) THEN RETURN NIL END;
		RETURN w.p[i].l
	END PeerLink;

	PROCEDURE Shutdown* (w: Wire);
		VAR i: INTEGER;
	BEGIN
		Close(w.ls); w.ls := -1;
		FOR i := 0 TO w.np - 1 DO Close(w.p[i].fd); w.p[i].fd := -1; w.p[i].l := NIL END;
		WHILE w.nc > 0 DO Shut(w, w.nc - 1) END
	END Shutdown;

END ActorVNetTcp.

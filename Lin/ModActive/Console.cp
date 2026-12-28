MODULE LinConsole;

	(*
		A. V. Shiryaev, 2012.10, 2016.11
		Console implementation for Linux, OpenBSD, FreeBSD and NetBSD
		I. A. Denisov, 2020.01
		Change iconv to Strings UTF-8
	*)

	IMPORT S := SYSTEM, Console, Utf, Poller, Libc := LinLibc, Ioctl := LinIoctl;

	CONST
		maxEv = 256;		(* событий за один epoll_wait *)
		maxReady = 1024;	(* ожидающих, разбуженных за один Wait; остальные дождутся следующего *)
		maxFd = 16777216;
		(* события epoll; значения совпадают с poll *)
		pollIn = 1; pollOut = 4; pollErr = 8; pollHup = 16;
		epOneShot = 40000000H;
		ctlAdd = 1; ctlDel = 2; ctlMod = 3;
		epollCloexec = 80000H;

	TYPE
		Cons = POINTER TO RECORD (Console.Console) END;

		(* Запись ожидания. Записи одного дескриптора связаны в цепочку
		   (next), свободные — в список свободных; номера — от 1. *)
		Entry = RECORD
			fd: INTEGER;
			events: SET;
			w: Poller.Waiter;
			next: INTEGER
		END;
		EntryArr = POINTER TO ARRAY OF Entry;
		IntArr = POINTER TO ARRAY OF INTEGER;
		BoolArr = POINTER TO ARRAY OF BOOLEAN;

		PollHook = POINTER TO RECORD (Poller.Hook) END;

	VAR
		cons: Cons;
		input: Libc.PtrFILE;
		epfd: INTEGER;
		entries: EntryArr;
		nEntries: INTEGER;	(* занято записей из массива, включая свободные в списке *)
		freeHead: INTEGER;
		fdHead: IntArr;		(* дескриптор -> первая запись цепочки *)
		fdIn: BoolArr;		(* дескриптор известен epoll (ADD уже был) *)
		evbuf: ARRAY maxEv OF Libc.epoll_event;
		readyW: ARRAY maxReady OF Poller.Waiter;
		readyEv: ARRAY maxReady OF SET;
		nReady: INTEGER;
		stdinFd: INTEGER;
		stdinArmed: BOOLEAN;	(* stdin сейчас в наборе epoll *)
		stdinNoEpoll: BOOLEAN;	(* epoll не принял stdin (обычный файл): он «всегда готов», как у poll *)
		(* Конец ввода уже объявлен: stdin больше не участвует в ожидании.
		   Иначе закрытый stdin (файл команд кончился) всегда «готов»,
		   ожидание возвращается сразу, и главный цикл крутится вхолостую. *)
		stdinEof: BOOLEAN;

	(* --- хук Poller: epoll, одноразовая регистрация --------------------------
	   Стоимость Wait — O(готовых), а не O(зарегистрированных): ядро хранит набор,
	   ожидающий добавляет дескриптор раз (EPOLLONESHOT), срабатывание его отключает. *)

	PROCEDURE Errno (): INTEGER;
		VAR e: INTEGER;
	BEGIN
		S.GET(Libc.__errno_location(), e);
		RETURN e
	END Errno;

	PROCEDURE MapEvents (revents: INTEGER): SET;
		VAR s: SET;
	BEGIN
		s := {};
		IF ODD(revents DIV pollIn) THEN INCL(s, 1) END;
		IF ODD(revents DIV pollOut) THEN INCL(s, 2) END;
		IF ODD(revents DIV pollErr) THEN INCL(s, 3) END;
		IF ODD(revents DIV pollHup) THEN INCL(s, 4) END;
		RETURN s
	END MapEvents;

	PROCEDURE EnsureFd (fd: INTEGER);
		VAR n, i: INTEGER; h: IntArr; k: BoolArr;
	BEGIN
		IF (fdHead = NIL) OR (fd >= LEN(fdHead^)) THEN
			n := 1024;
			IF fdHead # NIL THEN n := 2 * LEN(fdHead^) END;
			WHILE n <= fd DO n := 2 * n END;
			NEW(h, n); NEW(k, n);
			IF fdHead # NIL THEN
				FOR i := 0 TO LEN(fdHead^) - 1 DO h[i] := fdHead[i]; k[i] := fdIn[i] END
			END;
			fdHead := h; fdIn := k
		END
	END EnsureFd;

	PROCEDURE NewEntry (): INTEGER;
		VAR i, n: INTEGER; e: EntryArr;
	BEGIN
		IF freeHead # 0 THEN
			i := freeHead - 1; freeHead := entries[i].next
		ELSE
			IF (entries = NIL) OR (nEntries >= LEN(entries^)) THEN
				n := 256;
				IF entries # NIL THEN n := 2 * LEN(entries^) END;
				NEW(e, n);
				IF entries # NIL THEN
					FOR i := 0 TO nEntries - 1 DO e[i] := entries[i] END
				END;
				entries := e
			END;
			i := nEntries; INC(nEntries)
		END;
		RETURN i
	END NewEntry;

	PROCEDURE Unlink (idx: INTEGER);
		(* снять запись idx с цепочки её дескриптора и вернуть в свободные *)
		VAR fd, p, prev: INTEGER;
	BEGIN
		fd := entries[idx].fd;
		p := fdHead[fd]; prev := 0;
		WHILE (p # 0) & (p # idx + 1) DO prev := p; p := entries[p - 1].next END;
		IF p # 0 THEN
			IF prev = 0 THEN fdHead[fd] := entries[idx].next
			ELSE entries[prev - 1].next := entries[idx].next END
		END;
		entries[idx].w := NIL;
		entries[idx].next := freeHead; freeHead := idx + 1
	END Unlink;

	PROCEDURE ChainMask (fd: INTEGER): INTEGER;
		VAR p, m: INTEGER; i, o: BOOLEAN;
	BEGIN
		p := fdHead[fd]; i := FALSE; o := FALSE;
		WHILE p # 0 DO
			IF 1 IN entries[p - 1].events THEN i := TRUE END;
			IF 2 IN entries[p - 1].events THEN o := TRUE END;
			p := entries[p - 1].next
		END;
		m := epOneShot;
		IF i THEN m := m + pollIn END;
		IF o THEN m := m + pollOut END;
		RETURN m
	END ChainMask;

	PROCEDURE Ctl (op, fd, mask: INTEGER): INTEGER;
		VAR ev: Libc.epoll_event;
	BEGIN
		ev.events := mask; ev.data0 := fd; ev.data1 := 0;
		RETURN Libc.epoll_ctl(epfd, op, fd, S.ADR(ev))
	END Ctl;

	PROCEDURE Arm (fd: INTEGER): BOOLEAN;
		(* включить дескриптор на объединение событий его цепочки *)
		VAR op, res, m: INTEGER;
	BEGIN
		m := ChainMask(fd);
		IF fdIn[fd] THEN op := ctlMod ELSE op := ctlAdd END;
		res := Ctl(op, fd, m);
		IF res # 0 THEN
			(* дескриптор могли закрыть и открыть снова под тем же номером *)
			IF (op = ctlMod) & (Errno() = Libc.ENOENT) THEN res := Ctl(ctlAdd, fd, m)
			ELSIF (op = ctlAdd) & (Errno() = Libc.EEXIST) THEN res := Ctl(ctlMod, fd, m) END
		END;
		fdIn[fd] := res = 0;
		RETURN res = 0
	END Arm;

	PROCEDURE (h: PollHook) Add (fd: INTEGER; events: SET; w: Poller.Waiter);
		VAR idx: INTEGER;
	BEGIN
		IF w.slot # 0 THEN h.Remove(w) END;
		IF (fd < 0) OR (fd >= maxFd) THEN w.Ready(events); RETURN END;
		EnsureFd(fd);
		idx := NewEntry();
		entries[idx].fd := fd; entries[idx].events := events;
		entries[idx].w := w;
		entries[idx].next := fdHead[fd]; fdHead[fd] := idx + 1;
		w.slot := idx + 1;
		IF ~Arm(fd) THEN
			(* epoll не берёт дескриптор (обычный файл): он «готов» всегда, как у poll *)
			Unlink(idx); w.slot := 0;
			w.Ready(events)
		END
	END Add;

	PROCEDURE (h: PollHook) Remove (w: Poller.Waiter);
	BEGIN
		IF w.slot # 0 THEN
			Unlink(w.slot - 1); w.slot := 0
		END
	END Remove;

	PROCEDURE Collect (fd: INTEGER; ev: SET);
		(* снять с цепочки fd готовые записи в список разбуживаемых; остаток включить снова *)
		VAR p, nx: INTEGER; hit: BOOLEAN;
	BEGIN
		IF (fd < 0) OR (fdHead = NIL) OR (fd >= LEN(fdHead^)) THEN RETURN END;
		p := fdHead[fd];
		WHILE p # 0 DO
			nx := entries[p - 1].next;
			hit := (entries[p - 1].events * ev # {}) OR (ev * {3, 4} # {});
			IF hit & (nReady < maxReady) THEN
				readyW[nReady] := entries[p - 1].w; readyEv[nReady] := ev; INC(nReady);
				entries[p - 1].w.slot := 0;	(* запись свободна: Add/Remove этого ожидающего из чужого Ready до его очереди не
					освобождает её второй раз (кольцо в списке свободных — вечный цикл в ChainMask, ADR 0184) *)
				Unlink(p - 1)
			END;
			p := nx
		END;
		IF fdHead[fd] # 0 THEN
			IF ~Arm(fd) THEN
				(* не удалось включить снова: разбудить остальных, пусть повторят *)
				p := fdHead[fd];
				WHILE (p # 0) & (nReady < maxReady) DO
					nx := entries[p - 1].next;
					readyW[nReady] := entries[p - 1].w; readyEv[nReady] := entries[p - 1].events; INC(nReady);
					entries[p - 1].w.slot := 0;
					Unlink(p - 1);
					p := nx
				END
			END
		END
	END Collect;

	PROCEDURE (h: PollHook) Wait (timeout: LONGINT; console: BOOLEAN): BOOLEAN;
		VAR i, res, avail, fd, t: INTEGER; stdinReady, stdinEv: BOOLEAN; w: Poller.Waiter; ev: SET;
	BEGIN
		stdinReady := FALSE; stdinEv := FALSE;
		t := SHORT(timeout);
		IF console & ~stdinEof & ~stdinArmed & ~stdinNoEpoll THEN
			IF Ctl(ctlAdd, stdinFd, pollIn) = 0 THEN stdinArmed := TRUE
			ELSE stdinNoEpoll := TRUE END
		END;
		IF stdinArmed & (~console OR stdinEof) THEN
			IF Ctl(ctlDel, stdinFd, 0) = 0 THEN END;
			stdinArmed := FALSE
		END;
		IF console & ~stdinEof & stdinNoEpoll THEN t := 0 END;
		nReady := 0;
		res := Libc.epoll_wait(epfd, S.ADR(evbuf[0]), maxEv, t);
		IF console & ~stdinEof & stdinNoEpoll THEN stdinEv := TRUE END;
		FOR i := 0 TO res - 1 DO
			fd := evbuf[i].data0;
			IF stdinArmed & (fd = stdinFd) THEN stdinEv := TRUE
			ELSE Collect(fd, MapEvents(evbuf[i].events)) END
		END;
		(* Прежнее поведение: любое событие stdin (в т.ч. HUP) — это
		   ввод. Но конец файла объявляем ровно один раз: по нему
		   интерпретатор дочитывает пустую строку и выходит, а
		   главный цикл перестаёт крутиться на «вечно готовом» stdin. *)
		IF stdinEv & console & ~stdinEof THEN
			stdinReady := TRUE;
			avail := 0;
			IF (Ioctl.ioctl1(stdinFd, Ioctl.FIONREAD, avail) # 0) OR (avail = 0) THEN
				stdinEof := TRUE
			END
		END;
		(* Ready может зарегистрироваться снова: список вынут из таблицы заранее *)
		i := 0;
		WHILE i < nReady DO
			w := readyW[i]; ev := readyEv[i]; readyW[i] := NIL;
			w.slot := 0;
			INC(i);
			w.Ready(ev)
		END;
		nReady := 0;
		RETURN stdinReady
	END Wait;

	PROCEDURE (cons: Cons) ReadLn (OUT s: ARRAY OF CHAR);
		CONST
			maxLineLen = 2048 - 1; (* without null terminating shortchar *)
		VAR
			str: Libc.PtrSTR;
			ss: ARRAY maxLineLen + 1 OF SHORTCHAR;
			res: INTEGER;
	BEGIN
		ss[LEN(ss)-1] := 0X;
		str := Libc.fgets(ss, LEN(ss), input);
		IF (str # NIL) & (LEN(ss$) = maxLineLen) & (ss[maxLineLen-1] # 0AX) THEN
			(* line too long: skip the rest of it and report, the caller gets an empty line *)
			REPEAT str := Libc.fgets(ss, LEN(ss), input)
			UNTIL (str = NIL) OR (ss[LEN(ss$)-1] = 0AX);
			res := Libc.printfs("%s", "input line longer than 2047 bytes skipped" + 0AX);
			res := Libc.fflush(Libc.NULL);
			s[0] := 0AX; s[1] := 0X
		ELSIF (str # NIL) & (ss[LEN(ss)-1] = 0X) THEN
			ASSERT(LEN(ss$) < LEN(s), 20);
			Utf.Utf8ToString(ss, s, res);
			ASSERT(res = 0, 60)
		ELSE s[0] := 0X END
	END ReadLn;

	PROCEDURE (cons: Cons) WaitInput (timeout: LONGINT): BOOLEAN;
		(* Есть ли ввод? poll на stdin даёт циклу возможность исполнять
		   действия, пока пользователь не ввёл строку. stdin переведён в
		   небуферизованный режим (setvbuf), иначе stdio прочитал бы
		   несколько строк вперёд и poll врал бы. В тот же poll попадают
		   дескрипторы, зарегистрированные через Poller. *)
	BEGIN
		RETURN Poller.WaitConsole(timeout)
	END WaitInput;

	PROCEDURE Printf (IN s: ARRAY OF CHAR; len: INTEGER);
		VAR res, i, n: INTEGER; tmp: ARRAY 64 OF CHAR;
			ss: ARRAY 128 OF SHORTCHAR;
	BEGIN
		i := 0;
		WHILE i < len DO
			n := 0;
			WHILE (i < len) & (n < LEN(tmp) - 1) DO
				tmp[n] := s[i];
				INC(n); INC(i)
			END;
			tmp[n] := 0X;
			Utf.StringToUtf8(tmp, ss, res);
			IF res # 0 THEN
				(* fallback ascii conversion *)
				ss := SHORT(tmp)
			END;
			res := Libc.printfs("%s", ss);
			res := Libc.fflush(Libc.NULL)
		END
	END Printf;

	PROCEDURE (cons: Cons) WriteChar (c: CHAR);
		VAR s: ARRAY 1 OF CHAR;
	BEGIN
		s[0] := c;
		Printf(s, 1)
	END WriteChar;

	PROCEDURE (cons: Cons) WriteStr (IN text: ARRAY OF CHAR);
	BEGIN
		Printf(text, LEN(text$))
	END WriteStr;

	PROCEDURE (cons: Cons) WriteLn;
	BEGIN
		Printf(0AX, 1)
	END WriteLn;

	PROCEDURE Init;
		VAR hook: PollHook; i: INTEGER;
	BEGIN
		input := Libc.fdopen(Libc.STDIN_FILENO, "rb");
		ASSERT(input # Libc.NULL, 100);
		(* без буфера: poll(fd) должен видеть ровно то, что ещё не прочитано *)
		IF Libc.setvbuf(input, 0, 2, 0) # 0 THEN	(* _IONBF = 2 *)
			(* не фатально: цикл просто будет реже исполнять действия *)
		END;
		epfd := Libc.epoll_create1(epollCloexec);
		ASSERT(epfd >= 0, 101);
		nEntries := 0; freeHead := 0; stdinArmed := FALSE; stdinNoEpoll := FALSE; nReady := 0;
		stdinFd := Libc.fileno(input);
		NEW(hook); Poller.SetHook(hook);
		NEW(cons);
		Console.SetConsole(cons)
	END Init;

	PROCEDURE Close;
		VAR res: INTEGER;
	BEGIN
		res := Libc.fclose(input)
	END Close;

BEGIN
	Init
CLOSE
	Close
END LinConsole.
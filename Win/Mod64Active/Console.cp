MODULE WinConsole;
(** Консоль Windows x64 для активного ядра: ввод/вывод как у Win/Mod64/Console.cp плюс хук Poller на WSAPoll (ADR 0085,
	«Web на Windows»). Только сокеты: порт завершения не используется, файлы WebStatic читаются синхронно.

	Реестр — массив записей фиксированного размера (maxEntries); регистрация одноразовая, как у хука Linux: когда сокет
	готов, запись снимается и зовётся Waiter.Ready. Заполненный реестр или неверный дескриптор — немедленный Ready
	(ожидающий повторит действие и увидит ошибку сам). Без записей Wait спит (WSAPoll с нулём сокетов на Windows не
	принимается). stdin опрашивается срезами по sliceMs: канал — PeekNamedPipe, консоль — WaitForSingleObject, файл — всегда готов. *)
	IMPORT Kernel, S := SYSTEM, Console, Poller, A := WinApi, N := WinNative, K := WinSock;
	CONST
		utf8 = 65001;	(* CP_UTF8: тот же вид вывода, что у консоли Linux *)
		maxEntries = 4096;
		sliceMs = 10;	(* шаг опроса stdin, пока ждём и сокеты, и ввод *)
		fileTypeDisk = 1; fileTypeChar = 2; fileTypePipe = 3;
		pollErr = 1; pollHup = 2; pollNval = 4; pollOutBits = 10H; pollInBits = 300H;
	TYPE
		Cons = POINTER TO RECORD (Console.Console) END;
		Entry = RECORD
			fd: INTEGER; events: SET; w: Poller.Waiter;
			next: INTEGER	(* в цепочке свободных: номер следующей + 1 *)
		END;
		PollHook = POINTER TO RECORD (Poller.Hook) END;
	VAR cons: Cons; input, output: S.ADDRESS;
		entries: ARRAY maxEntries OF Entry;
		nEntries, freeHead: INTEGER;
		pfds: ARRAY maxEntries OF K.PollFd;
		pidx: ARRAY maxEntries OF INTEGER;
		readyW: ARRAY maxEntries OF Poller.Waiter;
		readyEv: ARRAY maxEntries OF SET;
		inType: INTEGER;
		stdinEof: BOOLEAN;	(* конец ввода уже объявлен: stdin больше не участвует в ожидании *)

	PROCEDURE Print (IN text: ARRAY OF CHAR);
		VAR data: ARRAY 4096 OF SHORTCHAR; chars, bytes, written, result, offset: INTEGER;
	BEGIN
		offset := 0;
		WHILE offset < LEN(text$) DO
			chars := MIN(1000, LEN(text$)-offset);
			bytes := A.WideCharToMultiByte(utf8, 0, S.ADR(text[offset]), chars, S.ADR(data), LEN(data), 0, 0);
			IF bytes <= 0 THEN RETURN END;
			result := A.WriteFile(output, S.ADR(data), bytes, written, NIL);
			IF (result = 0) OR (written # bytes) THEN RETURN END;
			INC(offset, chars)
		END
	END Print;
	PROCEDURE (c: Cons) WriteStr (IN text: ARRAY OF CHAR);
	BEGIN Print(text) END WriteStr;
	PROCEDURE (c: Cons) WriteChar (ch: CHAR);
		VAR text: ARRAY 2 OF CHAR;
	BEGIN text[0] := ch; text[1] := 0X; Print(text) END WriteChar;
	PROCEDURE (c: Cons) WriteLn;
	BEGIN Print(0DX+0AX) END WriteLn;
	PROCEDURE (c: Cons) ReadLn (OUT text: ARRAY OF CHAR);
		VAR bytes: ARRAY 4096 OF SHORTCHAR; count, read, result: INTEGER;
	BEGIN
		count := 0;
		LOOP
			result := A.ReadFile(input, S.ADR(bytes[count]), 1, read, NIL);
			IF (result = 0) OR (read = 0) THEN EXIT END;
			INC(count);
			IF (bytes[count-1] = 0AX) OR (count = LEN(bytes)) THEN EXIT END
		END;
		IF (count = LEN(bytes)) & (bytes[count-1] # 0AX) THEN
			(* line too long: skip the rest of it, the caller gets an empty line *)
			REPEAT result := A.ReadFile(input, S.ADR(bytes[0]), 1, read, NIL)
			UNTIL (result = 0) OR (read = 0) OR (bytes[0] = 0AX);
			bytes[0] := 0AX; count := 1
		END;
		result := A.MultiByteToWideChar(utf8, 0, S.ADR(bytes), count, S.ADR(text), LEN(text)-1);
		IF result < 0 THEN result := 0 END; text[result] := 0X
	END ReadLn;

	(* --- хук Poller: WSAPoll, одноразовая регистрация --- *)

	PROCEDURE ToEvents (revents: INTEGER): SET;
		VAR s: SET;
	BEGIN
		s := {};
		IF revents MOD 65536 DIV 256 MOD 4 # 0 THEN INCL(s, 1) END;	(* POLLRDNORM, POLLRDBAND *)
		IF ODD(revents DIV 10H) THEN INCL(s, 2) END;	(* POLLWRNORM *)
		IF ODD(revents) OR ODD(revents DIV 4) THEN INCL(s, 3) END;	(* POLLERR, POLLNVAL *)
		IF ODD(revents DIV 2) THEN INCL(s, 4) END;	(* POLLHUP *)
		RETURN s
	END ToEvents;

	PROCEDURE (h: PollHook) Add (fd: INTEGER; events: SET; w: Poller.Waiter);
		VAR i: INTEGER;
	BEGIN
		IF w.slot # 0 THEN h.Remove(w) END;
		IF (fd < 0) OR ((freeHead = 0) & (nEntries >= maxEntries)) THEN w.Ready(events); RETURN END;
		IF freeHead # 0 THEN i := freeHead - 1; freeHead := entries[i].next
		ELSE i := nEntries; INC(nEntries) END;
		entries[i].fd := fd; entries[i].events := events; entries[i].w := w; entries[i].next := 0;
		w.slot := i + 1
	END Add;

	PROCEDURE Unlink (i: INTEGER);
	BEGIN
		entries[i].w := NIL; entries[i].fd := -1;
		entries[i].next := freeHead; freeHead := i + 1
	END Unlink;

	PROCEDURE (h: PollHook) Remove (w: Poller.Waiter);
	BEGIN
		IF w.slot # 0 THEN Unlink(w.slot - 1); w.slot := 0 END
	END Remove;

	PROCEDURE StdinReady (): BOOLEAN;
		VAR avail, got, left, r: INTEGER;
	BEGIN
		IF stdinEof THEN RETURN FALSE END;
		IF inType = fileTypePipe THEN
			IF A.PeekNamedPipe(input, 0, 0, got, avail, left) = 0 THEN stdinEof := TRUE; RETURN TRUE END;
			RETURN avail > 0
		ELSIF inType = fileTypeChar THEN
			RETURN N.WaitForSingleObject(input, 0) = N.WAIT_OBJECT_0
		ELSE RETURN TRUE END	(* файл: ReadLn сам увидит конец *)
	END StdinReady;

	PROCEDURE PollOnce (ms: INTEGER): INTEGER;
		(* один опрос сокетов реестра не дольше ms; готовые записи снимаются в readyW, возвращает их число *)
		VAR i, n, r, nr, rev: INTEGER; ev: SET;
	BEGIN
		n := 0;
		FOR i := 0 TO nEntries - 1 DO
			IF entries[i].w # NIL THEN
				pfds[n].fd := entries[i].fd; pfds[n].revents := 0; pfds[n].events := 0;
				IF 1 IN entries[i].events THEN pfds[n].events := SHORT(pfds[n].events + K.POLLIN) END;
				IF 2 IN entries[i].events THEN pfds[n].events := SHORT(pfds[n].events + K.POLLOUT) END;
				pidx[n] := i; INC(n)
			END
		END;
		IF n = 0 THEN
			IF ms > 0 THEN N.Sleep(ms) END;
			RETURN 0
		END;
		r := K.WSAPoll(S.ADR(pfds[0]), n, ms);
		nr := 0;
		IF r > 0 THEN
			FOR i := 0 TO n - 1 DO
				rev := pfds[i].revents;
				IF rev # 0 THEN
					ev := ToEvents(rev);
					IF (ev * entries[pidx[i]].events # {}) OR (ev * {3, 4} # {}) THEN
						readyW[nr] := entries[pidx[i]].w; readyEv[nr] := ev; INC(nr);
						entries[pidx[i]].w.slot := 0;	(* запись свободна: Add/Remove из чужого Ready не освободит её второй раз (ADR 0184) *)
						Unlink(pidx[i])
					END
				END
			END
		END;
		RETURN nr
	END PollOnce;

	PROCEDURE (h: PollHook) Wait (timeout: LONGINT; console: BOOLEAN): BOOLEAN;
		VAR left, slice, nr, i: INTEGER; stdin: BOOLEAN; w: Poller.Waiter; ev: SET;
	BEGIN
		left := SHORT(timeout); IF left < 0 THEN left := 0 END;
		stdin := FALSE; nr := 0;
		IF ~console OR stdinEof THEN
			nr := PollOnce(left)
		ELSE
			LOOP
				stdin := StdinReady();
				IF stdin THEN nr := PollOnce(0); EXIT END;
				slice := MIN(left, sliceMs);
				nr := PollOnce(slice);
				DEC(left, slice);
				IF (nr > 0) OR (left <= 0) THEN stdin := StdinReady(); EXIT END
			END
		END;
		(* Ready может зарегистрироваться снова: список уже вынут из таблицы *)
		i := 0;
		WHILE i < nr DO
			w := readyW[i]; ev := readyEv[i]; readyW[i] := NIL;
			w.slot := 0; INC(i);
			w.Ready(ev)
		END;
		RETURN stdin
	END Wait;

	PROCEDURE (c: Cons) WaitInput (timeout: LONGINT): BOOLEAN;
	BEGIN
		RETURN Poller.WaitConsole(timeout)
	END WaitInput;

	PROCEDURE Init;
		VAR hook: PollHook; wd: K.WSAData; r: INTEGER;
	BEGIN
		input := A.GetStdHandle(-10); output := A.GetStdHandle(-11);
		inType := A.GetFileType(input);
		(* Окно консоли показывает байты в своей кодовой странице; для канала и файла
		   вызов ничего не меняет. Прежняя страница OEM теряла кириллицу. *)
		IF A.SetConsoleOutputCP(utf8) = 0 THEN END; IF A.SetConsoleCP(utf8) = 0 THEN END;
		r := K.WSAStartup(K.version, wd);	(* повторный вызов другими модулями допустим: счётчик *)
		nEntries := 0; freeHead := 0; stdinEof := FALSE;
		NEW(hook); Poller.SetHook(hook);
		NEW(cons); Console.SetConsole(cons)
	END Init;
BEGIN
	Kernel.PinMod("WinConsole", "WinConsole: Console.SetConsole");
	Init
END WinConsole.

MODULE WinConsole;
	IMPORT Kernel, S := SYSTEM, Console, A := WinApi;
	TYPE Cons = POINTER TO RECORD (Console.Console) END;
	CONST utf8 = 65001;	(* CP_UTF8: тот же вид вывода, что у консоли Linux *)
	VAR cons: Cons; input, output: S.ADDRESS;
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
BEGIN
	Kernel.PinMod("WinConsole", "WinConsole: Console.SetConsole");
	input := A.GetStdHandle(-10); output := A.GetStdHandle(-11);
	(* Окно консоли показывает байты в своей кодовой странице; для канала и файла
	   вызов ничего не меняет. Прежняя страница OEM теряла кириллицу. *)
	IF A.SetConsoleOutputCP(utf8) = 0 THEN END; IF A.SetConsoleCP(utf8) = 0 THEN END;
	NEW(cons); Console.SetConsole(cons)
END WinConsole.

MODULE DevModMap;
(** Карта загруженных модулей для отладки отладчиком ОС (gdb): модули BlackBox грузятся из .ocf в память
	процесса, у ядра-исполняемого файла нет их символов, поэтому адрес кода в gdb сам по себе ничего не говорит.

	DevModMap.Print печатает в консоль построчно, в виде, который читают человек и tools/gdb/bb.py:
	  bbmap 1 <разрядность>
	  modlist <адрес переменной Kernel.modList> — в статически собранном ядре он один и тот же при каждом запуске
	  layout next=<смещение> code=... csize=... data=... dsize=... refs=... name=... — раскладка записи модуля
	  module <имя> rec=<адрес записи> code=<начало>..<конец> data=<начало>..<конец> refs=<адрес>
	Процедуры внутри модуля (ссылки на исходник) читает уже gdb-скрипт: bb-where. Руководство —
	docs/debugging-gdb.md. *)

	IMPORT SYSTEM, Kernel, Console;

	PROCEDURE Num (x: LONGINT);
	(* Десятичное число без выделений. *)
		VAR b: ARRAY 24 OF CHAR; i: INTEGER; neg: BOOLEAN;
	BEGIN
		neg := x < 0; IF neg THEN x := -x END;
		i := 23; b[i] := 0X;
		REPEAT DEC(i); b[i] := CHR(ORD("0") + SHORT(x MOD 10)); x := x DIV 10 UNTIL x = 0;
		IF neg THEN DEC(i); b[i] := "-" END;
		WHILE b[i] # 0X DO Console.WriteChar(b[i]); INC(i) END
	END Num;

	PROCEDURE Hex (a: SYSTEM.ADDRESS);
	(* Шестнадцатеричный адрес без знака: 0x + 16 цифр на amd64, 8 на i386. *)
		VAR b: ARRAY 20 OF CHAR; i, n, d: INTEGER; x: LONGINT;
	BEGIN
		x := a;
		IF (SIZE(SYSTEM.ADDRESS) = 4) & (x < 0) THEN x := x + 4294967296 END;
		n := 2 * SIZE(SYSTEM.ADDRESS);
		b[n] := 0X;
		FOR i := n - 1 TO 0 BY -1 DO
			d := SHORT(x MOD 16); x := x DIV 16;
			IF d < 10 THEN b[i] := CHR(ORD("0") + d) ELSE b[i] := CHR(ORD("a") + d - 10) END
		END;
		Console.WriteStr("0x"); i := 0;
		WHILE b[i] # 0X DO Console.WriteChar(b[i]); INC(i) END
	END Hex;

	PROCEDURE Field (IN name: ARRAY OF CHAR; off: SYSTEM.ADDRESS);
		VAR x: LONGINT;
	BEGIN
		x := off;
		Console.WriteChar(" "); Console.WriteStr(name); Console.WriteChar("="); Num(x)
	END Field;

	PROCEDURE Print*;
		VAR m: Kernel.Module; n: Kernel.Name; base: SYSTEM.ADDRESS; a: SYSTEM.ADDRESS;
	BEGIN
		Console.WriteStr("bbmap 1 "); Num(8 * SIZE(SYSTEM.ADDRESS)); Console.WriteLn;
		m := Kernel.modList;
		IF m = NIL THEN Console.WriteStr("modlist empty"); Console.WriteLn; RETURN END;
		base := SYSTEM.ADR(m.next);
		Console.WriteStr("modlist "); Hex(SYSTEM.ADR(Kernel.modList)); Console.WriteLn;
		Console.WriteStr("layout");
		Field("next", SYSTEM.ADR(m.next) - base); Field("refcnt", SYSTEM.ADR(m.refcnt) - base);
		Field("csize", SYSTEM.ADR(m.csize) - base); Field("dsize", SYSTEM.ADR(m.dsize) - base);
		Field("code", SYSTEM.ADR(m.code) - base); Field("data", SYSTEM.ADR(m.data) - base);
		Field("refs", SYSTEM.ADR(m.refs) - base); Field("name", SYSTEM.ADR(m.name) - base);
		Console.WriteLn;
		WHILE m # NIL DO
			Kernel.GetModName(m, n);
			Console.WriteStr("module "); Console.WriteStr(n$);
			Console.WriteStr(" rec="); Hex(SYSTEM.ADR(m.next));
			a := m.code;
			Console.WriteStr(" code="); Hex(a); Console.WriteStr(".."); Hex(a + m.csize);
			a := m.data;
			Console.WriteStr(" data="); Hex(a); Console.WriteStr(".."); Hex(a + m.dsize);
			a := m.refs;
			Console.WriteStr(" refs="); Hex(a);
			IF m.refcnt < 0 THEN Console.WriteStr(" unloaded") END;
			Console.WriteLn;
			m := m.next
		END
	END Print;

END DevModMap.

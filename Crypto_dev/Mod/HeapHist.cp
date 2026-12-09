MODULE Crypto_devHeapHist;
(** Гистограмма кучи по типам блоков (ядро active, amd64): сколько блоков и байт у каждого типа записи
	и массива. Инструмент замеров памяти: после сборки мусора показывает, из чего состоит простаивающее
	соединение. Команда Show. Раскладка блока и шаг — как в DevHeapSpy. *)

	IMPORT S := SYSTEM, Kernel, Console, Strings;

	CONST max = 2000;

	TYPE
		Block = POINTER TO RECORD [untagged]
			tag: Kernel.Type; size: INTEGER; pad: INTEGER; actual: LONGINT; first: LONGINT
		END;
		Cluster = POINTER TO RECORD [untagged] size: INTEGER; next: Cluster END;
		AnyRef = POINTER TO RECORD [untagged] p: ANYPTR END;

	VAR
		names: ARRAY max OF ARRAY 64 OF CHAR;
		cnt, bytes: ARRAY max OF LONGINT;
		used: INTEGER;

	PROCEDURE Append (VAR s: ARRAY OF CHAR; IN t: ARRAY OF CHAR);
		VAR i, j: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO INC(i) END;
		j := 0; WHILE (t[j] # 0X) & (i < LEN(s) - 1) DO s[i] := t[j]; INC(i); INC(j) END;
		s[i] := 0X
	END Append;

	PROCEDURE LastOf (b: Block): LONGINT;
		VAR ap: AnyRef;
	BEGIN
		ap := S.VAL(AnyRef, S.ADR(b.size)); RETURN S.VAL(LONGINT, ap.p)
	END LastOf;

	PROCEDURE Next (b: Block): Block;
		VAR size: INTEGER; stride: LONGINT; tag: Kernel.Type;
	BEGIN
		tag := S.VAL(Kernel.Type, S.VAL(LONGINT, b.tag) DIV 4 * 4);
		size := tag.size;
		IF ODD(S.VAL(LONGINT, b.tag) DIV 2) THEN INC(size, SHORT(LastOf(b) - S.ADR(b.size))) END;
		stride := (size + 23) DIV 16 * 16;
		IF stride < 32 THEN stride := 32 END;
		RETURN S.VAL(Block, S.VAL(LONGINT, b) + stride)
	END Next;

	PROCEDURE TypeName (t: Kernel.Type; OUT s: ARRAY OF CHAR);
		VAR modName, name: Kernel.Name; f: INTEGER;
	BEGIN
		IF S.VAL(LONGINT, t) DIV 256 = 0 THEN s := "?"; RETURN END;
		f := 16 + t.id MOD 4;
		IF (t.id DIV 256 # 0) & (t.mod.refcnt >= 0) THEN
			Kernel.GetModName(t.mod, modName); s := modName$; Append(s, ".");
			Kernel.GetTypeName(t, name); Append(s, name$)
		ELSE s := "RECORD" END
	END TypeName;

	PROCEDURE Add (IN s: ARRAY OF CHAR; n: LONGINT);
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < used) & (names[i] # s) DO INC(i) END;
		IF i = used THEN
			IF used = max THEN i := max - 1 ELSE names[i] := s$; INC(used) END
		END;
		INC(cnt[i]); INC(bytes[i], n)
	END Add;

	PROCEDURE Show*;
		VAR cl: Cluster; blk, nx: Block; end: LONGINT; tag: Kernel.Type; nm: ARRAY 64 OF CHAR;
			i, k, top: INTEGER; st: ARRAY 24 OF CHAR; total: LONGINT;
	BEGIN
		Kernel.Collect; Kernel.Collect; Kernel.Collect;
		used := 0; FOR i := 0 TO max - 1 DO cnt[i] := 0; bytes[i] := 0 END; total := 0;
		cl := S.VAL(Cluster, Kernel.Root());
		WHILE cl # NIL DO
			blk := S.VAL(Block, S.VAL(LONGINT, cl) + 24);
			end := S.VAL(LONGINT, blk) + (cl.size - 24) DIV 16 * 16;
			WHILE S.VAL(LONGINT, blk) < end DO
				nx := Next(blk);
				IF S.VAL(LONGINT, blk.tag) # S.ADR(blk.size) THEN	(* не свободный *)
					IF ODD(S.VAL(LONGINT, blk.tag) DIV 2) THEN
						tag := S.VAL(Kernel.Type, S.VAL(LONGINT, blk.tag) DIV 4 * 4);
						IF (tag.mod.name = "Kernel") & (tag.fields.num = 1) THEN tag := tag.fields.obj[0].struct END;
						TypeName(tag, nm); Append(nm, "[");
						Strings.IntToString(SHORT(S.VAL(LONGINT, nx) - S.VAL(LONGINT, blk)), st); Append(nm, st); Append(nm, "]")
					ELSE
						tag := S.VAL(Kernel.Type, S.VAL(LONGINT, blk.tag) DIV 4 * 4);
						TypeName(tag, nm)
					END;
					Add(nm, S.VAL(LONGINT, nx) - S.VAL(LONGINT, blk));
					INC(total, S.VAL(LONGINT, nx) - S.VAL(LONGINT, blk))
				END;
				blk := nx
			END;
			cl := cl.next
		END;
		Strings.IntToString(SHORT(total), st); Console.WriteStr("всего занято, байт: "); Console.WriteStr(st); Console.WriteLn;
		FOR k := 1 TO 40 DO	(* 40 крупнейших по байтам *)
			top := -1;
			FOR i := 0 TO used - 1 DO IF (bytes[i] > 0) & ((top < 0) OR (bytes[i] > bytes[top])) THEN top := i END END;
			IF top >= 0 THEN
			Strings.IntToString(SHORT(bytes[top]), st); Console.WriteStr(st); Console.WriteStr("  ");
			Strings.IntToString(SHORT(cnt[top]), st); Console.WriteStr(st); Console.WriteStr("  ");
			Console.WriteStr(names[top]$); Console.WriteLn;
			bytes[top] := 0
			END
		END;
		Console.WriteStr("OK hist"); Console.WriteLn
	END Show;
END Crypto_devHeapHist.

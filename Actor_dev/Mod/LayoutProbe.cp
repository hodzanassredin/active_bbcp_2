MODULE Actor_devLayoutProbe;
(** Опыт: раскладка записей без указателей на i386 и amd64. Команда Do
	печатает одной строкой на запись размер и смещения полей, порядок
	байтов значений и поля из описателя типа (Kernel.Type). Формат строк
	не зависит от платформы: два вывода сравниваются diff'ом.

	Записи с префиксом R и P — те же, переписанные по правилу «поле
	размером 8 и больше стоит на смещении, кратном 8, размер записи с
	таким полем кратен 8». Не тест Unit, в tools/tests.txt не входит. *)

	IMPORT SYSTEM, Kernel, Console, Strings;

	TYPE
		SByte = RECORD f: BYTE END;
		SBool = RECORD f: BOOLEAN END;
		SSChar = RECORD f: SHORTCHAR END;
		SChar = RECORD f: CHAR END;
		SSInt = RECORD f: SHORTINT END;
		SInt = RECORD f: INTEGER END;
		SLong = RECORD f: LONGINT END;
		SSReal = RECORD f: SHORTREAL END;
		SReal = RECORD f: REAL END;
		SSet = RECORD f: SET END;
		B2 = RECORD a, b: BYTE END;
		B3 = RECORD a, b, c: BYTE END;

		All = RECORD
			by: BYTE; bo: BOOLEAN; sc: SHORTCHAR; ch: CHAR; si: SHORTINT; i: INTEGER;
			l: LONGINT; sr: SHORTREAL; r: REAL; s: SET
		END;
		ByteLong = RECORD b: BYTE; l: LONGINT END;
		IntLong = RECORD i: INTEGER; l: LONGINT END;
		IntReal = RECORD i: INTEGER; x: REAL END;
		Bcbi = RECORD a: BYTE; c: CHAR; b: BYTE; i: INTEGER END;
		LongByte = RECORD l: LONGINT; b: BYTE END;
		Arr3Int = RECORD a: ARRAY 3 OF BYTE; i: INTEGER END;
		ByteArr3 = RECORD b: BYTE; a: ARRAY 3 OF BYTE; i: INTEGER END;
		Arr5Ch = RECORD a: ARRAY 5 OF CHAR END;
		ByteArr5Ch = RECORD b: BYTE; a: ARRAY 5 OF CHAR; c: BYTE END;
		ByteArr7 = RECORD b: BYTE; a: ARRAY 7 OF BYTE; c: BYTE END;
		ByteArr8 = RECORD b: BYTE; a: ARRAY 8 OF BYTE; c: BYTE END;

		Tiny = RECORD x: BYTE; y: CHAR END;
		Inner = RECORD i: INTEGER; b: BYTE END;
		Pair = RECORD a, b: INTEGER END;
		Outer = RECORD b: BYTE; in: Inner; c: BYTE END;
		OuterPair = RECORD i: INTEGER; p: Pair; j: INTEGER END;
		OuterLB = RECORD i: INTEGER; in: LongByte; j: INTEGER END;
		ArrRec = RECORD b: BYTE; a: ARRAY 3 OF Tiny; c: BYTE END;

		Base = EXTENSIBLE RECORD i: INTEGER; b: BYTE END;
		Ext = RECORD (Base) l: LONGINT END;
		BaseL = EXTENSIBLE RECORD l: LONGINT; b: BYTE END;
		ExtL = RECORD (BaseL) i: INTEGER END;
		Base1 = EXTENSIBLE RECORD b: BYTE END;
		Ext1 = RECORD (Base1) c: BYTE END;
		Ext1L = RECORD (Base1) l: LONGINT END;

		UByteLong = RECORD [untagged] b: BYTE; l: LONGINT END;
		UIntReal = RECORD [untagged] i: INTEGER; x: REAL END;
		ULongByte = RECORD [untagged] l: LONGINT; b: BYTE END;
		UByteArr8 = RECORD [untagged] b: BYTE; a: ARRAY 8 OF BYTE; c: BYTE END;
		UBcbi = RECORD [untagged] a: BYTE; c: CHAR; b: BYTE; i: INTEGER END;
		UOuterPair = RECORD [untagged] i: INTEGER; p: Pair; j: INTEGER END;

		Empty = RECORD END;
		EmptyAbs = ABSTRACT RECORD END;
		Msg = RECORD (EmptyAbs) b: BYTE; l: LONGINT END;
		State = RECORD (EmptyAbs) n: INTEGER; x: REAL; done: BOOLEAN END;

		(* те же записи по правилу *)
		RAll = RECORD
			l: LONGINT; r: REAL; i: INTEGER; sr: SHORTREAL; s: SET; p4: INTEGER;
			ch: CHAR; si: SHORTINT; by: BYTE; bo: BOOLEAN; sc: SHORTCHAR; p1: BYTE
		END;
		RByteLong = RECORD l: LONGINT; b: BYTE; p1: BYTE; p2: SHORTINT; p4: INTEGER END;
		PByteLong = RECORD b: BYTE; p1: BYTE; p2: SHORTINT; p4: INTEGER; l: LONGINT END;
		RIntLong = RECORD i: INTEGER; p4: INTEGER; l: LONGINT END;
		RIntReal = RECORD x: REAL; i: INTEGER; p4: INTEGER END;
		RByteArr5Ch = RECORD a: ARRAY 5 OF CHAR; b: BYTE; c: BYTE; p4: INTEGER END;
		RByteArr8 = RECORD a: ARRAY 8 OF BYTE; b: BYTE; c: BYTE; p2: SHORTINT; p4: INTEGER END;
		ROuterPair = RECORD p: Pair; i: INTEGER; j: INTEGER END;
		RLongByte = RECORD l: LONGINT; b: BYTE; p1: BYTE; p2: SHORTINT; p4: INTEGER END;
		ROuterLB = RECORD in: RLongByte; i: INTEGER; j: INTEGER END;
		RArrRec = RECORD a: ARRAY 3 OF Tiny; b: BYTE; c: BYTE; p2: SHORTINT END;
		RBaseL = EXTENSIBLE RECORD l: LONGINT; b: BYTE; p1: BYTE; p2: SHORTINT; p4: INTEGER END;
		RExtL = RECORD (RBaseL) i: INTEGER; q4: INTEGER END;
		RBase1 = EXTENSIBLE RECORD b: BYTE; p1: BYTE; p2: SHORTINT; p4: INTEGER END;
		RExt1L = RECORD (RBase1) l: LONGINT END;
		RMsg = RECORD (EmptyAbs) l: LONGINT; b: BYTE; p1: BYTE; p2: SHORTINT; p4: INTEGER END;
		RState = RECORD (EmptyAbs) x: REAL; n: INTEGER; done: BOOLEAN; p1: BYTE; p2: SHORTINT END;

		(* описатель типа: скрытые, только для чтения и экспортированные поля *)
		Vis* = RECORD
			hid: BYTE; ro-: LONGINT; ex*: INTEGER; arr: ARRAY 3 OF Tiny; in: Inner; sr: SHORTREAL
		END;

	VAR
		sByte: SByte; sBool: SBool; sSChar: SSChar; sChar: SChar; sSInt: SSInt; sInt: SInt;
		sLong: SLong; sSReal: SSReal; sReal: SReal; sSet: SSet; b2: B2; b3: B3;
		all: All; byteLong: ByteLong; intLong: IntLong; intReal: IntReal; bcbi: Bcbi;
		longByte: LongByte; arr3Int: Arr3Int; byteArr3: ByteArr3; arr5Ch: Arr5Ch;
		byteArr5Ch: ByteArr5Ch; byteArr7: ByteArr7; byteArr8: ByteArr8;
		tiny: Tiny; inner: Inner; pair: Pair; outer: Outer; outerPair: OuterPair; outerLB: OuterLB;
		arrRec: ArrRec;
		base: Base; ext: Ext; baseL: BaseL; extL: ExtL; base1: Base1; ext1: Ext1; ext1L: Ext1L;
		uByteLong: UByteLong; uIntReal: UIntReal; uLongByte: ULongByte; uByteArr8: UByteArr8;
		uBcbi: UBcbi; uOuterPair: UOuterPair;
		empty: Empty; msg: Msg; state: State;
		rAll: RAll; rByteLong: RByteLong; pByteLong: PByteLong; rIntLong: RIntLong;
		rIntReal: RIntReal; rByteArr5Ch: RByteArr5Ch; rByteArr8: RByteArr8; rOuterPair: ROuterPair;
		rLongByte: RLongByte; rOuterLB: ROuterLB; rArrRec: RArrRec; rBaseL: RBaseL; rExtL: RExtL;
		rBase1: RBase1; rExt1L: RExt1L; rMsg: RMsg; rState: RState;
		vis: Vis;
		aLongByte: ARRAY 4 OF LongByte; aInner: ARRAY 4 OF Inner; aTiny: ARRAY 4 OF Tiny;
		aRLongByte: ARRAY 4 OF RLongByte; aMsg: ARRAY 4 OF Msg; aB3: ARRAY 4 OF B3;

	PROCEDURE W (IN s: ARRAY OF CHAR);
	BEGIN
		Console.WriteStr(s)
	END W;

	PROCEDURE N (x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); W(s)
	END N;

	(* начало строки записи: имя и размер *)
	PROCEDURE H (IN name: ARRAY OF CHAR; size: LONGINT);
	BEGIN
		W(name); W(" size="); N(size)
	END H;

	(* поле: имя и смещение *)
	PROCEDURE F (IN name: ARRAY OF CHAR; offs: LONGINT);
	BEGIN
		W(" "); W(name); W("@"); N(offs)
	END F;

	PROCEDURE E;
	BEGIN
		Console.WriteLn
	END E;

	PROCEDURE Hex (x: INTEGER);
	BEGIN
		IF x < 10 THEN Console.WriteChar(CHR(ORD("0") + x))
		ELSE Console.WriteChar(CHR(ORD("A") + x - 10))
		END
	END Hex;

	(* байты значения в порядке возрастания адресов *)
	PROCEDURE Bytes (IN name: ARRAY OF CHAR; adr: SYSTEM.ADDRESS; n: INTEGER);
		VAR i: INTEGER; b: BYTE;
	BEGIN
		W(name); W(" bytes=");
		FOR i := 0 TO n - 1 DO
			SYSTEM.GET(adr + i, b);
			Hex(b MOD 256 DIV 16); Hex(b MOD 16);
			IF i < n - 1 THEN W(" ") END
		END;
		E
	END Bytes;

	PROCEDURE Sizes;
	BEGIN
		W("SIZES BYTE="); N(SIZE(BYTE)); W(" BOOLEAN="); N(SIZE(BOOLEAN));
		W(" SHORTCHAR="); N(SIZE(SHORTCHAR)); W(" CHAR="); N(SIZE(CHAR));
		W(" SHORTINT="); N(SIZE(SHORTINT)); W(" INTEGER="); N(SIZE(INTEGER));
		W(" LONGINT="); N(SIZE(LONGINT)); W(" SHORTREAL="); N(SIZE(SHORTREAL));
		W(" REAL="); N(SIZE(REAL)); W(" SET="); N(SIZE(SET)); E
	END Sizes;

	PROCEDURE Scalars;
	BEGIN
		H("SByte", SIZE(SByte)); F("f", SYSTEM.ADR(sByte.f) - SYSTEM.ADR(sByte)); E;
		H("SBool", SIZE(SBool)); F("f", SYSTEM.ADR(sBool.f) - SYSTEM.ADR(sBool)); E;
		H("SSChar", SIZE(SSChar)); F("f", SYSTEM.ADR(sSChar.f) - SYSTEM.ADR(sSChar)); E;
		H("SChar", SIZE(SChar)); F("f", SYSTEM.ADR(sChar.f) - SYSTEM.ADR(sChar)); E;
		H("SSInt", SIZE(SSInt)); F("f", SYSTEM.ADR(sSInt.f) - SYSTEM.ADR(sSInt)); E;
		H("SInt", SIZE(SInt)); F("f", SYSTEM.ADR(sInt.f) - SYSTEM.ADR(sInt)); E;
		H("SLong", SIZE(SLong)); F("f", SYSTEM.ADR(sLong.f) - SYSTEM.ADR(sLong)); E;
		H("SSReal", SIZE(SSReal)); F("f", SYSTEM.ADR(sSReal.f) - SYSTEM.ADR(sSReal)); E;
		H("SReal", SIZE(SReal)); F("f", SYSTEM.ADR(sReal.f) - SYSTEM.ADR(sReal)); E;
		H("SSet", SIZE(SSet)); F("f", SYSTEM.ADR(sSet.f) - SYSTEM.ADR(sSet)); E;
		H("B2", SIZE(B2)); F("a", SYSTEM.ADR(b2.a) - SYSTEM.ADR(b2));
		F("b", SYSTEM.ADR(b2.b) - SYSTEM.ADR(b2)); E;
		H("B3", SIZE(B3)); F("a", SYSTEM.ADR(b3.a) - SYSTEM.ADR(b3));
		F("b", SYSTEM.ADR(b3.b) - SYSTEM.ADR(b3)); F("c", SYSTEM.ADR(b3.c) - SYSTEM.ADR(b3)); E;
		H("All", SIZE(All));
		F("by", SYSTEM.ADR(all.by) - SYSTEM.ADR(all)); F("bo", SYSTEM.ADR(all.bo) - SYSTEM.ADR(all));
		F("sc", SYSTEM.ADR(all.sc) - SYSTEM.ADR(all)); F("ch", SYSTEM.ADR(all.ch) - SYSTEM.ADR(all));
		F("si", SYSTEM.ADR(all.si) - SYSTEM.ADR(all)); F("i", SYSTEM.ADR(all.i) - SYSTEM.ADR(all));
		F("l", SYSTEM.ADR(all.l) - SYSTEM.ADR(all)); F("sr", SYSTEM.ADR(all.sr) - SYSTEM.ADR(all));
		F("r", SYSTEM.ADR(all.r) - SYSTEM.ADR(all)); F("s", SYSTEM.ADR(all.s) - SYSTEM.ADR(all)); E
	END Scalars;

	PROCEDURE Mixed;
	BEGIN
		H("ByteLong", SIZE(ByteLong)); F("b", SYSTEM.ADR(byteLong.b) - SYSTEM.ADR(byteLong));
		F("l", SYSTEM.ADR(byteLong.l) - SYSTEM.ADR(byteLong)); E;
		H("IntLong", SIZE(IntLong)); F("i", SYSTEM.ADR(intLong.i) - SYSTEM.ADR(intLong));
		F("l", SYSTEM.ADR(intLong.l) - SYSTEM.ADR(intLong)); E;
		H("IntReal", SIZE(IntReal)); F("i", SYSTEM.ADR(intReal.i) - SYSTEM.ADR(intReal));
		F("x", SYSTEM.ADR(intReal.x) - SYSTEM.ADR(intReal)); E;
		H("Bcbi", SIZE(Bcbi)); F("a", SYSTEM.ADR(bcbi.a) - SYSTEM.ADR(bcbi));
		F("c", SYSTEM.ADR(bcbi.c) - SYSTEM.ADR(bcbi)); F("b", SYSTEM.ADR(bcbi.b) - SYSTEM.ADR(bcbi));
		F("i", SYSTEM.ADR(bcbi.i) - SYSTEM.ADR(bcbi)); E;
		H("LongByte", SIZE(LongByte)); F("l", SYSTEM.ADR(longByte.l) - SYSTEM.ADR(longByte));
		F("b", SYSTEM.ADR(longByte.b) - SYSTEM.ADR(longByte)); E
	END Mixed;

	PROCEDURE Arrays;
	BEGIN
		H("Arr3Int", SIZE(Arr3Int)); F("a", SYSTEM.ADR(arr3Int.a) - SYSTEM.ADR(arr3Int));
		F("i", SYSTEM.ADR(arr3Int.i) - SYSTEM.ADR(arr3Int)); E;
		H("ByteArr3", SIZE(ByteArr3)); F("b", SYSTEM.ADR(byteArr3.b) - SYSTEM.ADR(byteArr3));
		F("a", SYSTEM.ADR(byteArr3.a) - SYSTEM.ADR(byteArr3));
		F("i", SYSTEM.ADR(byteArr3.i) - SYSTEM.ADR(byteArr3)); E;
		H("Arr5Ch", SIZE(Arr5Ch)); F("a", SYSTEM.ADR(arr5Ch.a) - SYSTEM.ADR(arr5Ch)); E;
		H("ByteArr5Ch", SIZE(ByteArr5Ch)); F("b", SYSTEM.ADR(byteArr5Ch.b) - SYSTEM.ADR(byteArr5Ch));
		F("a", SYSTEM.ADR(byteArr5Ch.a) - SYSTEM.ADR(byteArr5Ch));
		F("c", SYSTEM.ADR(byteArr5Ch.c) - SYSTEM.ADR(byteArr5Ch)); E;
		H("ByteArr7", SIZE(ByteArr7)); F("b", SYSTEM.ADR(byteArr7.b) - SYSTEM.ADR(byteArr7));
		F("a", SYSTEM.ADR(byteArr7.a) - SYSTEM.ADR(byteArr7));
		F("c", SYSTEM.ADR(byteArr7.c) - SYSTEM.ADR(byteArr7)); E;
		H("ByteArr8", SIZE(ByteArr8)); F("b", SYSTEM.ADR(byteArr8.b) - SYSTEM.ADR(byteArr8));
		F("a", SYSTEM.ADR(byteArr8.a) - SYSTEM.ADR(byteArr8));
		F("c", SYSTEM.ADR(byteArr8.c) - SYSTEM.ADR(byteArr8)); E
	END Arrays;

	PROCEDURE Nested;
	BEGIN
		H("Tiny", SIZE(Tiny)); F("x", SYSTEM.ADR(tiny.x) - SYSTEM.ADR(tiny));
		F("y", SYSTEM.ADR(tiny.y) - SYSTEM.ADR(tiny)); E;
		H("Inner", SIZE(Inner)); F("i", SYSTEM.ADR(inner.i) - SYSTEM.ADR(inner));
		F("b", SYSTEM.ADR(inner.b) - SYSTEM.ADR(inner)); E;
		H("Pair", SIZE(Pair)); F("a", SYSTEM.ADR(pair.a) - SYSTEM.ADR(pair));
		F("b", SYSTEM.ADR(pair.b) - SYSTEM.ADR(pair)); E;
		H("Outer", SIZE(Outer)); F("b", SYSTEM.ADR(outer.b) - SYSTEM.ADR(outer));
		F("in", SYSTEM.ADR(outer.in) - SYSTEM.ADR(outer));
		F("in.b", SYSTEM.ADR(outer.in.b) - SYSTEM.ADR(outer));
		F("c", SYSTEM.ADR(outer.c) - SYSTEM.ADR(outer)); E;
		H("OuterPair", SIZE(OuterPair)); F("i", SYSTEM.ADR(outerPair.i) - SYSTEM.ADR(outerPair));
		F("p", SYSTEM.ADR(outerPair.p) - SYSTEM.ADR(outerPair));
		F("j", SYSTEM.ADR(outerPair.j) - SYSTEM.ADR(outerPair)); E;
		H("OuterLB", SIZE(OuterLB)); F("i", SYSTEM.ADR(outerLB.i) - SYSTEM.ADR(outerLB));
		F("in", SYSTEM.ADR(outerLB.in) - SYSTEM.ADR(outerLB));
		F("in.b", SYSTEM.ADR(outerLB.in.b) - SYSTEM.ADR(outerLB));
		F("j", SYSTEM.ADR(outerLB.j) - SYSTEM.ADR(outerLB)); E;
		H("ArrRec", SIZE(ArrRec)); F("b", SYSTEM.ADR(arrRec.b) - SYSTEM.ADR(arrRec));
		F("a", SYSTEM.ADR(arrRec.a) - SYSTEM.ADR(arrRec));
		F("a[1]", SYSTEM.ADR(arrRec.a[1]) - SYSTEM.ADR(arrRec));
		F("a[2].y", SYSTEM.ADR(arrRec.a[2].y) - SYSTEM.ADR(arrRec));
		F("c", SYSTEM.ADR(arrRec.c) - SYSTEM.ADR(arrRec)); E
	END Nested;

	PROCEDURE Extensions;
	BEGIN
		H("Base", SIZE(Base)); F("i", SYSTEM.ADR(base.i) - SYSTEM.ADR(base));
		F("b", SYSTEM.ADR(base.b) - SYSTEM.ADR(base)); E;
		H("Ext(Base)", SIZE(Ext)); F("i", SYSTEM.ADR(ext.i) - SYSTEM.ADR(ext));
		F("b", SYSTEM.ADR(ext.b) - SYSTEM.ADR(ext)); F("l", SYSTEM.ADR(ext.l) - SYSTEM.ADR(ext)); E;
		H("BaseL", SIZE(BaseL)); F("l", SYSTEM.ADR(baseL.l) - SYSTEM.ADR(baseL));
		F("b", SYSTEM.ADR(baseL.b) - SYSTEM.ADR(baseL)); E;
		H("ExtL(BaseL)", SIZE(ExtL)); F("l", SYSTEM.ADR(extL.l) - SYSTEM.ADR(extL));
		F("b", SYSTEM.ADR(extL.b) - SYSTEM.ADR(extL)); F("i", SYSTEM.ADR(extL.i) - SYSTEM.ADR(extL)); E;
		H("Base1", SIZE(Base1)); F("b", SYSTEM.ADR(base1.b) - SYSTEM.ADR(base1)); E;
		H("Ext1(Base1)", SIZE(Ext1)); F("b", SYSTEM.ADR(ext1.b) - SYSTEM.ADR(ext1));
		F("c", SYSTEM.ADR(ext1.c) - SYSTEM.ADR(ext1)); E;
		H("Ext1L(Base1)", SIZE(Ext1L)); F("b", SYSTEM.ADR(ext1L.b) - SYSTEM.ADR(ext1L));
		F("l", SYSTEM.ADR(ext1L.l) - SYSTEM.ADR(ext1L)); E;
		H("Empty", SIZE(Empty)); E;
		H("EmptyAbs", SIZE(EmptyAbs)); E;
		H("Msg(EmptyAbs)", SIZE(Msg)); F("b", SYSTEM.ADR(msg.b) - SYSTEM.ADR(msg));
		F("l", SYSTEM.ADR(msg.l) - SYSTEM.ADR(msg)); E;
		H("State(EmptyAbs)", SIZE(State)); F("n", SYSTEM.ADR(state.n) - SYSTEM.ADR(state));
		F("x", SYSTEM.ADR(state.x) - SYSTEM.ADR(state));
		F("done", SYSTEM.ADR(state.done) - SYSTEM.ADR(state)); E
	END Extensions;

	PROCEDURE Untagged;
	BEGIN
		H("UByteLong", SIZE(UByteLong)); F("b", SYSTEM.ADR(uByteLong.b) - SYSTEM.ADR(uByteLong));
		F("l", SYSTEM.ADR(uByteLong.l) - SYSTEM.ADR(uByteLong)); E;
		H("UIntReal", SIZE(UIntReal)); F("i", SYSTEM.ADR(uIntReal.i) - SYSTEM.ADR(uIntReal));
		F("x", SYSTEM.ADR(uIntReal.x) - SYSTEM.ADR(uIntReal)); E;
		H("ULongByte", SIZE(ULongByte)); F("l", SYSTEM.ADR(uLongByte.l) - SYSTEM.ADR(uLongByte));
		F("b", SYSTEM.ADR(uLongByte.b) - SYSTEM.ADR(uLongByte)); E;
		H("UByteArr8", SIZE(UByteArr8)); F("b", SYSTEM.ADR(uByteArr8.b) - SYSTEM.ADR(uByteArr8));
		F("a", SYSTEM.ADR(uByteArr8.a) - SYSTEM.ADR(uByteArr8));
		F("c", SYSTEM.ADR(uByteArr8.c) - SYSTEM.ADR(uByteArr8)); E;
		H("UBcbi", SIZE(UBcbi)); F("a", SYSTEM.ADR(uBcbi.a) - SYSTEM.ADR(uBcbi));
		F("c", SYSTEM.ADR(uBcbi.c) - SYSTEM.ADR(uBcbi)); F("b", SYSTEM.ADR(uBcbi.b) - SYSTEM.ADR(uBcbi));
		F("i", SYSTEM.ADR(uBcbi.i) - SYSTEM.ADR(uBcbi)); E;
		H("UOuterPair", SIZE(UOuterPair)); F("i", SYSTEM.ADR(uOuterPair.i) - SYSTEM.ADR(uOuterPair));
		F("p", SYSTEM.ADR(uOuterPair.p) - SYSTEM.ADR(uOuterPair));
		F("j", SYSTEM.ADR(uOuterPair.j) - SYSTEM.ADR(uOuterPair)); E
	END Untagged;

	PROCEDURE Steps;
	BEGIN
		W("STEP LongByte="); N(SYSTEM.ADR(aLongByte[1]) - SYSTEM.ADR(aLongByte[0]));
		W(" Inner="); N(SYSTEM.ADR(aInner[1]) - SYSTEM.ADR(aInner[0]));
		W(" Tiny="); N(SYSTEM.ADR(aTiny[1]) - SYSTEM.ADR(aTiny[0]));
		W(" B3="); N(SYSTEM.ADR(aB3[1]) - SYSTEM.ADR(aB3[0]));
		W(" Msg="); N(SYSTEM.ADR(aMsg[1]) - SYSTEM.ADR(aMsg[0]));
		W(" RLongByte="); N(SYSTEM.ADR(aRLongByte[1]) - SYSTEM.ADR(aRLongByte[0]));
		W(" total4LongByte="); N(SYSTEM.ADR(aLongByte[3]) + SIZE(LongByte) - SYSTEM.ADR(aLongByte[0]));
		W(" total4RLongByte="); N(SYSTEM.ADR(aRLongByte[3]) + SIZE(RLongByte) - SYSTEM.ADR(aRLongByte[0])); E
	END Steps;

	PROCEDURE ByRule;
	BEGIN
		H("RAll", SIZE(RAll));
		F("l", SYSTEM.ADR(rAll.l) - SYSTEM.ADR(rAll)); F("r", SYSTEM.ADR(rAll.r) - SYSTEM.ADR(rAll));
		F("i", SYSTEM.ADR(rAll.i) - SYSTEM.ADR(rAll)); F("sr", SYSTEM.ADR(rAll.sr) - SYSTEM.ADR(rAll));
		F("s", SYSTEM.ADR(rAll.s) - SYSTEM.ADR(rAll)); F("p4", SYSTEM.ADR(rAll.p4) - SYSTEM.ADR(rAll));
		F("ch", SYSTEM.ADR(rAll.ch) - SYSTEM.ADR(rAll)); F("si", SYSTEM.ADR(rAll.si) - SYSTEM.ADR(rAll));
		F("by", SYSTEM.ADR(rAll.by) - SYSTEM.ADR(rAll)); F("bo", SYSTEM.ADR(rAll.bo) - SYSTEM.ADR(rAll));
		F("sc", SYSTEM.ADR(rAll.sc) - SYSTEM.ADR(rAll)); F("p1", SYSTEM.ADR(rAll.p1) - SYSTEM.ADR(rAll)); E;
		H("RByteLong", SIZE(RByteLong)); F("l", SYSTEM.ADR(rByteLong.l) - SYSTEM.ADR(rByteLong));
		F("b", SYSTEM.ADR(rByteLong.b) - SYSTEM.ADR(rByteLong));
		F("p4", SYSTEM.ADR(rByteLong.p4) - SYSTEM.ADR(rByteLong)); E;
		H("PByteLong", SIZE(PByteLong)); F("b", SYSTEM.ADR(pByteLong.b) - SYSTEM.ADR(pByteLong));
		F("p4", SYSTEM.ADR(pByteLong.p4) - SYSTEM.ADR(pByteLong));
		F("l", SYSTEM.ADR(pByteLong.l) - SYSTEM.ADR(pByteLong)); E;
		H("RIntLong", SIZE(RIntLong)); F("i", SYSTEM.ADR(rIntLong.i) - SYSTEM.ADR(rIntLong));
		F("l", SYSTEM.ADR(rIntLong.l) - SYSTEM.ADR(rIntLong)); E;
		H("RIntReal", SIZE(RIntReal)); F("x", SYSTEM.ADR(rIntReal.x) - SYSTEM.ADR(rIntReal));
		F("i", SYSTEM.ADR(rIntReal.i) - SYSTEM.ADR(rIntReal)); E;
		H("RLongByte", SIZE(RLongByte)); F("l", SYSTEM.ADR(rLongByte.l) - SYSTEM.ADR(rLongByte));
		F("b", SYSTEM.ADR(rLongByte.b) - SYSTEM.ADR(rLongByte)); E;
		H("RByteArr5Ch", SIZE(RByteArr5Ch)); F("a", SYSTEM.ADR(rByteArr5Ch.a) - SYSTEM.ADR(rByteArr5Ch));
		F("b", SYSTEM.ADR(rByteArr5Ch.b) - SYSTEM.ADR(rByteArr5Ch));
		F("c", SYSTEM.ADR(rByteArr5Ch.c) - SYSTEM.ADR(rByteArr5Ch)); E;
		H("RByteArr8", SIZE(RByteArr8)); F("a", SYSTEM.ADR(rByteArr8.a) - SYSTEM.ADR(rByteArr8));
		F("b", SYSTEM.ADR(rByteArr8.b) - SYSTEM.ADR(rByteArr8));
		F("c", SYSTEM.ADR(rByteArr8.c) - SYSTEM.ADR(rByteArr8)); E;
		H("ROuterPair", SIZE(ROuterPair)); F("p", SYSTEM.ADR(rOuterPair.p) - SYSTEM.ADR(rOuterPair));
		F("i", SYSTEM.ADR(rOuterPair.i) - SYSTEM.ADR(rOuterPair));
		F("j", SYSTEM.ADR(rOuterPair.j) - SYSTEM.ADR(rOuterPair)); E;
		H("ROuterLB", SIZE(ROuterLB)); F("in", SYSTEM.ADR(rOuterLB.in) - SYSTEM.ADR(rOuterLB));
		F("in.b", SYSTEM.ADR(rOuterLB.in.b) - SYSTEM.ADR(rOuterLB));
		F("i", SYSTEM.ADR(rOuterLB.i) - SYSTEM.ADR(rOuterLB));
		F("j", SYSTEM.ADR(rOuterLB.j) - SYSTEM.ADR(rOuterLB)); E;
		H("RArrRec", SIZE(RArrRec)); F("a", SYSTEM.ADR(rArrRec.a) - SYSTEM.ADR(rArrRec));
		F("a[2].y", SYSTEM.ADR(rArrRec.a[2].y) - SYSTEM.ADR(rArrRec));
		F("b", SYSTEM.ADR(rArrRec.b) - SYSTEM.ADR(rArrRec));
		F("c", SYSTEM.ADR(rArrRec.c) - SYSTEM.ADR(rArrRec)); E;
		H("RBaseL", SIZE(RBaseL)); F("l", SYSTEM.ADR(rBaseL.l) - SYSTEM.ADR(rBaseL));
		F("b", SYSTEM.ADR(rBaseL.b) - SYSTEM.ADR(rBaseL)); E;
		H("RExtL(RBaseL)", SIZE(RExtL)); F("l", SYSTEM.ADR(rExtL.l) - SYSTEM.ADR(rExtL));
		F("b", SYSTEM.ADR(rExtL.b) - SYSTEM.ADR(rExtL)); F("i", SYSTEM.ADR(rExtL.i) - SYSTEM.ADR(rExtL)); E;
		H("RBase1", SIZE(RBase1)); F("b", SYSTEM.ADR(rBase1.b) - SYSTEM.ADR(rBase1)); E;
		H("RExt1L(RBase1)", SIZE(RExt1L)); F("b", SYSTEM.ADR(rExt1L.b) - SYSTEM.ADR(rExt1L));
		F("l", SYSTEM.ADR(rExt1L.l) - SYSTEM.ADR(rExt1L)); E;
		H("RMsg(EmptyAbs)", SIZE(RMsg)); F("l", SYSTEM.ADR(rMsg.l) - SYSTEM.ADR(rMsg));
		F("b", SYSTEM.ADR(rMsg.b) - SYSTEM.ADR(rMsg)); E;
		H("RState(EmptyAbs)", SIZE(RState)); F("x", SYSTEM.ADR(rState.x) - SYSTEM.ADR(rState));
		F("n", SYSTEM.ADR(rState.n) - SYSTEM.ADR(rState));
		F("done", SYSTEM.ADR(rState.done) - SYSTEM.ADR(rState)); E
	END ByRule;

	PROCEDURE Values;
		VAR i: INTEGER; l: LONGINT; x: REAL; sr: SHORTREAL; ch: CHAR; si: SHORTINT;
			t, f: BOOLEAN; s: SET; str: ARRAY 3 OF CHAR;
	BEGIN
		i := 01020304H; Bytes("INTEGER 01020304H", SYSTEM.ADR(i), 4);
		i := -2; Bytes("INTEGER -2", SYSTEM.ADR(i), 4);
		l := 0102030405060708L; Bytes("LONGINT 0102030405060708H", SYSTEM.ADR(l), 8);
		l := -2; Bytes("LONGINT -2", SYSTEM.ADR(l), 8);
		si := 0102H; Bytes("SHORTINT 0102H", SYSTEM.ADR(si), 2);
		x := 1.0; Bytes("REAL 1.0", SYSTEM.ADR(x), 8);
		x := -2.5; Bytes("REAL -2.5", SYSTEM.ADR(x), 8);
		x := 0.1; Bytes("REAL 0.1", SYSTEM.ADR(x), 8);
		sr := 1.0; Bytes("SHORTREAL 1.0", SYSTEM.ADR(sr), 4);
		ch := 0416X; Bytes("CHAR 0416X", SYSTEM.ADR(ch), 2);
		str := "AB"; Bytes("ARRAY 3 OF CHAR 'AB'", SYSTEM.ADR(str), 6);
		t := TRUE; f := FALSE;
		Bytes("BOOLEAN TRUE", SYSTEM.ADR(t), 1); Bytes("BOOLEAN FALSE", SYSTEM.ADR(f), 1);
		s := {}; Bytes("SET {}", SYSTEM.ADR(s), 4);
		s := {0}; Bytes("SET {0}", SYSTEM.ADR(s), 4);
		s := {0, 9, 31}; Bytes("SET {0,9,31}", SYSTEM.ADR(s), 4);
		s := {1 .. 30}; Bytes("SET {1..30}", SYSTEM.ADR(s), 4)
	END Values;

	(* ---------- описатель типа ---------- *)

	(* размер поля по описателю; -1 — указатель или процедура (не переносимо) *)
	PROCEDURE StructSize (t: Kernel.Type): INTEGER;
		VAR id, n: INTEGER;
	BEGIN
		IF SYSTEM.VAL(SYSTEM.ADDRESS, t) DIV 256 = 0 THEN
			id := SHORT(SYSTEM.VAL(SYSTEM.ADDRESS, t));
			CASE id OF
			| 1, 2, 4: RETURN 1	(* BOOLEAN, SHORTCHAR, BYTE *)
			| 3, 5: RETURN 2	(* CHAR, SHORTINT *)
			| 6, 7, 9: RETURN 4	(* INTEGER, SHORTREAL, SET *)
			| 8, 10: RETURN 8	(* REAL, LONGINT *)
			ELSE RETURN -1
			END
		ELSIF t.id MOD 4 = 1 THEN RETURN t.size	(* запись *)
		ELSIF t.id MOD 4 = 2 THEN	(* массив: size — число элементов *)
			n := StructSize(t.base[0]);
			IF n < 0 THEN RETURN -1 ELSE RETURN t.size * n END
		ELSE RETURN -1
		END
	END StructSize;

	PROCEDURE StructName (t: Kernel.Type);
	BEGIN
		IF SYSTEM.VAL(SYSTEM.ADDRESS, t) DIV 256 = 0 THEN
			W("basic"); N(SYSTEM.VAL(SYSTEM.ADDRESS, t))
		ELSIF t.id MOD 4 = 1 THEN W("rec"); N(t.size)
		ELSIF t.id MOD 4 = 2 THEN W("arr"); N(t.size); W("*"); StructName(t.base[0])
		ELSIF t.id MOD 4 = 3 THEN W("ptr")
		ELSE W("proc")
		END
	END StructName;

	PROCEDURE FieldName (t: Kernel.Type; id: INTEGER);
		VAR i: INTEGER;
	BEGIN
		i := id DIV 256;
		WHILE t.mod.names[i] # 0X DO Console.WriteChar(t.mod.names[i]); INC(i) END
	END FieldName;

	(* Раскладка типа, посчитанная по описателю правилами компилятора
		(DevCPV486.GTypeSize при wide = 4, DevCPVamd64.GTypeSize при wide = 8):
		размер, выравнивание и отпечаток (смещения и размеры всех полей,
		включая вложенные записи). ok = FALSE — есть указатель или процедура. *)
	PROCEDURE ^ CalcRec (t: Kernel.Type; wide: INTEGER; VAR size, align, fp: INTEGER; VAR ok: BOOLEAN);

	PROCEDURE CalcStruct (t: Kernel.Type; wide: INTEGER; VAR size, fp: INTEGER; VAR ok: BOOLEAN);
		VAR align, efp, esize: INTEGER;
	BEGIN
		IF SYSTEM.VAL(SYSTEM.ADDRESS, t) DIV 256 = 0 THEN
			size := StructSize(t); fp := SHORT(SYSTEM.VAL(SYSTEM.ADDRESS, t));
			IF size < 0 THEN ok := FALSE; size := 0 END
		ELSIF t.id MOD 4 = 1 THEN CalcRec(t, wide, size, align, fp, ok)
		ELSIF t.id MOD 4 = 2 THEN
			CalcStruct(t.base[0], wide, esize, efp, ok);
			size := t.size * esize; fp := (efp * 31 + t.size) MOD 1000003
		ELSE ok := FALSE; size := 0; fp := 0
		END
	END CalcStruct;

	PROCEDURE CalcRec (t: Kernel.Type; wide: INTEGER; VAR size, align, fp: INTEGER; VAR ok: BOOLEAN);
		VAR lev, i, offs, fsize, falign, ffp: INTEGER;
	BEGIN
		lev := t.id DIV 16 MOD 16;
		IF lev > 0 THEN CalcRec(t.base[lev - 1], wide, offs, align, fp, ok)
		ELSE offs := 0; align := 1; fp := 7
		END;
		FOR i := 0 TO t.fields.num - 1 DO
			CalcStruct(t.fields.obj[i].struct, wide, fsize, ffp, ok);
			IF fsize >= 8 THEN falign := wide
			ELSIF fsize >= 4 THEN falign := 4
			ELSIF fsize >= 2 THEN falign := 2
			ELSE falign := 1
			END;
			INC(offs, (-offs) MOD falign);
			fp := ((fp * 31 + offs) MOD 1000003 * 31 + ffp) MOD 1000003;
			INC(offs, fsize);
			IF falign > align THEN align := falign END
		END;
		IF align < 4 THEN align := 4 END;
		IF offs > 2 THEN INC(offs, (-offs) MOD align) END;
		size := offs; fp := (fp * 31 + size) MOD 1000003
	END CalcRec;

	(* Все поля записи по описателю (от базового типа к расширению), затем
		строка PORT: раскладка, посчитанная по описателю для обеих платформ.
		Строка PORT не зависит от платформы, на которой идёт опыт. *)
	PROCEDURE Desc (IN name: ARRAY OF CHAR; IN r: ANYREC);
		VAR t, b: Kernel.Type; lev, k, i: INTEGER; id, offs: INTEGER; st: Kernel.Type;
			s32, a32, f32, s64, a64, f64: INTEGER; ok: BOOLEAN;
	BEGIN
		t := Kernel.TypeOf(r); lev := t.id DIV 16 MOD 16;
		W("DESC "); W(name); W(" size="); N(t.size);
		FOR k := 0 TO lev DO
			b := t.base[k];
			FOR i := 0 TO b.fields.num - 1 DO
				id := b.fields.obj[i].id; offs := b.fields.obj[i].offs; st := b.fields.obj[i].struct;
				W(" "); FieldName(b, id); W("@"); N(offs);
				W(":"); StructName(st); W("/v"); N(id DIV 16 MOD 16)
			END
		END;
		E;
		ok := TRUE;
		CalcRec(t, 4, s32, a32, f32, ok); CalcRec(t, 8, s64, a64, f64, ok);
		W("PORT "); W(name); W(" i386="); N(s32); W("/"); N(f32);
		W(" amd64="); N(s64); W("/"); N(f64);
		IF ok & (s32 = s64) & (f32 = f64) THEN W(" portable=yes") ELSE W(" portable=NO") END;
		(* модель сверяется с настоящим размером на платформе опыта *)
		IF (SIZE(SYSTEM.ADDRESS) = 4) & (t.size = s32) OR (SIZE(SYSTEM.ADDRESS) = 8) & (t.size = s64) THEN
			W(" model=ok")
		ELSE W(" model=MISMATCH")
		END;
		E
	END Desc;

	PROCEDURE Descs;
	BEGIN
		Desc("Vis", vis); Desc("All", all); Desc("ByteLong", byteLong); Desc("IntLong", intLong);
		Desc("IntReal", intReal); Desc("Bcbi", bcbi); Desc("LongByte", longByte);
		Desc("ByteArr5Ch", byteArr5Ch); Desc("ByteArr7", byteArr7); Desc("ByteArr8", byteArr8);
		Desc("Outer", outer); Desc("OuterPair", outerPair); Desc("OuterLB", outerLB);
		Desc("ArrRec", arrRec); Desc("Ext", ext); Desc("ExtL", extL); Desc("Ext1", ext1);
		Desc("Ext1L", ext1L); Desc("Empty", empty); Desc("Msg", msg); Desc("State", state);
		Desc("RAll", rAll); Desc("RByteLong", rByteLong); Desc("PByteLong", pByteLong);
		Desc("RIntLong", rIntLong); Desc("RIntReal", rIntReal); Desc("RLongByte", rLongByte);
		Desc("RByteArr5Ch", rByteArr5Ch); Desc("RByteArr8", rByteArr8);
		Desc("ROuterPair", rOuterPair); Desc("ROuterLB", rOuterLB); Desc("RArrRec", rArrRec);
		Desc("RExtL", rExtL); Desc("RExt1L", rExt1L); Desc("RMsg", rMsg); Desc("RState", rState)
	END Descs;

	PROCEDURE Do*;
	BEGIN
		W("== sizes"); E; Sizes;
		W("== scalars"); E; Scalars;
		W("== mixed"); E; Mixed;
		W("== arrays"); E; Arrays;
		W("== nested"); E; Nested;
		W("== extensions"); E; Extensions;
		W("== untagged"); E; Untagged;
		W("== steps"); E; Steps;
		W("== by rule"); E; ByRule;
		W("== values"); E; Values;
		W("== descriptors"); E; Descs
	END Do;

END Actor_devLayoutProbe.

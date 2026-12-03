MODULE CryptoGcm;

	(* IMPLEMENTED BY Shelin Anton, PURPOSE GCM mode for block ciphers https://csrc.nist.rip/groups/ST/toolkit/BCM/documents/proposedmodes/gcm/gcm-spec.pdf*)

	

	IMPORT SYSTEM, U := CryptoUtils, StdLog, Ciphers := CryptoCiphers, AES := CryptoAES, Ni := CryptoAesNi;

	TYPE
		FieldElement = ARRAY 4 OF SET;

		GcmMode* = POINTER TO RECORD
			cipher: Ciphers.Cipher;
			H(*authKey*), J0(*iv*) : FieldElement;
			tbl: POINTER TO ARRAY OF FieldElement;	(* 16 строк i·H для 4-битных i (метод Шоупа); только когда нет AES-NI *)
			tblH: FieldElement; haveTbl: BOOLEAN;
			useNi: BOOLEAN;	(* AES-NI и PCLMULQDQ: состояния ниже заполнены под текущие H и ключ *)
			cst: POINTER TO ARRAY OF SHORTCHAR;	(* раундовые ключи 0, маска 240, единица 256, счётчик 272, раунды 288, байты 292 *)
			gst: POINTER TO ARRAY OF SHORTCHAR	(* H 0, y 16, маска 32, байты 48 *)
		END;

	VAR
		R: FieldElement;
		last4: ARRAY 16 OF SET; i: INTEGER;	(* поправка при сдвиге на 4 бита: старшие 16 бит первого слова *)

	CONST
		DECRYPTION_FAIL = 1;
		DECRYPTION_SUCCESS = 0;

	PROCEDURE XorBytes (IN a, b: ARRAY OF SHORTCHAR; aOfs, bOfs, resOfs, len: INTEGER; OUT res: ARRAY OF SHORTCHAR);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO len - 1 DO
			res[resOfs + i] := SHORT(CHR(ORD(BITS(ORD(a[aOfs + i])) / BITS(ORD(b[bOfs + i])))))
		END
	END XorBytes;

	PROCEDURE IsBitSet (a: FieldElement; n: INTEGER): BOOLEAN;
	BEGIN
		(*n := 127 - n; *)
		RETURN (31 - (n MOD 32)) IN a[n DIV 32]
	END IsBitSet;

	PROCEDURE Add (a, b: FieldElement; VAR res: FieldElement);
	BEGIN
		res[0] := a[0] / b[0];
		res[1] := a[1] / b[1];
		res[2] := a[2] / b[2];
		res[3] := a[3] / b[3]
	END Add;

	PROCEDURE ShiftRight (a: FieldElement; OUT res: FieldElement);
	BEGIN
		res[0] := SYSTEM.LSH(a[0],  - 1);
		res[1] := SYSTEM.LSH(a[1],  - 1);
		res[2] := SYSTEM.LSH(a[2],  - 1);
		res[3] := SYSTEM.LSH(a[3],  - 1);

		IF 0 IN a[0] THEN res[1] := res[1] + {31}; END;
		IF 0 IN a[1] THEN res[2] := res[2] + {31}; END;
		IF 0 IN a[2] THEN res[3] := res[3] + {31}; END;
	END ShiftRight;

	PROCEDURE MulP (a: FieldElement; OUT res: FieldElement);
	BEGIN
		ShiftRight(a, res);
		IF IsBitSet(a, 127) THEN
			(*StdLog.String("do xor R");StdLog.Ln; *)
			Add(res, R, res)
		END;
	END MulP;

	PROCEDURE Zero (OUT res: FieldElement);
	BEGIN
		res[0] := {};
		res[1] := {};
		res[2] := {};
		res[3] := {}
	END Zero;

	PROCEDURE Copy (a: FieldElement; OUT res: FieldElement);
	BEGIN
		res[0] := a[0];
		res[1] := a[1];
		res[2] := a[2];
		res[3] := a[3]
	END Copy;

	PROCEDURE FromBytes (IN buf: ARRAY OF SHORTCHAR; ofs: INTEGER; OUT res: FieldElement);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 3 DO
			res[i] := U.SetFromBufferBE(buf, ofs + 4 * i)
		END;
	END FromBytes;

	PROCEDURE FromInteger (i: INTEGER; OUT res: FieldElement);
	BEGIN
		res[0] := BITS(i);
		res[1] := {};
		res[2] := {};
		res[3] := {}
	END FromInteger;

	PROCEDURE ToBytes (IN f: FieldElement; VAR buf: ARRAY OF SHORTCHAR; ofs: INTEGER);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 3 DO
			U.SetToBufferBE(f[i], buf, ofs + 4 * i)
		END;
	END ToBytes;

	PROCEDURE PrintFEHex (fe: FieldElement);
		VAR bytes: ARRAY 16 OF SHORTCHAR;
	BEGIN
		ToBytes(fe, bytes, 0);
		U.PrintHex(bytes, 0, 16)
	END PrintFEHex;

	PROCEDURE Mul (x, y: FieldElement; OUT z: FieldElement);
		VAR i: INTEGER; v: FieldElement;
	BEGIN
		Zero(z);
		Copy(y, v);
		(*StdLog.String("x bits = ");
		FOR i := 0 TO 127 DO
		IF IsBitSet(x, i) THEN StdLog.Int(1) ELSE StdLog.Int(0) END;
		END;
		StdLog.Ln; *)
		FOR i := 0 TO 127 DO
			(*IF i < 5 THEN StdLog.String("i="); StdLog.Int(i); StdLog.Ln; END;*)
			IF IsBitSet(x, i) THEN

				Add(z, v, z);
				(*IF i < 5 THEN StdLog.String("do xor="); PrintFEHex(z); StdLog.Ln; END;*)
			END;
			MulP(v, v);
		END;
	END Mul;


	PROCEDURE (g: GcmMode) SetupNi (): BOOLEAN, NEW;
		(* состояние AES-NI под ключ шифра g.cipher; FALSE — шифр не AES, остаёмся на Паскале *)
		VAR rk: ARRAY 240 OF SHORTCHAR; rounds, i: INTEGER;
	BEGIN
		IF ~(g.cipher IS AES.Cipher) THEN RETURN FALSE END;
		g.cipher(AES.Cipher).RoundKeys(rk, rounds);
		IF g.cst = NIL THEN NEW(g.cst, 304); NEW(g.gst, 64) END;
		FOR i := 0 TO 239 DO g.cst[i] := rk[i] END;
		FOR i := 240 TO 303 DO g.cst[i] := 0X END;
		FOR i := 0 TO 11 DO g.cst[240 + i] := SHORT(CHR(i)) END;
		FOR i := 0 TO 3 DO g.cst[252 + i] := SHORT(CHR(15 - i)) END;
		g.cst[268] := 1X;
		g.cst[288] := SHORT(CHR(rounds));
		FOR i := 0 TO 63 DO g.gst[i] := 0X END;
		ToBytes(g.H, g.gst, 0);
		FOR i := 0 TO 15 DO g.gst[32 + i] := SHORT(CHR(15 - i)) END;
		RETURN TRUE
	END SetupNi;

	PROCEDURE (g: GcmMode) BuildTable, NEW;
		(* tbl[i] = i·H: индекс 8 — x^0 (H), 4 — x^1, 2 — x^2, 1 — x^3; остальные — суммы *)
		VAR i, j: INTEGER;
	BEGIN
		IF g.tbl = NIL THEN NEW(g.tbl, 16) END;
		Zero(g.tbl[0]);
		Copy(g.H, g.tbl[8]);
		MulP(g.tbl[8], g.tbl[4]); MulP(g.tbl[4], g.tbl[2]); MulP(g.tbl[2], g.tbl[1]);
		i := 2;
		WHILE i < 16 DO
			FOR j := 1 TO i - 1 DO Add(g.tbl[i], g.tbl[j], g.tbl[i + j]) END;
			i := i * 2
		END;
		Copy(g.H, g.tblH); g.haveTbl := TRUE
	END BuildTable;

	PROCEDURE (g: GcmMode) MulH (VAR y: FieldElement), NEW;
		(* y := y·H по 4 бита за шаг, с последнего полубайта к первому *)
		VAR n, nib, rem: INTEGER; z0, z1, z2, z3: SET;
	BEGIN
		nib := ORD(y[3]) MOD 16;
		z0 := g.tbl[nib][0]; z1 := g.tbl[nib][1]; z2 := g.tbl[nib][2]; z3 := g.tbl[nib][3];
		FOR n := 30 TO 0 BY -1 DO
			rem := ORD(z3) MOD 16;
			z3 := SYSTEM.LSH(z3, -4) + SYSTEM.LSH(z2, 28);
			z2 := SYSTEM.LSH(z2, -4) + SYSTEM.LSH(z1, 28);
			z1 := SYSTEM.LSH(z1, -4) + SYSTEM.LSH(z0, 28);
			z0 := SYSTEM.LSH(z0, -4) / last4[rem];
			nib := ORD(SYSTEM.LSH(y[n DIV 8], -(7 - n MOD 8) * 4)) MOD 16;
			z0 := z0 / g.tbl[nib][0]; z1 := z1 / g.tbl[nib][1]; z2 := z2 / g.tbl[nib][2]; z3 := z3 / g.tbl[nib][3]
		END;
		y[0] := z0; y[1] := z1; y[2] := z2; y[3] := z3
	END MulH;

	PROCEDURE (g: GcmMode) GhashPart (VAR y: FieldElement; IN d: ARRAY OF SHORTCHAR; ofs, len: INTEGER), NEW;
		(* y := (y ^ блок)·H по блокам d[ofs, ofs+len); последний неполный блок дополняется нулями *)
		VAR i, k, nb: INTEGER; x: FieldElement; pad: ARRAY 16 OF SHORTCHAR;
	BEGIN
		i := 0;
		nb := len DIV 16 * 16;
		IF g.useNi & (nb > 0) THEN
			ToBytes(y, g.gst, 16);
			g.gst[48] := SHORT(CHR(nb MOD 256)); g.gst[49] := SHORT(CHR(nb DIV 256 MOD 256)); g.gst[50] := SHORT(CHR(nb DIV 65536 MOD 256)); g.gst[51] := 0X;
			Ni.GhRun(SYSTEM.ADR(g.gst[0]), SYSTEM.ADR(d[ofs]));
			FromBytes(g.gst, 16, y);
			i := nb
		END;
		WHILE i + 16 <= len DO
			FromBytes(d, ofs + i, x);
			y[0] := y[0] / x[0]; y[1] := y[1] / x[1]; y[2] := y[2] / x[2]; y[3] := y[3] / x[3];
			g.MulH(y);
			INC(i, 16)
		END;
		IF i < len THEN
			FOR k := 0 TO 15 DO pad[k] := 0X END;
			FOR k := 0 TO len - i - 1 DO pad[k] := d[ofs + i + k] END;
			IF g.useNi THEN
				ToBytes(y, g.gst, 16);
				g.gst[48] := 10X; g.gst[49] := 0X; g.gst[50] := 0X; g.gst[51] := 0X;
				Ni.GhRun(SYSTEM.ADR(g.gst[0]), SYSTEM.ADR(pad[0]));
				FromBytes(g.gst, 16, y)
			ELSE
				FromBytes(pad, 0, x);
				y[0] := y[0] / x[0]; y[1] := y[1] / x[1]; y[2] := y[2] / x[2]; y[3] := y[3] / x[3];
				g.MulH(y)
			END
		END
	END GhashPart;

	(** calculate the GMAC of ciphertext and AAD using an authentication subkey H *)
	PROCEDURE (g: GcmMode) GHASH (IN X: ARRAY OF SHORTCHAR; xLen: INTEGER; OUT res: ARRAY OF SHORTCHAR), NEW;
		VAR y: FieldElement;
	BEGIN
		ASSERT(xLen MOD 16 = 0);
		Zero(y);
		g.GhashPart(y, X, 0, xLen);
		ToBytes(y, res, 0)
	END GHASH;

	PROCEDURE INC_32 (a: FieldElement; VAR res: FieldElement);
	BEGIN
		res[0] := a[0];
		res[1] := a[1];
		res[2] := a[2];
		res[3] := BITS(ORD(a[3]) + 1);
	END INC_32;

	PROCEDURE Ceil (x, y: INTEGER): INTEGER;
		VAR res: INTEGER;
	BEGIN
		res := x DIV y;
		IF x MOD y # 0 THEN
			INC(res)
		END;
		RETURN res;
	END Ceil;

	PROCEDURE (g: GcmMode) EncryptBlock (VAR b: ARRAY OF SHORTCHAR), NEW;
		(* один блок: шифр режима, а если он отпущен (SetKey на AES-NI) — гаммой по состоянию AES-NI *)
		VAR zero: ARRAY 16 OF SHORTCHAR; i: INTEGER;
	BEGIN
		IF g.cipher # NIL THEN g.cipher.Encrypt(b, 0, 16); RETURN END;
		FOR i := 0 TO 15 DO g.cst[272 + i] := b[i]; zero[i] := 0X END;
		g.cst[292] := 10X; g.cst[293] := 0X; g.cst[294] := 0X; g.cst[295] := 0X;
		Ni.CtrRun(SYSTEM.ADR(g.cst[0]), SYSTEM.ADR(zero[0]), SYSTEM.ADR(b[0]))
	END EncryptBlock;

	PROCEDURE (g: GcmMode) GCTR (
	CB: FieldElement;
	IN X: ARRAY OF SHORTCHAR; xOfs, xLen: INTEGER;
	VAR Y: ARRAY OF SHORTCHAR; yOfs:INTEGER), NEW;
		VAR n, i, len, lastOfset, nb: INTEGER;
			tmp: ARRAY 16 OF SHORTCHAR;
	BEGIN
		(*StdLog.String('GCTR'); StdLog.Ln;*)

		IF xLen = 0 THEN

			RETURN;
		END;
		nb := xLen DIV 16 * 16;
		IF g.useNi & (nb > 0) THEN
			ToBytes(CB, g.cst, 272);
			g.cst[292] := SHORT(CHR(nb MOD 256)); g.cst[293] := SHORT(CHR(nb DIV 256 MOD 256)); g.cst[294] := SHORT(CHR(nb DIV 65536 MOD 256)); g.cst[295] := 0X;
			Ni.CtrRun(SYSTEM.ADR(g.cst[0]), SYSTEM.ADR(X[xOfs]), SYSTEM.ADR(Y[yOfs]));
			FromBytes(g.cst, 272, CB);
			INC(xOfs, nb); INC(yOfs, nb); DEC(xLen, nb);
			IF xLen = 0 THEN RETURN END
		END;

		n := xLen DIV 16;
		lastOfset := xLen MOD 16;
		IF lastOfset = 0 THEN DEC(n) END;
		(*StdLog.String('n='); StdLog.Int(n + 1); StdLog.Ln;*)
		FOR i := 0 TO n DO
			IF (i = n) & (lastOfset # 0) THEN
				len := lastOfset
			ELSE
				len := 16;
			END;
			(*StdLog.String('  X_i=');
			U.PrintHex(X, i * 16, len); StdLog.Ln;*)

			ToBytes(CB, tmp, 0);
			(*StdLog.String('  CB_i=');
			U.PrintHex(tmp, 0, 16); StdLog.Ln;*)
			g.EncryptBlock(tmp);
			(*StdLog.String('  AES=');
			U.PrintHex(tmp, 0, 16); StdLog.Ln;*)

			XorBytes(X, tmp, xOfs + i * 16, 0, yOfs + i * 16, len, Y);

			(*StdLog.String('  Y_i=');
			U.PrintHex(Y, yOfs + i * 16, len); StdLog.Ln;*)
			INC_32(CB, CB);

		END;

	END GCTR;



	PROCEDURE (g: GcmMode) Key (cipher: Ciphers.Cipher), NEW;
		(* ключ: H и состояния под него (AES-NI или таблица) *)
		VAR i: INTEGER; zero: ARRAY 16 OF SHORTCHAR;
	BEGIN
		g.cipher := cipher;

		FOR i := 0 TO(cipher.blockSize) - 1 DO
			zero[i] := 0X;
		END;

		g.cipher.Encrypt(zero, 0, 16);
		FromBytes(zero, 0, g.H);
		IF ~g.haveTbl OR (g.H[0] # g.tblH[0]) OR (g.H[1] # g.tblH[1]) OR (g.H[2] # g.tblH[2]) OR (g.H[3] # g.tblH[3]) THEN
			Copy(g.H, g.tblH); g.haveTbl := TRUE;	(* новый ключ: состояния и таблица строятся заново *)
			g.useNi := FALSE; g.tbl := NIL
		END;
		IF Ni.Use() THEN
			IF ~g.useNi THEN g.useNi := g.SetupNi() END
		ELSE
			g.useNi := FALSE
		END;
		IF ~g.useNi & (g.tbl = NIL) THEN g.BuildTable END
	END Key;

	PROCEDURE (g: GcmMode) SetKey* (cipher: Ciphers.Cipher), NEW;
	(** Ключ на всё время режима: дальше только Nonce на каждую запись. На AES-NI шифр не нужен (раундовые
		ключи в состоянии режима) и отпускается — килобайт на запись TLS-соединения; без AES-NI режим держит
		шифр сам. Вызывающий ключ шифра больше не меняет. *)
	BEGIN
		g.Key(cipher);
		IF g.useNi THEN g.cipher := NIL END
	END SetKey;

	PROCEDURE (g: GcmMode) Nonce* (nonce: ARRAY OF SHORTCHAR; nonceLen: INTEGER), NEW;
		VAR i, len_IV_bits, s, pos: INTEGER;
			J_0: ARRAY 16 OF SHORTCHAR;
			tmp: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		len_IV_bits := nonceLen * 8;
		IF len_IV_bits = 96 THEN
			FOR i := 0 TO nonceLen - 1 DO
				J_0[i] := nonce[i];
			END;
			J_0[i] := 0X; INC(i);
			J_0[i] := 0X; INC(i);
			J_0[i] := 0X; INC(i);
			J_0[i] := 1X; INC(i);
		ELSE
			s := 128 * Ceil(len_IV_bits, 128) - len_IV_bits;
			NEW(tmp, nonceLen + ((s + 64) DIV 8) + 8);
			pos := 0;
			FOR i := 0 TO nonceLen - 1 DO
				tmp[pos] := nonce[i];
				INC(pos);
			END;
			FOR i := 0 TO((s + 64) DIV 8) - 1 DO
				tmp[pos] := 0X;
				INC(pos);
			END;
			FOR i := 0 TO 3 DO
				tmp[pos] := 0X;
				INC(pos);
			END;

			U.IntToBufferBE(len_IV_bits, tmp, pos);
			INC(pos, 4);

			g.GHASH(tmp, pos, J_0);
		END;
		FromBytes(J_0, 0, g.J0);
		(*StdLog.String('J0=');
		PrintFEHex(g.J0); StdLog.Ln;*)
	END Nonce;

	PROCEDURE (g: GcmMode) Init* (cipher: Ciphers.Cipher; nonce: ARRAY OF SHORTCHAR; nonceLen: INTEGER), NEW;
	BEGIN
		g.Key(cipher);
		g.Nonce(nonce, nonceLen)
	END Init;
	
	
	
	PROCEDURE (g: GcmMode) GetTag (
	IN A, C: ARRAY OF SHORTCHAR;
	len_A, ofs_C, len_C, t: INTEGER; OUT T: ARRAY OF SHORTCHAR), NEW;
		VAR lens: ARRAY 16 OF SHORTCHAR; y: FieldElement;
			len_C_bits, len_A_bits, i, len_T: INTEGER;
			S: ARRAY 16 OF SHORTCHAR;
	BEGIN
		len_C_bits := len_C * 8;
		len_A_bits := len_A * 8;
		Zero(y);
		g.GhashPart(y, A, 0, len_A);
		g.GhashPart(y, C, ofs_C, len_C);
		FOR i := 0 TO 15 DO lens[i] := 0X END;
		U.IntToBufferBE(len_A_bits, lens, 4);
		U.IntToBufferBE(len_C_bits, lens, 12);
		g.GhashPart(y, lens, 0, 16);
		ToBytes(y, S, 0);
		g.GCTR(g.J0, S, 0, 16, T, 0);
		len_T := t DIV 8;
		(*StdLog.String('T: ');
		U.PrintHex(T, 0, len_T); StdLog.Ln;
		StdLog.String("END GetTag"); StdLog.Ln;*)
	END GetTag;

	PROCEDURE (g: GcmMode) Decrypt* (
			IN C, A, T: ARRAY OF SHORTCHAR;
			ofs_C, len_C, len_A, len_T: INTEGER;
			VAR P: ARRAY OF SHORTCHAR;ofs_P : INTEGER;
			OUT res: INTEGER), NEW;
		VAR T2: ARRAY 16 OF SHORTCHAR;
			i: INTEGER;
			J01: FieldElement;
	BEGIN
		res := DECRYPTION_SUCCESS;
		(*StdLog.String("Decrypt"); StdLog.Ln;*)
		g.GetTag(A, C, len_A, ofs_C, len_C, len_T, T2);
		(* Тег аутентификации — секрет: сравниваем без остановки на
		   первом различии. *)
		IF ~U.EqualBytesCT(T, T2, 0, 0, len_T DIV 8) THEN
			res := DECRYPTION_FAIL
		END;
		
		INC_32(g.J0, J01);

		g.GCTR(J01, C, ofs_C, len_C, P, ofs_P);
		(*StdLog.String('P=');
		U.PrintHex(P, ofs_P, len_C); StdLog.Ln;*)

	END Decrypt;



	PROCEDURE (g: GcmMode) Encrypt* (
			IN P, A: ARRAY OF SHORTCHAR;
			ofs_P, len_P, len_A: INTEGER;
			len_T: INTEGER;
			VAR C, T: ARRAY OF SHORTCHAR; ofs_C : INTEGER), NEW;
		VAR J01: FieldElement;


	BEGIN
		(*StdLog.String("Encrypt"); StdLog.Ln;
		StdLog.String('A=');
		U.PrintHex(A, 0, len_A); StdLog.Ln;*)
		INC_32(g.J0, J01);

		g.GCTR(J01, P, ofs_P, len_P, C, ofs_C);

		(*StdLog.String('C=');
		U.PrintHex(C, 0, len_P); StdLog.Ln;*)
		g.GetTag(A, C, len_A, ofs_C, len_P, len_T, T)
	END Encrypt;
	
	PROCEDURE aes_gcm_encrypt (
			IN P, K, IV, A: ARRAY OF SHORTCHAR;
			len_P, len_K, len_IV, len_A: INTEGER;
			t: INTEGER;
			OUT C, T: ARRAY OF SHORTCHAR);
		VAR g: GcmMode;c: Ciphers.Cipher;
	BEGIN
		c := Ciphers.NewCipher("CryptoAES");
		c.InitKey(K, len_K * 8);
		NEW(g);
		g.Init(c, IV, len_IV);
		g.Encrypt(P, A, 0, len_P, len_A, t, C, T, 0);
	END aes_gcm_encrypt;

	PROCEDURE aes_gcm_decrypt (
			IN C, K, IV, A, T: ARRAY OF SHORTCHAR;
			len_C, len_K, len_IV, len_A, len_T: INTEGER;
			OUT P: ARRAY OF SHORTCHAR; OUT res: INTEGER);
		VAR g: GcmMode;c: Ciphers.Cipher;

	BEGIN
		
		c := Ciphers.NewCipher("CryptoAES");
		c.InitKey(K, len_K * 8);
		NEW(g);
		g.Init(c, IV, len_IV);
		g.Decrypt(C, A, T, 0, len_C, len_A, len_T, P, 0, res);

	END aes_gcm_decrypt;

	PROCEDURE AssertEqBytes (x, y: ARRAY OF SHORTCHAR; count: INTEGER);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO count - 1 DO
			ASSERT(x[i] = y[i])
		END
	END AssertEqBytes;

	PROCEDURE TestTableMul* (): BOOLEAN;
		(* умножение на H по таблице против побитового Mul: 300 случайных пар *)
		VAR g: GcmMode; h, y, a, b: FieldElement; n, k: INTEGER; seed: INTEGER;
	BEGIN
		NEW(g); seed := 12345;
		FOR n := 0 TO 299 DO
			FOR k := 0 TO 3 DO
				seed := seed * 1103515245 + 12345; h[k] := BITS(seed);
				seed := seed * 1103515245 + 12345; y[k] := BITS(seed)
			END;
			g.H := h; g.BuildTable;
			Mul(y, h, a);
			Copy(y, b); g.MulH(b);
			FOR k := 0 TO 3 DO IF a[k] # b[k] THEN RETURN FALSE END END
		END;
		RETURN TRUE
	END TestTableMul;

	PROCEDURE Test*;
		VAR hex, expected_tag, iv, key, plaintext, plaintextDecrypted, associated_data, expected_ciphertext, ciphertext, auth_tag: ARRAY 257 OF SHORTCHAR;
			tag_length, res: INTEGER;
	BEGIN

		(* NIST Special Publication 800-38D *)
		StdLog.String("NIST test vector 1 "); StdLog.Ln;
		(* NIST test vector 1 *)
		hex := '11754cd72aec309bf52f7687212e8957'; (* 16 bytes 128 bits*)
		U.Hex2Bin(hex, 0, key, 0, 16);
		hex := '3c819d9a9bed087615030b65'; (* 12 bytes*)
		U.Hex2Bin(hex, 0, iv, 0, 12);

		U.Hex2Bin("", 0, plaintext, 0, 0);
		U.Hex2Bin("", 0, associated_data, 0, 0);
		U.Hex2Bin("", 0, expected_ciphertext, 0, 0);

		hex := '250327c674aaf477aef2675748cf6971'; (* 16 bytes 128 bits*)
		U.Hex2Bin(hex, 0, expected_tag, 0, 16);
		tag_length := 128;

		aes_gcm_encrypt(plaintext, key, iv, associated_data,
		0, 16, 12, 0, tag_length, ciphertext, auth_tag);


		AssertEqBytes(auth_tag, expected_tag, 16);




		StdLog.String("NIST test vector 2"); StdLog.Ln;
		(* NIST test vector 2 *)
		hex := "fe47fcce5fc32665d2ae399e4eec72ba"; (* 16 bytes 128 bits*)
		U.Hex2Bin(hex, 0, key, 0, LEN(hex$)DIV 2);
		StdLog.String("key"); StdLog.Int(LEN(hex$)DIV 2); StdLog.Ln;

		hex := '5adb9609dbaeb58cbd6e7275'; (* 12 bytes*)
		U.Hex2Bin(hex, 0, iv, 0, LEN(hex$) DIV 2);
		StdLog.String("iv"); StdLog.Int(LEN(hex$) DIV 2); StdLog.Ln;

		hex := '7c0e88c88899a779228465074797cd4c2e1498d259b54390b85e3eef1c02df60e743f1b840382c4bccaf' + 
		'3bafb4ca8429bea063';
		U.Hex2Bin(hex, 0, plaintext, 0, LEN(hex$) DIV 2);
		StdLog.String("plaintext"); StdLog.Int(LEN(hex$)DIV 2); StdLog.Ln;

		hex := "88319d6e1d3ffa5f987199166c8a9b56c2aeba5a";
		U.Hex2Bin(hex, 0, associated_data, 0, LEN(hex$) DIV 2);
		StdLog.String("associated_data"); StdLog.Int(LEN(hex$)DIV 2); StdLog.Ln;

		hex := '98f4826f05a265e6dd2be82db241c0fbbbf9ffb1c173aa83964b7cf5393043736365253ddb' + 
		'c5db8778371495da76d269e5db3e';
		U.Hex2Bin(hex, 0, expected_ciphertext, 0, LEN(hex$) DIV 2);
		StdLog.String("expected_ciphertext"); StdLog.Int(LEN(hex$)DIV 2); StdLog.Ln;


		hex := "291ef1982e4defedaa2249f898556b47"; (* 16 bytes*)
		U.Hex2Bin(hex, 0, expected_tag, 0, LEN(hex$) DIV 2);
		StdLog.String("expected_tag"); StdLog.Int(LEN(hex$)DIV 2); StdLog.Ln;
		tag_length := 128;

		aes_gcm_encrypt(plaintext, key, iv, associated_data,
		51, 16, 12, 20, tag_length, ciphertext, auth_tag);


		AssertEqBytes(ciphertext, expected_ciphertext, 51);
		AssertEqBytes(auth_tag, expected_tag, tag_length DIV 8);

		aes_gcm_decrypt(ciphertext, key, iv, associated_data, auth_tag, 51, 16, 12, 20, tag_length, plaintextDecrypted, res);
		ASSERT(res = 0);

		AssertEqBytes(plaintext, plaintextDecrypted, 51);

		StdLog.String("NIST test vector 3"); StdLog.Ln;
		(* NIST test vector 3 *)

		hex := "c7d9358af0fd737b118dbf4347fd252a"; (* 16 bytes 128 bits*)
		U.Hex2Bin(hex, 0, key, 0, LEN(hex$)DIV 2);
		StdLog.String("key"); StdLog.Int(LEN(hex$)DIV 2); StdLog.Ln;

		hex := 
		'83de9fa52280522b55290ebe3b067286' + 
		'd87690560179554153cb3341a04e15c5' + 
		'f35390602fa07e5b5f16dc38cf082b11' + 
		'ad6dd3fab8552d2bf8d9c8981bbfc5f3' + 
		'b57e5e3066e3df23f078fa25bce63d3d' + 
		'6f86ce9fbc2c679655b958b09a991392' + 
		'eb93b453ba6e7bf8242f8f61329e3afe' + 
		'75d0f8536aa7e507d75891e540fb1d7e';
		U.Hex2Bin(hex, 0, iv, 0, LEN(hex$) DIV 2);
		StdLog.String("iv"); StdLog.Int(LEN(hex$) DIV 2); StdLog.Ln;

		hex := '422f46223fddff25fc7a6a897d20dc8af6cc8a37828c90bd95fa9b943f460eb0a26f29ffc483592efb64' + 
		'835774160a1bb5c0cd';
		U.Hex2Bin(hex, 0, plaintext, 0, LEN(hex$) DIV 2);
		StdLog.String("plaintext"); StdLog.Int(LEN(hex$)DIV 2); StdLog.Ln;

		hex := '5d2b9a4f994ffaa03000149956c8932e85b1a167294514e388b73b10808f509ea73c075ecbf43c' + 
		'ecfec13c202afed62110dabf8026d237f4e765853bc078f3afe081d0a1f8d8f7556b8e42acc3cc' + 
		'e888262185048d67c55b2df1';
		U.Hex2Bin(hex, 0, associated_data, 0, LEN(hex$) DIV 2);
		StdLog.String("associated_data"); StdLog.Int(LEN(hex$)DIV 2); StdLog.Ln;

		hex := '86eba4911578ac72ac30c25fe424da9ab625f29b5c00e36d2c24a2733dc40123dc57a8c9f1' + 
		'7a24a26c09c73ad4efbcba3bab5b';
		U.Hex2Bin(hex, 0, expected_ciphertext, 0, LEN(hex$) DIV 2);
		StdLog.String("expected_ciphertext"); StdLog.Int(LEN(hex$)DIV 2); StdLog.Ln;


		hex := '492305190344618cab8b40f006a57186';
		U.Hex2Bin(hex, 0, expected_tag, 0, LEN(hex$) DIV 2);
		StdLog.String("expected_tag"); StdLog.Int(LEN(hex$)DIV 2); StdLog.Ln;
		tag_length := 128;

		aes_gcm_encrypt(plaintext, key, iv, associated_data,
		51, 16, 128, 90, tag_length, ciphertext, auth_tag);


		AssertEqBytes(ciphertext, expected_ciphertext, 51);
		AssertEqBytes(auth_tag, expected_tag, tag_length DIV 8);

		aes_gcm_decrypt(ciphertext, key, iv, associated_data, auth_tag, 51, 16, 128, 90, tag_length, plaintextDecrypted, res);
		ASSERT(res = 0);
		AssertEqBytes(plaintext, plaintextDecrypted, 51);


		StdLog.String("tests passed");
	END Test;

	PROCEDURE TestInplace*;
		VAR key, iv, text, ad, tag : ARRAY 257 OF SHORTCHAR;
				g: GcmMode;c: Ciphers.Cipher;
				res : INTEGER;
	BEGIN
		U.Hex2Bin("c7d9358af0fd737b118dbf4347fd252a", 0, key, 0, 16);
		U.Hex2Bin('5adb9609dbaeb58cbd6e7275', 0, iv, 0, 12);
		text := "123hello world456";
		ad := "ad";
		c := Ciphers.NewCipher("CryptoAES");
		c.InitKey(key, 128);
		NEW(g);
		g.Init(c, iv, 12);
		g.Encrypt(text, ad, 3, 11, 2, 128, text, tag, 3);
		StdLog.String("encrypted: "); StdLog.String(LONG(text)); StdLog.Ln;
		g.Decrypt(text, ad, tag, 3, 11, 2, 128, text, 3, res);
		StdLog.String("decrypted: "); StdLog.String(LONG(text)); StdLog.Ln;
		ASSERT(res = 0);
		ASSERT(text = "123hello world456");
		StdLog.String("tests passed");
	END TestInplace;
	
	PROCEDURE TestTemp2*;
		VAR key, iv, text, ad, tag : ARRAY 257 OF SHORTCHAR;
				g: GcmMode;c: Ciphers.Cipher;
				res : INTEGER;
	BEGIN
		U.Hex2Bin("D52EE6AA736D845735997BCBF47A008A", 0, key, 0, 16);
		U.Hex2Bin('E9BD0E8C124C7CA2B401186A', 0, iv, 0, 12);
		U.Hex2Bin('1400000CBCAAC081DCD50B5D06DF383E', 0, text, 0, 16);
		ad := "1234567890123";
		c := Ciphers.NewCipher("CryptoAES");
		c.InitKey(key, 128);
		NEW(g);
		g.Init(c, iv, 12);
		StdLog.String("raw: "); U.PrintHex(text, 0, 16); StdLog.Ln;
		g.Encrypt(text, ad, 0, 16, 13, 128, text, tag, 0);
		StdLog.String("encrypted: "); U.PrintHex(text, 0, 16); StdLog.Ln;
		g.Decrypt(text, ad, tag, 0, 16, 13, 128, text, 0, res);
		StdLog.String("decrypted: "); U.PrintHex(text, 0, 16); StdLog.Ln;
		ASSERT(res = 0);

		StdLog.String("temp passed");
	END TestTemp2;

BEGIN

	R[0] := BITS(0E1000000H);
	R[1] := {};
	R[2] := {};
	R[3] := {};
	FOR i := 0 TO 15 DO last4[i] := {} END;
	last4[1] := SYSTEM.LSH(BITS(01C20H), 16); last4[2] := SYSTEM.LSH(BITS(03840H), 16); last4[3] := SYSTEM.LSH(BITS(02460H), 16);
	last4[4] := SYSTEM.LSH(BITS(07080H), 16); last4[5] := SYSTEM.LSH(BITS(06CA0H), 16); last4[6] := SYSTEM.LSH(BITS(048C0H), 16);
	last4[7] := SYSTEM.LSH(BITS(054E0H), 16); last4[8] := SYSTEM.LSH(BITS(0E100H), 16); last4[9] := SYSTEM.LSH(BITS(0FD20H), 16);
	last4[10] := SYSTEM.LSH(BITS(0D940H), 16); last4[11] := SYSTEM.LSH(BITS(0C560H), 16); last4[12] := SYSTEM.LSH(BITS(09180H), 16);
	last4[13] := SYSTEM.LSH(BITS(08DA0H), 16); last4[14] := SYSTEM.LSH(BITS(0A9C0H), 16); last4[15] := SYSTEM.LSH(BITS(0B5E0H), 16);
	(*StdLog.String("R="); PrintFEHex(R); StdLog.Ln;*)
END CryptoGcm.
(*
CryptoGcm.Test;
CryptoGcm.TestInplace;
CryptoGcm.TestTemp2;
*)

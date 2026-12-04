MODULE CryptoCnsa;
(** AUTHOR "BB"; PURPOSE "Статус CNSA: предупреждения о не-CNSA алгоритмах и проверки списка CNSA 2.0 (ADR 0081)"; *)

	(* Рекомендация NSA PP-26-4956: старое не удаляется и не отключается, а помечается. Note пишет одну строку
		на алгоритм за процесс и ведёт счётчик; решения о допустимости (режим CNSA, ADR 0082) принимает SetStrict
		вместе с чистыми проверками Hash/Group/... ниже. Модуль ничего не импортирует из Crypto, чтобы его могла
		вызывать любая фабрика. *)

	IMPORT StdLog;

	CONST
		MaxSeen = 64;
		NameLen = 48;
		WarnLen = 96;
		(** Биты причин «не CNSA» у согласованного соединения TLS. *)
		ReasonVersion* = 0; ReasonSuite* = 1; ReasonGroup* = 2; ReasonScheme* = 3; ReasonCert* = 4;
		Tls13* = 304H;
		SuiteAes256* = 1302H;
		GroupP384MlKem1024* = 4589;	(* 0x11ED SecP384r1MLKEM1024 *)
		GroupMlKem1024* = 514;	(* 0x0202 MLKEM1024 *)
		SigEcdsaP384* = 503H;
		SigRsaPkcs1Sha384* = 501H;
		SigRsaPssSha384* = 805H;
		SigMlDsa87* = 906H;
		MinRsaBits* = 3072;
		CurveBits* = 384;

	TYPE
		WarnProc* = PROCEDURE (IN alg: ARRAY OF SHORTCHAR);

	VAR
		seen: ARRAY MaxSeen OF ARRAY NameLen OF SHORTCHAR;
		nSeen, total: INTEGER;
		hook: WarnProc;
		strict: BOOLEAN;
		warned: ARRAY MaxSeen OF ARRAY WarnLen OF SHORTCHAR;
		nWarned: INTEGER;

	PROCEDURE SetWarnHook* (h: WarnProc);
	(** h = NIL возвращает вывод по умолчанию (StdLog, строка «WARNING non-CNSA: ...»). *)
	BEGIN hook := h END SetWarnHook;

	PROCEDURE SetStrict* (on: BOOLEAN);
	(** Режим CNSA (ADR 0082): включает отказ вместо предупреждения там, где фабрика его проверяет. *)
	BEGIN strict := on END SetStrict;

	PROCEDURE Strict* (): BOOLEAN;
	BEGIN RETURN strict END Strict;

	PROCEDURE Count* (): INTEGER;
	(** Сколько раз вызывали Note (с повторами). *)
	BEGIN RETURN total END Count;

	PROCEDURE Distinct* (): INTEGER;
	(** Сколько разных не-CNSA алгоритмов замечено. *)
	BEGIN RETURN nSeen END Distinct;

	PROCEDURE Seen* (i: INTEGER; OUT alg: ARRAY OF SHORTCHAR);
	BEGIN
		IF (i >= 0) & (i < nSeen) THEN alg := seen[i]$ ELSE alg := "" END
	END Seen;

	PROCEDURE Reset*;
	(** Для тестов: забыть замеченное и обнулить счётчик. *)
	BEGIN nSeen := 0; total := 0; nWarned := 0 END Reset;

	PROCEDURE Warn* (IN text: ARRAY OF SHORTCHAR);
	(** Предупреждение не о не-CNSA алгоритме (подпись с состоянием в ПО, состояние только в памяти): одна строка
		на текст за процесс, в StdLog. Счётчик Note не трогает. *)
		VAR i: INTEGER; wide: ARRAY WarnLen OF CHAR;
	BEGIN
		i := 0;
		WHILE (i < nWarned) & (warned[i] # text$) DO INC(i) END;
		IF i < nWarned THEN RETURN END;
		IF nWarned < MaxSeen THEN warned[nWarned] := text$; INC(nWarned) END;
		i := 0;
		WHILE (i < WarnLen - 1) & (text[i] # 0X) DO wide[i] := text[i]; INC(i) END;
		wide[i] := 0X;
		StdLog.String("WARNING: "); StdLog.String(wide); StdLog.Ln
	END Warn;

	PROCEDURE Note* (IN alg: ARRAY OF SHORTCHAR);
	(** Алгоритм не из списка CNSA применён или согласован. Первый раз за процесс — строка в журнал (или в WarnHook). *)
		VAR i: INTEGER; wide: ARRAY NameLen OF CHAR;
	BEGIN
		INC(total);
		i := 0;
		WHILE (i < nSeen) & (seen[i] # alg$) DO INC(i) END;
		IF i < nSeen THEN RETURN END;
		IF nSeen < MaxSeen THEN seen[nSeen] := alg$; INC(nSeen) END;
		IF hook # NIL THEN hook(alg)
		ELSE
			i := 0;
			WHILE (i < NameLen - 1) & (alg[i] # 0X) DO wide[i] := alg[i]; INC(i) END;
			wide[i] := 0X;
			StdLog.String("WARNING non-CNSA: "); StdLog.String(wide); StdLog.Ln
		END
	END Note;

	PROCEDURE NoteNum* (IN prefix: ARRAY OF SHORTCHAR; n: INTEGER);
	(** Note для значения с кодом (набор шифров, группа, схема подписи): «prefix n». *)
		VAR s: ARRAY NameLen OF SHORTCHAR; d: ARRAY 12 OF SHORTCHAR; i, j: INTEGER;
	BEGIN
		s := prefix$; i := LEN(s$);
		j := 0;
		IF n < 0 THEN n := 0 END;
		REPEAT d[j] := SHORT(CHR(ORD("0") + n MOD 10)); n := n DIV 10; INC(j) UNTIL n = 0;
		IF i < NameLen - 1 THEN s[i] := " "; INC(i) END;
		WHILE (j > 0) & (i < NameLen - 1) DO DEC(j); s[i] := d[j]; INC(i) END;
		s[i] := 0X;
		Note(s)
	END NoteNum;

	(* Чистые проверки списка CNSA. *)

	PROCEDURE HashOk* (IN modname: ARRAY OF SHORTCHAR): BOOLEAN;
	BEGIN RETURN (modname = "CryptoSHA384") OR (modname = "CryptoSHA512") END HashOk;

	PROCEDURE AesKeyOk* (keybits: INTEGER): BOOLEAN;
	BEGIN RETURN keybits = 256 END AesKeyOk;

	PROCEDURE RsaBitsOk* (bits: INTEGER): BOOLEAN;
	BEGIN RETURN bits >= MinRsaBits END RsaBitsOk;

	PROCEDURE CurveBitsOk* (bits: INTEGER): BOOLEAN;
	BEGIN RETURN bits = CurveBits END CurveBitsOk;

	PROCEDURE VersionOk* (v: INTEGER): BOOLEAN;
	BEGIN RETURN v = Tls13 END VersionOk;

	PROCEDURE SuiteOk* (id: INTEGER): BOOLEAN;
	BEGIN RETURN id = SuiteAes256 END SuiteOk;

	PROCEDURE GroupOk* (id: INTEGER): BOOLEAN;
	BEGIN RETURN (id = GroupP384MlKem1024) OR (id = GroupMlKem1024) END GroupOk;

	PROCEDURE SchemeOk* (id: INTEGER): BOOLEAN;
	BEGIN RETURN (id = SigEcdsaP384) OR (id = SigRsaPkcs1Sha384) OR (id = SigRsaPssSha384) OR (id = SigMlDsa87) END SchemeOk;

	PROCEDURE ReasonText* (reasons: SET; OUT s: ARRAY OF SHORTCHAR);
	(** Причины словами, через «; ». Пусто, если соединение CNSA. *)
		VAR n, pos: INTEGER;
		PROCEDURE Put (IN w: ARRAY OF SHORTCHAR);
			VAR i: INTEGER;
		BEGIN
			i := 0;
			WHILE (w[i] # 0X) & (pos < LEN(s) - 1) DO s[pos] := w[i]; INC(pos); INC(i) END;
			s[pos] := 0X
		END Put;
		PROCEDURE Add (IN w: ARRAY OF SHORTCHAR);
		BEGIN
			IF n > 0 THEN Put("; ") END;
			Put(w); INC(n)
		END Add;
	BEGIN
		s := ""; n := 0; pos := 0;
		IF ReasonVersion IN reasons THEN Add("version is not TLS 1.3") END;
		IF ReasonSuite IN reasons THEN Add("cipher suite is not TLS_AES_256_GCM_SHA384") END;
		IF ReasonGroup IN reasons THEN Add("key exchange group is not CNSA (P-384, ML-KEM-1024)") END;
		IF ReasonScheme IN reasons THEN Add("signature scheme is not CNSA (ECDSA P-384, RSA with SHA-384)") END;
		IF ReasonCert IN reasons THEN Add("certificate key is not CNSA (P-384, RSA 3072 bits or more)") END
	END ReasonText;

END CryptoCnsa.

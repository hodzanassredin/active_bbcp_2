MODULE CryptoOsRandom;
(**
	Энтропия операционной системы для ключей и ГСЧ.

	Фасад: платформенный источник — делегат (CryptoOsRandom__Lin: /dev/urandom, дескриптор открыт на весь процесс;
	CryptoOsRandom__Win: BCryptGenRandom с системным ГСЧ), его подгружает тело модуля по Dialog.platform и ставит
	вызовом Set (приём CommTCP, ADR 0082). Fill возвращает FALSE, только если источник недоступен или дал меньше
	запрошенного; вызывающий код обязан в этом случае отказаться от работы с ключом, а не подставлять предсказуемые
	байты (прежний путь — fopen на каждый вызов — при нехватке дескрипторов возвращал FALSE, а NewRand молча
	подставлял предсказуемый ГСЧ).
*)

	IMPORT Kernel, Dialog, AO := CryptoAosCompat;

	TYPE
		Hook* = POINTER TO ABSTRACT RECORD END;

	VAR
		hook-: Hook;

	PROCEDURE (h: Hook) Fill* (VAR buf: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE): BOOLEAN, NEW, ABSTRACT;
	(** Pre: 0 <= ofs, 0 < len, ofs + len <= LEN(buf). Пост: TRUE — записано ровно len случайных байт. *)

	PROCEDURE Set* (h: Hook);
	BEGIN
		hook := h
	END Set;

	PROCEDURE Fill* (VAR buf: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE): BOOLEAN;
	BEGIN
		IF len = 0 THEN RETURN TRUE END;
		IF (ofs < 0) OR (len < 0) OR (ofs + len > LEN(buf)) OR (hook = NIL) THEN RETURN FALSE END;
		RETURN hook.Fill(buf, ofs, len)
	END Fill;

BEGIN
	IF Dialog.platform = Dialog.windows THEN
		Kernel.LoadMod("CryptoOsRandom__Win")
	ELSIF Dialog.platform = Dialog.linux THEN
		Kernel.LoadMod("CryptoOsRandom__Lin")
	END
END CryptoOsRandom.

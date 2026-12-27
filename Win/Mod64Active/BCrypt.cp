MODULE WinBCrypt ["bcrypt.dll"];
(** BCryptGenRandom: случайные байты из системного ГСЧ Windows (CNG). Только объявление. *)

	IMPORT S := SYSTEM;

	CONST
		BCRYPT_USE_SYSTEM_PREFERRED_RNG* = 2;

	(** NTSTATUS: 0 — успех. algorithm = 0 вместе с флагом BCRYPT_USE_SYSTEM_PREFERRED_RNG. *)
	PROCEDURE [ms64] BCryptGenRandom* (algorithm: S.ADDRESS; buf: S.ADDRESS; n: INTEGER; flags: INTEGER): INTEGER;

END WinBCrypt.

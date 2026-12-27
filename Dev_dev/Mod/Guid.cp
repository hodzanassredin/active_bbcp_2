MODULE Dev_devGuid;
(** DevCPM.ValidGuid (FIXES.md, А25): строка без одной из фигурных скобок и с буквой вне
	A..F — не GUID. Было: скобки проверялись через & (отказ, только если нет обеих),
	буквы — до "Z"; неверный GUID проходил без ошибки 165. *)

	IMPORT DevCPM, UnitAssert;

	PROCEDURE Check (IN s: ARRAY OF SHORTCHAR; want: BOOLEAN);
	BEGIN
		UnitAssert.True(DevCPM.ValidGuid(s) = want, "ValidGuid('" + LONG(s) + "')")
	END Check;

	PROCEDURE TestValid*;
	BEGIN
		Check("{00020400-0000-0000-C000-000000000046}", TRUE);
		Check("{abcdefAB-cdef-0123-4567-89abcdefABCD}", TRUE)
	END TestValid;

	PROCEDURE TestBraces*;
	BEGIN
		Check("(00020400-0000-0000-C000-000000000046}", FALSE);
		Check("{00020400-0000-0000-C000-000000000046)", FALSE);
		Check("(00020400-0000-0000-C000-000000000046)", FALSE)
	END TestBraces;

	PROCEDURE TestHex*;
	BEGIN
		Check("{0002040G-0000-0000-C000-000000000046}", FALSE);
		Check("{00020400-0000-0000-Z000-000000000046}", FALSE);
		Check("{00020400-0000-0000-C000-00000000004g}", FALSE)
	END TestHex;

	PROCEDURE TestShape*;
	BEGIN
		Check("{00020400+0000-0000-C000-000000000046}", FALSE);
		Check("{00020400-0000-0000-C000-00000000004}", FALSE)
	END TestShape;

END Dev_devGuid.

MODULE DemoFixGuid;
(** Проверка: DevCPM.ValidGuid отвергает строку без фигурной скобки с одной из сторон и
	с не шестнадцатеричной буквой. Было: скобки проверялись через & (ошибка только если нет
	обеих), буквы — до "Z". Компилятор принимал такой GUID в [interface]/sysflag без ошибки 165.
	Ожидается "ok". *)

IMPORT DevCPM, Log;

VAR bad: INTEGER;

PROCEDURE Check (IN s: ARRAY OF SHORTCHAR; want: BOOLEAN);
BEGIN
	IF DevCPM.ValidGuid(s) # want THEN
		INC(bad); Log.String("FAILED: ValidGuid('"); Log.String(LONG(s)); Log.String("') # ");
		IF want THEN Log.String("TRUE") ELSE Log.String("FALSE") END;
		Log.Ln
	END
END Check;

PROCEDURE Do*;
BEGIN
	bad := 0;
	Check("{00020400-0000-0000-C000-000000000046}", TRUE);
	Check("{abcdefAB-cdef-0123-4567-89abcdefABCD}", TRUE);
	Check("(00020400-0000-0000-C000-000000000046}", FALSE);	(* нет "{" *)
	Check("{00020400-0000-0000-C000-000000000046)", FALSE);	(* нет "}" *)
	Check("(00020400-0000-0000-C000-000000000046)", FALSE);
	Check("{0002040G-0000-0000-C000-000000000046}", FALSE);	(* G не цифра *)
	Check("{00020400-0000-0000-Z000-000000000046}", FALSE);
	Check("{00020400-0000-0000-C000-00000000004g}", FALSE);
	Check("{00020400+0000-0000-C000-000000000046}", FALSE);
	Check("{00020400-0000-0000-C000-00000000004}", FALSE);
	IF bad = 0 THEN Log.String("ValidGuid: ok") END;
	Log.Ln
END Do;

END DemoFixGuid.

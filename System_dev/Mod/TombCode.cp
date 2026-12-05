MODULE System_devTombCode;
(** Мишень System_devTomb: модуль, который грузят и выгружают по имени (его никто не импортирует). Если
	System_devTombHold.make, тело кладёт в keep объект своего типа. *)

	IMPORT H := System_devTombHold;

	TYPE T = POINTER TO RECORD x: INTEGER END;
		R* = RECORD a*: INTEGER END;	(* для Meta-элементов System_devTomb *)

	VAR t: T; v*: INTEGER;

BEGIN
	IF H.make THEN NEW(t); t.x := 7; H.keep := t END
END System_devTombCode.

MODULE ObxComparables;
(** Интерфейс «сравнимое» через регистрацию процедур. *)

	IMPORT Ifaces := IfaceIfaces;

	TYPE CompareProc* = PROCEDURE (VAR a, b: ANYREC): INTEGER;

	VAR
		reg: Ifaces.Registry;
		cmp: ARRAY Ifaces.Max OF CompareProc;

	PROCEDURE Register* (IN name: ARRAY OF CHAR; p: CompareProc; OUT k: Ifaces.Kind);
	BEGIN
		ASSERT(p # NIL, 20);
		reg.Add(name, k); cmp[k.slot] := p
	END Register;

	PROCEDURE Unregister* (IN k: Ifaces.Kind);
	BEGIN
		reg.Remove(k); cmp[k.slot] := NIL
	END Unregister;

	PROCEDURE Compare* (IN k: Ifaces.Kind; VAR a, b: ANYREC): INTEGER;
	BEGIN
		ASSERT(reg.Alive(k), 21);
		RETURN cmp[k.slot](a, b)
	END Compare;

END ObxComparables.

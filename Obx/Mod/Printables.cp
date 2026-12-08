MODULE ObxPrintables;
(** Интерфейс «печатаемое» через регистрацию процедур. *)

	IMPORT Ifaces := IfaceIfaces;

	TYPE PrintProc* = PROCEDURE (VAR self: ANYREC);

	VAR
		reg: Ifaces.Registry;
		print: ARRAY Ifaces.Max OF PrintProc;

	PROCEDURE Register* (IN name: ARRAY OF CHAR; p: PrintProc; OUT k: Ifaces.Kind);
	BEGIN
		ASSERT(p # NIL, 20);
		reg.Add(name, k); print[k.slot] := p
	END Register;

	PROCEDURE Unregister* (IN k: Ifaces.Kind);
	BEGIN
		reg.Remove(k); print[k.slot] := NIL
	END Unregister;

	PROCEDURE Find* (IN name: ARRAY OF CHAR; OUT k: Ifaces.Kind): BOOLEAN;
	BEGIN
		RETURN reg.Find(name, k)
	END Find;

	PROCEDURE Print* (IN k: Ifaces.Kind; VAR self: ANYREC);
	BEGIN
		ASSERT(reg.Alive(k), 21);
		print[k.slot](self)
	END Print;

END ObxPrintables.

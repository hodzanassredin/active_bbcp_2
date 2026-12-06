MODULE System_devPinFree;
(** Положительный контроль System_devPins: то же, что System_devPinCode, но модуль не закрепляется. *)

	IMPORT H := System_devPinHold;

BEGIN
	H.closed := FALSE
CLOSE
	H.closed := TRUE
END System_devPinFree.

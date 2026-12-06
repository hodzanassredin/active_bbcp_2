MODULE System_devPinCode;
(** Мишень System_devPins: модуль, который грузят и выгружают по имени (его никто не импортирует). Тело закрепляет
	модуль (Kernel.PinMod); CLOSE отмечает, что он отработал. *)

	IMPORT Kernel, H := System_devPinHold;

BEGIN
	Kernel.PinMod("System_devPinCode", "System_devPinCode: test hook")
CLOSE
	H.closed := TRUE
END System_devPinCode.

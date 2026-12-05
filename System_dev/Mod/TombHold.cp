MODULE System_devTombHold;
(** Держатель объекта для System_devTomb: переживает выгрузку System_devTombCode. *)

	VAR keep*: ANYPTR; make*: BOOLEAN;

END System_devTombHold.

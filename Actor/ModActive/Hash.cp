MODULE ActorHash;
(** Рандеву-хеш: вес пары «место, вид, ключ».

	Вес считает CasHash.Of по байтам трёх строк подряд: имя места, вид и
	ключ. Владелец ключа — место с наибольшим весом; при равных весах
	выбирается имя, меньшее по порядку строк. При уходе места
	переезжают только его ключи. Этим же весом пользуются виртуальные
	акторы (ActorGrain) и маршрутизаторы (ActorRouter), поэтому одна и
	та же пара «имя, ключ» попадает в одно место у обоих.

	Реализация — ActorVHash.Weight (ADR 0091): один вес у старого и нового поколений. *)

	IMPORT ActorVHash;

	PROCEDURE Weight* (IN member, kind, key: ARRAY OF CHAR): LONGINT;
	(** Пост: вес места member для ключа key вида kind; тот же вход даёт
		тот же вес. *)
	BEGIN
		RETURN ActorVHash.Weight(member, kind, key)
	END Weight;

END ActorHash.

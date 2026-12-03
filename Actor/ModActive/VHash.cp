MODULE ActorVHash;
(** Рандеву-хеш нового ядра: вес пары «место, вид, ключ» (ADR 0091, этап развязки).

	Вес считает CasHash.Of по байтам трёх строк подряд (каждая с нулём в
	конце): имя места, вид и ключ. Владелец ключа — место с наибольшим
	весом. При уходе места переезжают только его ключи. Им пользуется
	ActorVNet (корзина — ключ); прежний ActorHash.Weight отдаёт тот же вес,
	поэтому старое и новое поколения раскладывают ключи одинаково. Модуль
	не зависит от ядра акторов. *)

	IMPORT CasHash;

	CONST
		nameLen* = 128;	(** предел длины каждой из трёх строк, со знаком 0X *)

	PROCEDURE Weight* (IN member, kind, key: ARRAY OF CHAR): LONGINT;
	(** Пред: каждая строка короче nameLen — 20.
		Пост: вес места member для ключа key вида kind; тот же вход даёт тот же вес. *)
		VAR b: ARRAY 3 * nameLen OF BYTE; n, i: INTEGER; id: CasHash.Id; w: LONGINT;

		PROCEDURE Add (IN s: ARRAY OF CHAR);
			VAR i: INTEGER;
		BEGIN
			i := 0;
			WHILE s[i] # 0X DO ASSERT(i < nameLen - 1, 20); b[n] := SHORT(SHORT(ORD(s[i]) MOD 256)); INC(n); INC(i) END;
			b[n] := 0; INC(n)
		END Add;

	BEGIN
		n := 0; Add(member); Add(kind); Add(key);
		CasHash.Of(b, 0, n, id);
		w := 0; FOR i := 0 TO 6 DO w := w * 256 + id[i] MOD 256 END;
		RETURN w
	END Weight;

END ActorVHash.

# Обзор на примерах: ObxActor12

Плотные акторы: тысяча муравьёв в одном пуле вне кучи, письма-записи и адрес, который устаревает.

Муравей — запись из двух чисел без указателей. Все муравьи лежат в памяти, взятой у системы, и
сборщик мусора их не видит; модуль примера при этом не импортирует `SYSTEM`. Пример относится к
руководству `Actor/Docu/ru/Actors.md` (раздел 16). Модуль `ActorDense` — опытный.

```
MODULE ObxActor12;
	IMPORT Console, Strings, ActorDense;

	CONST
		ants = 1000;
		step = 1;	(* шаг на a клеток вправо; на третьей клетке муравей находит крошку *)
		crumb = 2;	(* крошка для матки *)

	TYPE
		Ant = RECORD (ActorDense.State) x, food: INTEGER END;
		Census = RECORD (ActorDense.Visitor) count, food: INTEGER END;

	VAR
		herd: ActorDense.Kind;

	PROCEDURE (VAR a: Ant) Receive (IN self: ActorDense.Ref; IN m: ActorDense.Msg);
		VAR c: ActorDense.Msg;
	BEGIN
		IF m.what = step THEN
			INC(a.x, m.a);
			IF a.x = 3 THEN
				c.what := crumb; c.a := 1; c.b := 0; c.c := 0; c.from := self;
				IF ActorDense.Post(m.from, c) THEN END
			END
		ELSIF m.what = crumb THEN INC(a.food, m.a)
		END
	END Receive;

	PROCEDURE (VAR v: Census) Do (IN self: ActorDense.Ref; VAR s: ActorDense.State);
	BEGIN
		INC(v.count);
		WITH s: Ant DO INC(v.food, s.food) ELSE END
	END Do;

	PROCEDURE Say (IN s: ARRAY OF CHAR; n: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Console.WriteStr(s); Strings.IntToString(n, d); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE Do*;
		VAR sample: Ant; r: ARRAY ants OF ActorDense.Ref; m: ActorDense.Msg; v: Census;
			i, round, res, letters: INTEGER;
	BEGIN
		ActorDense.Register(sample, herd, res);
		ASSERT(res = ActorDense.ok, 100);
		FOR i := 0 TO ants - 1 DO ASSERT(ActorDense.Spawn(herd, r[i]), 101) END;
		m.what := step; m.a := 1; m.b := 0; m.c := 0; m.from := r[0];	(* матка — муравей 0 *)
		letters := 0;
		FOR round := 1 TO 3 DO
			FOR i := 1 TO ants - 1 DO
				IF ActorDense.Post(r[i], m) THEN END
			END;
			INC(letters, ActorDense.Run(herd, -1))
		END;
		v.count := 0; v.food := 0; ActorDense.ForEach(herd, v);
		Say("ants: ", v.count);
		Say("letters handled: ", letters);
		Say("crumbs at the queen: ", v.food);
		IF ActorDense.Stop(r[7]) & ActorDense.Post(r[7], m) THEN END;
		letters := ActorDense.Run(herd, -1);
		Say("ants after Stop: ", herd.live);
		Say("letters to the stopped ant: ", herd.dead);
		ActorDense.Close(herd)
	END Do;

END ObxActor12.
```

Запуск в компоненте:

```
   ObxActor12.Do
```

или в консоли:

```
echo 'ObxActor12.Do' | tools/run64.sh
```

В журнале появится:

```
ants: 1000
letters handled: 3996
crumbs at the queen: 999
ants after Stop: 999
letters to the stopped ant: 1
```

## Что произошло

`Register` получает переменную типа `Ant` и по описателю её типа заводит вид: проверяет, что в
записи нет указателей, и берёт у системы участок памяти под ячейки. `Spawn` занимает ячейку и
возвращает адрес `Ref` — номер ячейки, её поколение и номер вида; состояние нового муравья
заполнено нулями.

Письмо `Msg` — запись из чисел. `Post` копирует её в очередь вида, `Run` снимает письма по порядку и
зовёт `Receive` того муравья, которому письмо адресовано. `Receive` получает состояние
VAR-параметром: оно лежит в ячейке и не копируется. Три круга по 999 писем `step` двигают
муравьёв на три клетки. На третьей клетке муравей шлёт матке письмо `crumb`; эти 999 писем попадают
в ту же очередь, и третий `Run` разбирает их вместе со своими — отсюда 3996 обработанных писем.

`ForEach` обходит живых муравьёв посетителем: он считает их и складывает крошки. Крошки есть
только у матки, их 999.

`Stop` освобождает ячейку седьмого муравья и меняет её поколение. Письмо по старому адресу в
очередь ложится, но `Run` сверяет поколение, не доставляет письмо и считает его в `herd.dead`.
`Close` возвращает память вида системе.

## В этом примере мы увидели

Тысячи однотипных акторов помещаются в один объект кучи: состояние и письма — записи без
указателей, адрес — три числа, а доступ к состоянию даёт библиотека через `Receive` и посетителя.

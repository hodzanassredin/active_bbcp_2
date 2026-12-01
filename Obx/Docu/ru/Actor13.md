# Обзор на примерах: ObxActor13

Ядро местных акторов без выделений (`ActorV`, опытное): письмо — запись, копируется в блок вне
кучи, приходит VAR-параметром и узнаётся охраной `WITH`.

Пример относится к руководству `Actor/Docu/ru/Actors.md` (раздел 17). Интерфейс `ActorV` не
согласован и может измениться.

```
MODULE ObxActor13;
	IMPORT Console, Strings, ActorV;

	TYPE
		Count = RECORD (ActorV.Msg) n: INTEGER END;
		Total = RECORD (ActorV.Msg) n: INTEGER END;
		Hello = RECORD (ActorV.Msg) from: ActorV.Ref; text: ARRAY 32 OF CHAR END;

		Counter = RECORD (ActorV.State) sum: INTEGER END;

	VAR
		counters: ActorV.Kind;

	PROCEDURE Say (IN s: ARRAY OF CHAR; n: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Console.WriteStr(s); Strings.IntToString(n, d); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE (VAR c: Counter) Receive (IN self: ActorV.Ref; VAR m: ActorV.Msg);
		VAR t: Total;
	BEGIN
		WITH m: ActorV.Started DO Console.WriteStr("started"); Console.WriteLn
		| m: Count DO
			INC(c.sum, m.n);
			IF ActorV.RequestId(m) # 0 THEN t.n := c.sum; IF ActorV.Reply(t) THEN END END
		| m: Hello DO Console.WriteStr("hello: "); Console.WriteStr(m.text); Console.WriteLn
		| m: ActorV.Stopping DO Say("stopping, sum = ", c.sum)
		ELSE
		END
	END Receive;

	PROCEDURE Do*;
		VAR sample: Counter; r, none: ActorV.Ref; m: Count; h: Hello; i, res, n: INTEGER;
	BEGIN
		ActorV.RegisterKind(sample, counters, res);
		ActorV.Clear(none);
		ASSERT(ActorV.Spawn(counters, none, r), 100);
		FOR i := 1 TO 10 DO m.n := i; ASSERT(ActorV.Tell(r, m), 101) END;
		h.from := none; h.text := "only the used part is copied";
		ASSERT(ActorV.Tell(r, h), 102);
		n := ActorV.Run(-1);
		Say("letters delivered: ", n);
		ASSERT(ActorV.Stop(r), 103);
		n := ActorV.Run(-1);
		IF ~ActorV.Tell(r, m) THEN Console.WriteStr("a stopped actor takes no letters"); Console.WriteLn END
	END Do;

END ObxActor13.
```

Запуск в компоненте:

```
   ObxActor13.Do
```

или в консоли:

```
echo 'ObxActor13.Do' | tools/run64.sh
```

В журнале появится:

```
started
hello: only the used part is copied
letters delivered: 12
stopping, sum = 55
a stopped actor takes no letters
```

## Что произошло

`RegisterKind` заводит вид по типу `Counter`; в записи нет указателей, поэтому состояния лежат вне
кучи. `Spawn` занимает ячейку и кладёт в служебную очередь актора письмо `Started`. `Tell` копирует
каждое `Count` и `Hello` в блоки; у `Hello` копируется только строка до `0X` («использованная
длина»), остаток блока — нули. `Run` доставляет `Started`, десять `Count` и `Hello` — двенадцать
писем. `Stop` шлёт `Stopping`, после него ячейка освобождается, и письмо по старому адресу
отвергается.

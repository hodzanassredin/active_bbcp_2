# Обзор на примерах: ObxActor14

Виртуальные акторы без выделений (`ActorVGrain`, опытное): счёт по имени поднимается первым
письмом, выгружается снимком и поднимается снова; временная часть состояния после подъёма —
нули.

Пример относится к руководству `Actor/Docu/ru/Actors.md` (раздел 18). Интерфейс `ActorVGrain` не
согласован и может измениться.

```
MODULE ObxActor14;
	IMPORT Console, Strings, ActorV, ActorVGrain;

	TYPE
		Deposit = RECORD (ActorV.Msg) sum: INTEGER END;
		Balance = RECORD (ActorV.Msg) END;
		Answer = RECORD (ActorV.Msg) sum, seen: INTEGER END;

		Account = RECORD (ActorVGrain.State) sum, deposits: INTEGER END;
		Cache = RECORD (ActorVGrain.Temp) seen: INTEGER END;

	VAR
		accounts: ActorVGrain.Kind;

	PROCEDURE Say (IN s: ARRAY OF CHAR; n: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Console.WriteStr(s); Strings.IntToString(n, d); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE (VAR a: Account) Handle (IN self: ActorVGrain.Id; VAR t: ActorVGrain.Temp; VAR m: ActorV.Msg);
		VAR ans: Answer;
	BEGIN
		WITH m: ActorV.Started DO Say("up, sum = ", a.sum)
		| m: Deposit DO INC(a.sum, m.sum); INC(a.deposits); INC(t(Cache).seen)
		| m: Balance DO ans.sum := a.sum; ans.seen := t(Cache).seen; IF ActorV.Reply(ans) THEN END
		| m: ActorV.Stopping DO Say("down, sum = ", a.sum)
		ELSE
		END
	END Handle;

	PROCEDURE Show (IN who: ActorVGrain.Id);
		VAR q: Balance; ans: Answer;
	BEGIN
		ASSERT(ActorVGrain.Ask(who, q, 1000, ans), 100);
		Say("balance = ", ans.sum); Say("deposits since up = ", ans.seen)
	END Show;

	PROCEDURE Do*;
		VAR sample: Account; cache: Cache; alice: ActorVGrain.Id; d: Deposit; res, n, k: INTEGER;
	BEGIN
		ActorVGrain.RegisterKind("account", sample, cache, ActorVGrain.NewMemStore(), accounts, res);
		ActorVGrain.SetIdle(accounts, 1);
		ActorVGrain.IdOf(accounts, ActorVGrain.KeyOf("alice"), alice);
		d.sum := 10; ASSERT(ActorVGrain.Tell(alice, d), 101);
		d.sum := 5; ASSERT(ActorVGrain.Tell(alice, d), 102);
		n := ActorV.Run(-1);
		Show(alice);
		k := ActorVGrain.Tick(accounts, -1);
		n := ActorV.Run(-1);
		Say("passivated: ", k);
		Show(alice)
	END Do;

END ObxActor14.
```

Запуск в компоненте:

```
   ObxActor14.Do
```

или в консоли:

```
echo 'ObxActor14.Do' | tools/run64.sh
```

В журнале появится:

```
up, sum = 0
balance = 15
deposits since up = 2
down, sum = 15
passivated: 1
up, sum = 15
balance = 15
deposits since up = 0
```

## Что произошло

`RegisterKind` заводит вид «account» с сохраняемой частью `Account`, временной `Cache` и
хранилищем снимков в памяти. `KeyOf("alice")` даёт ключ; первое письмо `Deposit` поднимает актора
(`Started`, сумма 0). `Ask` вне `Run` спрашивает баланс: 15, во временной части два вклада.
`Tick` при `idle = 1` выгружает актора: снимок, затем `Stopping`. Следующий `Ask` поднимает его из
снимка — сумма 15, временная часть снова нули.

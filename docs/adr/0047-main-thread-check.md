# 0047. Ядро знает главную нить ОС: NEW и сборка на рабочей нити — трап, трап рабочей нити — её обработчику

Статус: принято (одобрено владельцем по итогам опыта шага 8). Дата: 01.12.2026.

## Задача

Опыт шага 8 `docs/vactors-plan.md` (`Actor_devThreadsProbe`, `docs/measurements.md` §25) показал две
дыры ядра для рабочих нитей ОС (pthread), исполняющих код Component Pascal без кучи:

- NEW на рабочей нити ничем не ловится: куча портится то сразу, то позже (`--NEWW=100`, `1000` —
  гибель процесса с кодом 2, `--NEWW=100000` — молча `ok=1`).
- Обработчик сигналов один на процесс (`LinKernel.HandleTrap`): трап рабочей нити строит отчёт в
  куче и прыгает `siglongjmp` в `Try` главной нити с чужого стека. Опыт обходил это своим
  обработчиком сигналов перед ядром.

## Решение

- `Kernel` (`System/Mod64/Kernel.cp`, `System/Mod/Kernel.cp`): переменные `mainThread-`,
  `threadCheck-`, константа трапа `foreignThread* = 124`, процедуры `SetThreadCheck*`,
  `ThisThread*`, `InMainThread*`. Текущая нить — указатель TCB из сегментного регистра
  (`[code] ThreadReg`: `mov rax, fs:[0]` на amd64, `mov eax, gs:[0]` на i386; в glibc это и есть
  `pthread_self`). Первой строкой `NewRec`, `NewArr`, `Collect`, `FastCollect` —
  `IF threadCheck & (ThreadReg() # mainThread) THEN HALT(foreignThread) END`: трап до того, как
  куча тронута. Заголовок отчёта: «124 (NEW or collection outside the main OS thread)».
- `LinKernel` (`Lin/Mod64/Kernel.cp`, `Lin/Mod/Kernel.cp`): `Init` зовёт
  `Kernel.SetThreadCheck(TRUE)` на нити старта. `HandleTrap` первым делом: нить не главная —
  `WorkerTrapped`: сигналы, кроме SIGILL/SIGFPE/SIGSEGV/SIGBUS, пропускаются; номер трапа —
  `WorkerErr` (без кучи и без `IsReadable`); обработчик, поставленный `SetWorkerTrap*`
  (тип `WorkerTrap* = PROCEDURE (sig, err: INTEGER; pc, val: S.ADDRESS)`), — он должен уйти
  `siglongjmp` в точку восстановления своей нити; не ушёл или его нет — одна строка в stderr
  через `write(2)` и выход процесса `exit_group(3)` (`[code] ExitGroup`).
- Windows: `WinKernel` проверку не включает (`threadCheck = FALSE`), поведение прежнее.
- `Actor_devThreadsProbe` переведён на `LinKernel.SetWorkerTrap` вместо своего `sigaction`.

## Рассмотренные варианты

- **`pthread_self` вызовом из ядра.** Ядро переносимое и libc не импортирует; вызов через платформу —
  2 нс плюс косвенный вызов. Регистр — одна загрузка из памяти по fs/gs, без вызова.
- **Проверка в `NewBlock`.** Одна точка вместо двух, но `NewRec`/`NewArr` с финализатором уже
  пишут в блок до вложенного NEW; трап первой строкой входных процедур проще доказать.
- **Обработчик рабочих нитей в `Kernel`.** Он прыгает `siglongjmp` — это платформа; регистрация
  рядом с `HandleTrap` в `LinKernel`.
- **Выход без обработчика через `Libc.exit`.** Зовёт `atexit` и сброс stdio с чужой нити, может
  встать на замке главной; `exit_group` — сразу.
- **Проверка при загрузке модуля «для рабочих нитей» по фиксапам** (п. 3 предложения плана) — не
  сделана: проверка на ходу дешевле, чем казалось (см. замер), и ловит и косвенные NEW.

## Последствия

- Цена: см. `docs/measurements.md` §25.4 — в пределах шума замера горячего NEW.
- Код, который зовёт NEW из чужой нити ОС (колбэк C-библиотеки на её нити), теперь получает трап
  вместо порчи кучи; известных таких мест в репозитории нет (`AsyncWorkLin` — тела без NEW).
- SIGINT/SIGTERM/SIGPIPE, пришедшие на рабочую нить, ядро пропускает; рабочие нити должны
  блокировать SIGINT/SIGTERM (как `AsyncWorkLin` и опыт), иначе Ctrl-C на них теряется.
- Обработчик рабочей нити один на процесс: две библиотеки с рабочими нитями должны делить его
  (цепочка — их забота); при нужде — список обработчиков.
- Тест: `System_devWorkerThread` (amd64 и i386).

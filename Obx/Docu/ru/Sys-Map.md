# Карта «Обзора на примерах»: задачи, мониторы, каналы, акторы, хранилище по содержимому

Полная карта подсистемы `Obx` — английская, `Obx/Docu/Sys-Map.md`. Здесь — разделы примеров задач,
мониторов, каналов и акторов (исходники в `Obx/Mod64`) и хранилища по содержимому (исходники в `Obx/Mod`); у
каждого примера есть страница в этом каталоге.

Задачи с пропуском и монитор-объект
[ObxBufCtx](BufCtx.md)  [docu](BufCtx.md)/[sources](../../Mod64Active/BufCtx.cp)		буфер на мониторе-объекте: пропуск, операция, флаги и условие
[ObxBankCtx](BankCtx.md)  [docu](BankCtx.md)/[sources](../../Mod64Active/BankCtx.cp)		перевод повторным входом в монитор и с двумя мониторами в руках
[ObxDownCtx](DownCtx.md)  [docu](DownCtx.md)/[sources](../../Mod64Active/DownCtx.cp)		родитель, дети и срок на мониторе-объекте
[ObxDownChan](DownChan.md)  [docu](DownChan.md)/[sources](../../Mod64Active/DownChan.cp)		та же загрузка на канале с пропуском
[ObxPipeCtx](PipeCtx.md)  [docu](PipeCtx.md)/[sources](../../Mod64Active/PipeCtx.cp)		конвейер из трёх стадий на каналах с пропуском
[ObxRestart](Restart.md)  [docu](Restart.md)/[sources](../../Mod64Active/Restart.cp)		одна задача запускается многократно, без выделений

Задачи, мониторы и каналы
[ObxTasks0](Tasks0.md)  [docu](Tasks0.md)/[sources](../../Mod64Active/Tasks0.cp)		две задачи делят счётчик без монитора
[ObxTasks1](Tasks1.md)  [docu](Tasks1.md)/[sources](../../Mod64Active/Tasks1.cp)		ожидание: Park и Unpark, Sleep, Join
[ObxTasks2](Tasks2.md)  [docu](Tasks2.md)/[sources](../../Mod64Active/Tasks2.cp)		сервер и сто клиентов на мониторе модуля
[ObxTasks3](Tasks3.md)  [docu](Tasks3.md)/[sources](../../Mod64Active/Tasks3.cp)		группа задач: провал ребёнка отменяет остальных
[ObxTasks4](Tasks4.md)  [docu](Tasks4.md)/[sources](../../Mod64Active/Tasks4.cp)		тупик: планировщик печатает, кто чего ждёт
[ObxChan0](Chan0.md)  [docu](Chan0.md)/[sources](../../Mod64Active/Chan0.cp)		встреча: канал без хранения сообщений
[ObxChan1](Chan1.md)  [docu](Chan1.md)/[sources](../../Mod64Active/Chan1.cp)		ограниченный буфер даёт производителю забежать вперёд
[ObxChan2](Chan2.md)  [docu](Chan2.md)/[sources](../../Mod64Active/Chan2.cp)		почтовый ящик: отправка не ждёт
[ObxSelect0](Select0.md)  [docu](Select0.md)/[sources](../../Mod64Active/Select0.cp)		выбор с тайм-аутом

События
[ObxEvent0](Event0.md)  [docu](Event0.md)/[sources](../../Mod64Active/Event0.cp)		канал обмена: две задачи меняются значениями за одну синхронизацию
[ObxEvent1](Event1.md)  [docu](Event1.md)/[sources](../../Mod64Active/Event1.cp)		буферизованный канал из встреч на сервере
[ObxEvent2](Event2.md)  [docu](Event2.md)/[sources](../../Mod64Active/Event2.cp)		сервер и отмена клиента через withNack
[ObxEvent3](Event3.md)  [docu](Event3.md)/[sources](../../Mod64Active/Event3.cp)		мультикаст: выбор решает первого получателя, действие — второго
[ObxEvent4](Event4.md)  [docu](Event4.md)/[sources](../../Mod64Active/Event4.cp)		срок, построенный при синхронизации, через Guard
[ObxEvent5](Event5.md)  [docu](Event5.md)/[sources](../../Mod64Active/Event5.cp)		обедающие философы: официант выдаёт две вилки выбором
[ObxProto0](Proto0.md)  [docu](Proto0.md)/[sources](../../Mod64Active/Proto0.cp)		протокол диалога, проверка при каждой отправке
[ObxOnce](Once.md)  [docu](Once.md)/[sources](../../Mod64Active/Once.cp)		однократная переменная
[ObxStm0](Stm0.md)  [docu](Stm0.md)/[sources](../../Mod64Active/Stm0.cp)		транзакция: трап в переводе не теряет денег
[ObxStm1](Stm1.md)  [docu](Stm1.md)/[sources](../../Mod64Active/Stm1.cp)		Retry: ожидание условия над двумя переменными
[ObxStm2](Stm2.md)  [docu](Stm2.md)/[sources](../../Mod64Active/Stm2.cp)		OrElse: оплата с одной карты или с другой
[ObxWork0](Work0.md)  [docu](Work0.md)/[sources](../../Mod64Active/Work0.cp)		блокирующий вызов в рабочей нити
[ObxComputon](Computon.md)  [docu](Computon.md)/[sources](../../Mod64Active/Computon.cp)		компутон в отдельном процессе
[ObxActor12](Actor12.md)  [docu](Actor12.md)/[sources](../../Mod64Active/Actor12.cp)		плотные акторы (опытное): муравьи в пуле вне кучи, устаревший адрес
[ObxActor13](Actor13.md)  [docu](Actor13.md)/[sources](../../Mod64Active/Actor13.cp)		местные акторы без выделений (ActorV): письма-записи вне кучи
[ObxActor14](Actor14.md)  [docu](Actor14.md)/[sources](../../Mod64Active/Actor14.cp)		виртуальные акторы без выделений (ActorVGrain): подъём, выгрузка снимком
[ObxActor15](Actor15.md)  [docu](Actor15.md)/[sources](../../Mod64Active/Actor15.cp)		заказ — виртуальный актор с автоматом в записи: запрос с тайм-аутом, повтор, выгрузка
[ObxActor16](Actor16.md)  [docu](Actor16.md)/[sources](../../Mod64Active/Actor16.cp)		потоки: ActorSeq (pull), ActorRx (push в акторе, время), ActorFlow (спрос), ActorVStream (подписчики), ActorVWindow (окно по ключу)
[ObxAnts](Ants.md)  [docu](Ants.md)/[sources](../../Mod64Active/Ants.cp)		муравьи в кластере: стада — виртуальные акторы, переезд между узлами, миллион муравьёв
[ObxLife](Life.md)  [docu](Life.md)/[sources](../../Mod64Active/Life.cp)		Particle Life: клетка поля — виртуальный актор, соседи обмениваются ореолом и перешедшими частицами письмами; окно ObxLifeView
[ObxCity](City.md)  [docu](City.md)/[sources](../../Mod64Active/City.cp)		Город и эпидемия: места и жители — виртуальные акторы, распорядок — напоминания на модельных часах, суточные окна районов; окно ObxCityView
[ObxBank0](Bank0.md)  [docu](Bank0.md)/[sources](../../Mod64Active/Bank0.cp)		учебник: действие и задача делают одну работу
[ObxBank1](Bank1.md)  [docu](Bank1.md)/[sources](../../Mod64Active/Bank1.cp)		учебник: кассиры, Join, Sleep, отмена, группа
[ObxBank2](Bank2.md)  [docu](Bank2.md)/[sources](../../Mod64Active/Bank2.cp)		учебник: ожидание денег без монитора и с монитором-объектом
[ObxBank3](Bank3.md)  [docu](Bank3.md)/[sources](../../Mod64Active/Bank3.cp)		учебник: тупик на мониторах двух счетов
[ObxBank4](Bank4.md)  [docu](Bank4.md)/[sources](../../Mod64Active/Bank4.cp)		учебник: переводы транзакциями, Retry, OrElse
[ObxBank5](Bank5.md)  [docu](Bank5.md)/[sources](../../Mod64Active/Bank5.cp)		учебник: кассир владеет счетами, заявки через ящик
[ObxBank6](Bank6.md)  [docu](Bank6.md)/[sources](../../Mod64Active/Bank6.cp)		учебник: выбор из заявки, закрытия и тайм-аута; обещание

Хранилище по содержимому
[ObxCas0](Cas0.md)  [docu](Cas0.md)/[sources](../../Mod/Cas0.cp)		блок называется своим хешем: дедупликация
[ObxCas1](Cas1.md)  [docu](Cas1.md)/[sources](../../Mod/Cas1.cp)		нарезка двух почти одинаковых входов по содержимому
[ObxCas2](Cas2.md)  [docu](Cas2.md)/[sources](../../Mod/Cas2.cp)		два автора публикуют наборы изменений, один переносит свой

Хранилище «ключ → значение»
[ObxKv0](Kv0.md)  [docu](Kv0.md)/[sources](../../Mod64Active/Kv0.cp)		хранилище Kv: открыть, записать, прочитать, обойти диапазон
[ObxKv1](Kv1.md)  [docu](Kv1.md)/[sources](../../Mod64Active/Kv1.cp)		журнал событий: дозапись, хвост, снимок читателя
[ObxKv2](Kv2.md)  [docu](Kv2.md)/[sources](../../Mod64Active/Kv2.cp)		перевод между счетами в одной транзакции и отказ Abort

Карта примеров подсистемы Demo
Demo  subsystem  map		переводы известных примеров параллелизма на задачи и каналы (Demo/Docu/Sys-Map)

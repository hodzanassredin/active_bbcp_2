# 0153. Windows: Gl3dTest и Gl3dBench, мир Windows i386 под wine

Статус: принято. Дата: 08.12.2026. Ветка `win4` от `main-obx`. Хвосты ADR 0127 («Не сделано»): `Gl3dTest`/`Gl3dBench` на Windows и i386.

## Решение

**Gl3dTest и Gl3dBench — один текст на обе системы.** `Gl3dBench` переносился без правок (окно, таймер и память — через `Gl3dWin`/`Gl3dMem`).
В `Gl3dTest` платформенной была только `Raw`: тип прямого вызова `glTranslatef` с SHORTREAL (`[ccall]`) и адрес из SDL. Тип вынесен в
`Gl3dGlRaw.PTranslatef` своей платформы (`[ccall]` на Linux, `[ms64]` в `ModWin`), адрес — `Gl3dSdl.GL_GetProcAddress`, который в `ModWin`
теперь есть: `wglGetProcAddress`, затем экспорт `opengl32.dll` (функции 1.1 wgl не отдаёт). Варианта `ModWin/Test.cp` нет — дубля нет.
`Gl3dTest` экспортирует `result-` (`ok`/`fail`/`noWindow`), чтобы тест мог прочесть итог; `Raw` ставит `fail`, если дыра `[ccall]` есть.

**Windows i386 — `tools/test-win32.sh`** (ядро std, цепочка `Mod`, мир `build/BB32WIN`): `DevCompiler` из `dev0Linux`, `DevLinker1.LinkPeExe`,
подсистема PE правится на console, запуск под wine через WoW64 в общем префиксе `.work/wine64`. Что понадобилось:
- модуль запуска `Kernel$+` (с `Kernel+`, как у x64, процесс падал чтением по адресу 4 в коде ядра, `LinkPe` с `Kernel+` — молча выходил);
- подсистему `Win` целиком не обойти (`WinMechanisms` и GUI требуют COM-компилятора), консольному миру хватает `WinApi WinOle` первыми,
  обхода `System Std Text Fig Form Unit`, затем `WinKernel WinEnv WinFiles DevCommanders`, `Cons*` без `ConsCompiler`,
  консольного цикла `WinConsole WinRegistry WinDates WinIntDialog StdTextConv WinIntInit`; обход `Dev` стоит на `DevProfiler__Win` (x64);
- `Win/Mod/Console.cp` писал в OEM — кириллица «??????» (та же ошибка, что x64 до 4deed507): теперь UTF-8 и `SetConsoleOutputCP`.

## Проверка

| Что | Итог | Как |
|---|---|---|
| `Gl3dTest`, `Gl3dBench` собираются для Windows x64 и грузятся | да | зависимости `Gl3d_devWin` в `tools/tests-win.txt`; на базе сборка красная (`Test.cp:98` — нет `GL_GetProcAddress`) |
| `GL_GetProcAddress` без контекста: 1.1 найдена, расширение и неизвестное имя — 0 | да | `Gl3d_devWin.TestGlAddress`; порча «без запаса через экспорт opengl32» краснит |
| `Gl3dTest.Floats/Info/Raw` на живом контексте | нет (wine без экрана: `CreateWindowExW` 1400) | `Gl3d_devWin.TestGl3dTestTools` — SKIP с причиной; с окном проверяет все три |
| Windows i386: Unit_devMain (и кириллица), Dev_devOpenArr, Dev_devPtrInit, System_devHooks, Gl3d_devAudio | 5 из 5 | `tools/test-win32.sh`; на базе: скрипта нет, после его появления красная только кириллица — правка `WinConsole` её чинит |

## Не сделано / для настоящей Windows

- 3D под wine с экраном не проверено: экрана без пользовательского `:0` нет (Xvfb не установлен), с `DISPLAY=:0` wine падал X-ошибкой
  `GLXCreateContext` (ADR 0127). На настоящей Windows x64 нужно: собранный мир (`tools/test-win64.sh --kernel active --build-only`), видеокарта с
  OpenGL 3.3, запуск `UnitRunner.Run Gl3d_devWin` в консоли — `TestWindowGl`, `TestCoreContext`, `TestGl3dTestTools` должны пройти без SKIP;
  `Gl3dBench.Run` — замер вручную (числа в docs/gl3d.md для Linux).
- i386 на настоящей Windows: `build/BB32WIN/blackbox-console.exe` с каталогами `*/Code` — те же пять тестов; GUI i386 (COM-компилятор) не собирался.
- Ядро active на Windows i386 (Tasks, Async, Gl3d `ModWin` — x64-only, `[ms64]`) не начато; Comm, `Dev_devCFloatWin` на i386 не гонялись.
- `tools/test-win32.sh` не входит в `tools/iso.sh`-прогон приёмки (правило приёмки: build64, test, build32, test32, test-win64).

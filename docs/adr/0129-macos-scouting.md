# 0129. macOS: разведка без своих Mac (GitHub Actions, wine, Mach-O)

Статус: принято; разведка сделана, подсистемы macOS нет. Дата: 07.12.2026. Ветка `maccheck` от `main-obx` (89b35abc).

## Задача

Своих Mac нет. Выяснить, что можно проверить на раннерах GitHub Actions: запускается ли на них мир Windows x64 ядра active под wine
(Intel и Apple Silicon через Rosetta 2), как проверять формат Mach-O без запуска, и во что обойдётся своя подсистема macOS x86-64.

## Решение

- `.github/workflows/macos-scout.yml` — только `workflow_dispatch` (Mac-минуты дорогие). Задачи: `world` (ubuntu: база i386 → `tools/bootstrap.sh`
  → `build64.sh --kernel active --console-only` → `test-win64.sh --build-only`; 36 с, мир 15 МБ, в артефакте 4,6 МБ), `linux-wine` (эталон),
  `mac` (матрица `macos-15-intel`, `macos-15`, `macos-26`): `test-win64.sh --run-only` на готовом мире.
- `tools/test-win64.sh`: ключи `--build-only` (без wine) и `--run-only` (без dev0Linux; `BB_RUN_ONLY=1` снимает проверку Dev/Code в `env.sh`),
  заглушка `timeout` через `gtimeout` для macOS. Без ключей поведение прежнее: локально `--run-only` дал 68 из 68 за 7 мин 24 с.
- `tools/macho-check.sh` — проверка Mach-O без запуска (python3, стандартные модули; `llvm-objdump`/`otool` — для сверки): магия, cputype,
  filetype, согласованность команд, сегменты EXECUTE, точка входа, `LC_LOAD_DYLIB /usr/lib/libSystem.B.dylib`, fat. `--selftest` строит образец
  и 4 порчи (без libSystem, чужая магия, обрезка, неверное `ncmds`); принимает и настоящие файлы: `clang hello` на раннерах (x86_64 и arm64, 16–17 команд) прошёл.

## Факты (прогоны 47803021256, 47807210583, 47809488009; репозиторий hodzanassredin/active_bbcp_2)

| Раннер | Железо | Rosetta 2 | wine 11.0 (Gcenx, x86_64) | tests-win.txt |
|---|---|---|---|---|
| `macos-15-intel` (15.7) | i7-8700B | не нужна | `wineboot -u` виснет (>120 с, цикл GDI/uxtheme, `NtGdiCreateBitmap`), потом «could not load kernel32.dll, c0000135» | 0 из 68 |
| `macos-15` (15.8, arm64 M1) | виртуальный | есть сразу: `oahd` запущен, `arch -x86_64` работает до всякой установки; `softwareupdate --install-rosetta` — 3 с, «finished successfully» | работает | 65 из 68, 993 с (job 17,5 мин) |
| `macos-26` (26.7, arm64 M1) | виртуальный | так же | работает | 64 из 68, 1045 с |
| `macos-14` | — | — | «configuration macos-14-arm64-us-default is not supported» | — |
| `macos-13` | — | — | задача не стартует (очередь без конца, 10+ мин) | — |
| `ubuntu-latest`, wine apt | x86_64 | — | работает | 68 из 68, 7 мин 15 с |

Падения под wine на Mac (мир одинаков, на Linux-wine зелёный):
- `System_devOs.TestProcListenOnBusyPortFails` (обе arm): второй `NetListen` на тот же порт вернул дескриптор, а не -3. Семантика bind/SO_REUSEADDR
  у wine поверх сокетов macOS; это различие среды, не ядра.
- `Obx_devWebElm.TestApp` «bread убрана» (обе arm): после `e8 ` и `e6` ожидание `2 left` уже истинно до применения удаления (счётчик был 2),
  гонка теста, которую раскрывает медленный Rosetta; на Linux не воспроизводится. Не чинил.
- `Obx_devTraffic` (обе), `Gl3d_devAudio` (macos-26): таймаут 180 с — Rosetta плюс бенч; тесты проходят по существу.
- `Unit_devCyr.TestFailRu` красный нарочно.
Диагноз по Intel неполный: причина зависания `wineboot` (вероятно, нет сеанса WindowServer у раннера; на arm он есть) не установлена.

macos-14 и macos-13 в GitHub Actions на 07.12.2026 недоступны; Intel — только `macos-15-intel`.

## Рекомендация: своя подсистема macOS x86-64

1. Тест-стенд есть: arm64-раннеры `macos-15`/`macos-26` запускают x86-64 код через Rosetta 2 без установки, так что собственный Mach-O x86-64 можно
   гонять в CI без своих Mac (проверить `clang -arch x86_64 hello`: прошёл, Mach-O x86_64). `macho-check.sh` ловит ошибки формата до запуска.
2. Объём (оценка, по образцу Windows x64): загрузчик Mach-O в компоновщике (`DevLinker1.LinkMachOExe64`: заголовок, `__PAGEZERO/__TEXT/__DATA/__LINKEDIT`,
   LC_MAIN, LC_LOAD_DYLIB libSystem, привязки через dyld opcodes или chained fixups, подпись ad-hoc — на arm64/Rosetta и в новых macOS неподписанный
   Mach-O не запускается) — 1,5–2 тыс. строк CP; ядро: вариант `Kernel` для Darwin на libSystem (mmap, pthread, kqueue вместо epoll, `mach_absolute_time`)
   и `*Files`/`*Os` — по объёму ближе к Linux-вариантам, 3–4 тыс. строк; соглашение вызовов SysV — как на Linux, поэтому `[ccall]` и `Mod64` переиспользуются.
   Cocoa (`NSWindow` через `objc_msgSend`) — отдельно и последним: консоль и сеть без него; окно — 2–3 тыс. строк плюс мосты.
3. Порядок: подпись и загрузчик → консольное ядро и `Unit` в CI на `macos-15` → сеть (kqueue) → Cocoa. Первое, что нужно решить, — подпись ad-hoc
   (`codesign` есть на раннере; свой компоновщик должен писать `LC_CODE_SIGNATURE` сам или вызывать `codesign -s -` после линковки в CI).

## Не сделано

- Причина зависания `wineboot` на `macos-15-intel`; тесты на нём не пройдены.
- Подсистема macOS (код); оценка выше — по аналогии, не по замеру.

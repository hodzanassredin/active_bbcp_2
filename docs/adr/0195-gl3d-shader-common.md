# ADR 0195 — общий `Gl3dShader`: сборка программы шейдеров одним текстом для Linux и Windows

Статус: принято (09.12.2026). Хвост ADR 0127 («Не сделано»: дубль `Glx` и `Compile/BuildProgram`), пункт 54 очереди.

## Контекст

`Gl3d/Mod/Glx.cp` и `Gl3d/ModWin/Glx.cp` повторяли слово в слово `Compile` и `BuildProgram` (≈40 строк): порядок вызовов GL
от платформы не зависит, платформенны только адреса функций (`SDL_GL_GetProcAddress` / `wglGetProcAddress`) и соглашение
вызова (`[ccall]` / `[ms64]`). Правка сборки шейдеров требовала двух одинаковых правок.

## Решение

- Новый модуль `Gl3dShader` (`Gl3d/Mod/Shader.cp`, один файл на обе платформы; каталога `ModWin` у него нет) — `BuildProgram`
  и закрытый `Compile` поверх процедурных переменных `Gl3dGlx`. Из обоих `Gl3dGlx` они удалены; у `Glx` осталась только
  платформенная часть (константы, типы, `Load`).
- Потребители (`Gl3dCity0`, `Gl3dBench`, `Gl3dTest`, `Gl3dSky`, `Gl3dTraffic`) зовут `Shader.BuildProgram`; списки модулей
  в `tools/*.sh`, `tools/tests.txt`, `tools/tests-win.txt` получили `Gl3dShader` после `Gl3dGlx`.
- Новое поведение: без `Gl3dGlx.Load` (`loaded = FALSE`) `BuildProgram` отказывает (FALSE, `prog = 0`, строка в журнал),
  а не зовёт NIL-адреса — раньше это был трап.
- Константы `GL_*` и остальная разница текстов `Glx` (заголовок, `[ccall]`/`[ms64]`, REAL/SHORTREAL у `Uniform*fR`) — не
  дубль: это и есть платформа. Общий текст констант вынести можно только третьим модулем ради ~10 строк — не стоит.

## Проверка

- `Gl3d_devShader.TestNotLoaded` (Linux, `tools/tests.txt`, оба ядра amd64) и `Gl3d_devWin.TestShaderNoContext`
  (wine, `tools/tests-win.txt`, 11 → 12): на базе красные — модуля нет (`file Shader.odc not found`).
- Порчи, которые тест ловит: без проверки `loaded` (`test trapped`); без `prog := 0` (`expected 0, got 7`).
- Рисование с настоящими шейдерами — как раньше `tools/test-gl3d.sh` (нужен экран) и `Gl3d_devWin.TestWindowGl`
  (настоящая Windows).

## Не сделано

- Прогон `Gl3dTest.Info` с настоящим контекстом в этой среде (нет экрана) — сборка программы с контекстом не проверена
  заново; текст тот же, менялся только модуль.

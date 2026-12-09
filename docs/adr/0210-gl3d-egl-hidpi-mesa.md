# ADR 0210: свой EGL Gl3dWin — HiDPI и проверка на AMD/Mesa (п.53, к ADR 0136)

Статус: принято (10.12.2026)

## Контекст

ADR 0136 ввёл свой EGL (`OpenEgl`) для NVIDIA на X11, но HiDPI в нём не включался (scale = 1), а на Mesa путь не проверялся: Mesa
проходит первым способом (SDL+EGL), и свой EGL на ней не исполнялся. Машина: RTX 5070 Ti (экран, 01:00.0), RTX 5060 Ti (10:00.0),
AMD Raphael (79:00.0, radeonsi); экран X11 с `Xft.dpi: 192`.

## Решение

- `GL3D_PATH=sdl-egl|egl|glx` оставляет один способ открытия (`PathOf`; неизвестное — отказ с причиной); `Gl3dWin.path` — каким открыто.
- HiDPI своего EGL: SDL2 на X11 HiDPI не знает, поэтому масштаб считаем сами, как GTK на X11: `GDK_SCALE` (целое), иначе
  `Xft.dpi DIV 96` из `XResourceManagerString` (свой `XOpenDisplay` до окна), от 1 до 4 (`ScaleOf`, `XftDpi`). Окно создаётся
  w·s × h·s пикселей экрана; `width/height` — пиксели, `winWidth/winHeight` — логические (`Logical`), `scale` = s. Мышь — в пикселях экрана.
- Путь SDL+EGL на X11 по-прежнему с масштабом 1 (ограничение SDL2); переключать HiDPI на свой EGL по умолчанию не стали — меняет путь
  для всех Mesa-машин.

## Проверено 10.12.2026 (`tools/test-gl3d-egl.sh`, GL3D_PATH=egl)

| карта | GL_RENDERER | Info | HiDpi |
|---|---|---|---|
| экран (NVIDIA) | NVIDIA GeForce RTX 5070 Ti | ok | ok, масштаб 2 (GDK_SCALE=1 → 1) |
| NVIDIA-G0 (offload) | NVIDIA GeForce RTX 5060 Ti | ok | — |
| Mesa, DRI_PRIME=pci-0000_79_00_0 | AMD Ryzen 9 7900X (radeonsi, raphael_mendocino, LLVM 20.1.2) | ok | ok, масштаб 2 |
| Mesa на 01:00.0 / 10:00.0 | llvmpipe (Mesa NVIDIA не открывает) | ok | ok |

Дефектов на Mesa не нашлось: конфигурация по `EGL_NATIVE_VISUAL_ID`, контекст core 3.3 и совместимости (`Gl3dTest.Floats`),
`Gl3dCity0.Snap` на AMD — кадр верный. Тест `Gl3d_devEgl` (4 теста), порчи 4 красные.

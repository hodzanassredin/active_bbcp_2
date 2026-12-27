# ADR 0136: Gl3d на NVIDIA с X11 — свой EGL вместо отказавшего SDL+EGL

Статус: принято (07.12.2026)

## Контекст

На машине с RTX 5070 Ti (экран), RTX 5060 Ti и AMD iGPU `Gl3dCity0.Run` падал: «SDL: Could not create GLES window surface», «нет окна».
`Gl3dWin` ставит подсказку `SDL_VIDEO_X11_FORCE_EGL=1`, потому что GLX-контекст SDL рядом с GTK4 окна BlackBox не становится
текущим (BadAccess; проверено: `Gl3dTrafficGui` с `FORCE_EGL=0` падает «Could not make GL context current»). С `FORCE_EGL=0` консольное
демо работало, GUI-вариант — нет.

## Причина (измерено)

Гипотеза «EGL берёт не то устройство» не подтвердилась: `eglGetPlatformDisplay(X11)` даёт NVIDIA 5070 Ti, окно X11 — поверхность
создаётся, если у `eglCreateWindowSurface` нет атрибутов (проба на C, все 60 конфигураций, визуалы глубины 24 и 32). SDL 2.30 передаёт
`{EGL_PRESENT_OPAQUE_EXT, 1}` (gdb: attrib-список 0x31DF 1); драйвер NVIDIA 580.196 заявляет `EGL_EXT_present_opaque` на платформе
X11, но возвращает `EGL_BAD_ATTRIBUTE` (0x3004) на любое значение, 0 и 1; через `eglGetDisplay` то же. Подсказка
`SDL_VIDEO_EGL_ALLOW_TRANSPARENCY=1` меняет значение на 0 и не помогает. Mesa-EGL (`__EGL_VENDOR_LIBRARY_FILENAMES=50_mesa.json`)
атрибут принимает, но рисует не на NVIDIA.

## Решение

`Gl3dWin.Open` — три попытки: (1) SDL+EGL как раньше; (2) `OpenEgl`: окно SDL без `SDL_WINDOW_OPENGL`, X11-окно из
`SDL_GetWindowWMInfo`, `eglGetDisplay`, конфигурация с `EGL_NATIVE_VISUAL_ID` визуала по умолчанию, `eglCreateWindowSurface` без
атрибутов, контекст core 3.3 или по умолчанию (совместимости), `eglSwapBuffers`/`eglSwapInterval` через libEGL (`dlsym`, `LinDl`);
адреса функций GL — `SDL_GL_GetProcAddress` после `SDL_GL_LoadLibrary` (SDL при подсказке FORCE_EGL берёт eglGetProcAddress), поэтому
`Gl3dGlx` не менялся; (3) SDL+GLX. Причина каждого отказа — в журнале, итоговая — в `Gl3dWin.error` (как в ModWin). Выбор устройства
не нужен: платформа X11 сама выбирает GPU экрана. Отвергнуто: подмена libEGL через `SDL_VIDEO_EGL_DRIVER` (нужна C-библиотека),
Mesa-EGL по умолчанию (не та карта), откат на GLX без своего EGL (ломает GUI).

## Проверено 07.12.2026 (эта машина, :0)

`Gl3dCity0.Bench` 0,050 мс/кадр, ноль выделений; `Gl3dCity0.Snap` кадры непустые; `tools/test-gl3d.sh`, `test-gl3d-gui.sh`,
`test-city-gui.sh` зелёные; `Gl3dTrafficGui.FastPace` на `GDK_BACKEND=x11` (GTK4 на экране :0, NVIDIA) открывает окно 1280x720.

## Последствия

HiDPI в своём EGL не включается (scale = 1). Модули Gl3d для Windows (ModWin) не затронуты.

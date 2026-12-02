#!/usr/bin/python3 -I
"""Подставляет события в X-дисплей через XTest для tools/test-traffic-input.sh: клик (фокус), W (кейкод 25), правая кнопка с
движением, движение без кнопки, Esc (кейкод 9), F10 (кейкод 76). Аргумент 1 — дисплей (":5"), 2 — "ru" (переключить раскладку Alt+Shift)."""
import ctypes, sys, time
x11=ctypes.CDLL('libX11.so.6'); xt=ctypes.CDLL('libXtst.so.6')
x11.XOpenDisplay.restype=ctypes.c_void_p
d=x11.XOpenDisplay(sys.argv[1].encode())
def key(kc,down): xt.XTestFakeKeyEvent(ctypes.c_void_p(d),kc,down,0); x11.XFlush(ctypes.c_void_p(d))
def btn(b,down): xt.XTestFakeButtonEvent(ctypes.c_void_p(d),b,down,0); x11.XFlush(ctypes.c_void_p(d))
def mv(dx,dy): xt.XTestFakeRelativeMotionEvent(ctypes.c_void_p(d),dx,dy,0); x11.XFlush(ctypes.c_void_p(d))
def sleep(t): time.sleep(t)
layout=sys.argv[2]
if layout=='ru':
    # переключить на вторую группу: Alt+Shift
    key(64,1); key(50,1); key(50,0); key(64,0); sleep(0.5)
x11.XWarpPointer(ctypes.c_void_p(d),0,0,0,0,0,0,0,0) if False else None
sleep(2.5)
mv(300,300); btn(1,1); btn(1,0); sleep(0.5)   # клик: фокус
key(25,1); sleep(1.0); key(25,0); sleep(0.5)  # W (кейкод 25)
btn(3,1); sleep(0.3); mv(60,0); sleep(0.3); mv(60,0); sleep(0.3); btn(3,0); sleep(0.5)  # правая: поворот
mv(50,0); sleep(0.5)                           # без кнопки: не должно поворачивать
key(9,1); key(9,0); sleep(3.0)                 # Esc: не выход
key(76,1); key(76,0)                           # F10 (кейкод 76)
sleep(1)

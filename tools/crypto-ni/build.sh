#!/bin/sh
# Сборка байтов кодовых вставок и сверка: tools/crypto-ni/build.sh (gcc, python3; результаты .o и .bin не хранятся в git).
# Байты на i386 и amd64 должны совпасть (cmp); Python-тесты проверяют amd64-вариант против эталона.
cd "$(dirname "$0")"
for s in ni:ni mont:m mod:d sha:s; do
	src=${s%%:*}; pre=${s##*:}
	gcc -c -x assembler-with-cpp -DM64 $src.S -o ${pre}64.o && gcc -m32 -c -x assembler-with-cpp $src.S -o ${pre}32.o || exit 1
	for m in 64 32; do objcopy -O binary -j .text ${pre}$m.o ${pre}$m.bin; done
	cmp ${pre}64.bin ${pre}32.bin && echo "$src: байты совпадают"
done
python3 tm.py && python3 tmod.py && python3 ts.py

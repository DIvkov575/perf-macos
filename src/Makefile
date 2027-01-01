all: rec images.dylib
rec: rec.c count.h
	clang -O2 -Wno-unused-result rec.c -o rec
images.dylib: images.c
	clang -O2 -dynamiclib images.c -o images.dylib

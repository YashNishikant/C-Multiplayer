CC = gcc
CFLAGS = -g -Wall -std=c99 -fsanitize=address,undefined

all: nimd rawc

nimd: nimd.o network.o 
	$(CC) $(CFLAGS) $^ -o $@

rawc: rawc.o pbuf.o network.o 
	$(CC) $(CFLAGS) -o $@ $^

nimd.o: network.h
network.o: network.h

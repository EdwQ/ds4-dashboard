CC ?= cc
CFLAGS = -O3 -Wall -Wextra -Wno-unused-parameter -Wno-unused-variable
LDFLAGS = -lm

OBJS = main.o ds4_dashboard.o
TARGET = ds4-dashboard

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

main.o: main.c ds4_dashboard.h
	$(CC) $(CFLAGS) -c main.c -o $@

ds4_dashboard.o: ds4_dashboard.c ds4_dashboard.h
	$(CC) $(CFLAGS) -c ds4_dashboard.c -o $@

clean:
	rm -f $(OBJS) $(TARGET)

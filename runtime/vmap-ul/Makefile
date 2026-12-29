# libvmap.a, the user-space runtime. The kernel module that it talks to is
# kernel/drivers/misc/vecmap of this repository.

CXX      := g++
CXXFLAGS := -Wall -Wextra -O2 -std=c++11 -fPIC

all: libvmap.a

vmap.o: vmap.cpp vmap.hpp
	$(CXX) $(CXXFLAGS) -c $< -o $@

libvmap.a: vmap.o
	$(AR) rcs $@ $^

clean:
	rm -f *.o *.a

.PHONY: all clean

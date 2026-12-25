CXX = g++
CXXFLAGS = -std=c++17 -pthread -Wall -Wextra -O2
LDFLAGS = -pthread

all: server client lb

server: server.cpp
	$(CXX) $(CXXFLAGS) -o $@ $< $(LDFLAGS)

client: client.cpp
	$(CXX) $(CXXFLAGS) -o $@ $< $(LDFLAGS)

lb: lb.cpp
	$(CXX) $(CXXFLAGS) -o $@ $< $(LDFLAGS)

clean:
	rm -f server client lb *.o

cleandata:
	rm -rf data downloads pids cfg

.PHONY: all clean cleandata

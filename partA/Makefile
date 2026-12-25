CXX = g++
CXXFLAGS = -std=c++17 -pthread -Wall -Wextra -O2
LDFLAGS = -pthread

# Targets
SERVER = server
CLIENT = client

# Source files
SERVER_SRC = server.cpp
CLIENT_SRC = client.cpp

# Object files
SERVER_OBJ = server.o
CLIENT_OBJ = client.o

# Default target
all: $(SERVER) $(CLIENT)

# Build server
$(SERVER): $(SERVER_OBJ)
	$(CXX) $(LDFLAGS) -o $@ $^

# Build client
$(CLIENT): $(CLIENT_OBJ)
	$(CXX) $(LDFLAGS) -o $@ $^

# Compile object files
$(SERVER_OBJ): $(SERVER_SRC)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(CLIENT_OBJ): $(CLIENT_SRC)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

# Clean
clean:
	rm -f $(SERVER) $(CLIENT) $(SERVER_OBJ) $(CLIENT_OBJ)

# Phony targets
.PHONY: all clean

# Help
help:
	@echo "Targets:"
	@echo "  make        - Build server and client"
	@echo "  make server - Build only server"
	@echo "  make client - Build only client"
	@echo "  make clean  - Remove binaries and object files"

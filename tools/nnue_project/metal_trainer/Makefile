CXX = clang++
CXXFLAGS = -O3 -std=c++17 -mcpu=native -Wall -Wextra -Wno-unused-parameter

all: metal_trainer mix_records

metal_trainer: metal_trainer.mm nnue_metal.metal threats.h
	$(CXX) $(CXXFLAGS) -ObjC++ -fobjc-arc -framework Metal -framework Foundation -pthread metal_trainer.mm -o metal_trainer

mix_records: mix_records.cpp
	$(CXX) $(CXXFLAGS) mix_records.cpp -o mix_records

clean:
	rm -f metal_trainer mix_records eval_audit

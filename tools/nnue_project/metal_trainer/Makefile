CXX = clang++
CXXFLAGS = -O3 -std=c++17 -mcpu=native -Wall -Wextra -Wno-unused-parameter

all: metal_trainer mix_records reorder_neurons

metal_trainer: metal_trainer.mm nnue_metal.metal
	$(CXX) $(CXXFLAGS) -ObjC++ -fobjc-arc -framework Metal -framework Foundation -pthread metal_trainer.mm -o metal_trainer

mix_records: mix_records.cpp
	$(CXX) $(CXXFLAGS) mix_records.cpp -o mix_records

reorder_neurons: reorder_neurons.cpp
	$(CXX) $(CXXFLAGS) reorder_neurons.cpp -o reorder_neurons

clean:
	rm -f metal_trainer mix_records reorder_neurons eval_audit

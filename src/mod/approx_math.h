#pragma once
#include <cstddef>
#include <cstdint>
// rsqrtss / rcpps & co. return an implementation-defined approximation: AMD and Intel CPUs give different low bits.
// The simulation uses them ~600 times, so two PCs with different CPUs could drift apart. In co-op every one of them
// is replaced in memory by exact IEEE maths (sqrt + div), which is identical on every x64 CPU.
namespace gtmf::approx_math {
uint8_t* alloc_near(uint8_t* base, size_t size); // executable memory within reach of a rel32 jump, or nullptr
void apply();   // idempotent; patches each simulation module once it is loaded
void remove();
}

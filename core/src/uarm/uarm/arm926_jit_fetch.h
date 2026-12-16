#pragma once

#include <cstdint>

struct ArmCpu;
struct icache;

const uint32_t* icacheArm926JitFetchLine(struct icache* ic, uint32_t va, bool privileged, bool& filled);
const uint32_t* cpuArm926JitFetchLine(ArmCpu* cpu, uint32_t va, bool& filled);

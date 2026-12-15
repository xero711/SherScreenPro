#pragma once
#include "app/api.h"
namespace sher {
struct EngineLoopbackFixture {
    static Engine make(){return Engine(Engine::FixtureTag{});}
};
}

#pragma once
#include "artifact_plan.h"

namespace stash {
class ArtifactSearch {
public:
    enum class State { Idle, Queued, Solving, Polishing, Optimal, Limited, Stopped, Failed };
    State state = State::Idle;
    float progress = 0;
    int seconds = 5; // zero means no time limit
    uint64_t since = 0;
    bool busy() const { return state==State::Queued || state==State::Solving || state==State::Polishing; }
    void cancel();
    void update(ArtifactPlan&, uint64_t now);
private:
    struct Job;
    std::shared_ptr<Job> job_;
};
}

#ifndef _ExecutionStep_H_
#define _ExecutionStep_H_

#include <chrono>
#include <cstdint>
#include "nlohmann_json.hpp"

using namespace std;
using namespace std::chrono;
using json = nlohmann::json;

class ExecutionStep
{
public:
    system_clock::time_point time;
    float temperature;
    bool extendIfNeeded;
    bool allowBoost;
    bool boil = false;
    uint16_t scheduleStepIndex = 0;
    string name;
    string pumpMode = "manual";
    uint16_t pumpOnSeconds = 300;
    uint16_t pumpOffSeconds = 45;
    bool holdForConfirmation = false;
    string heatingProfile = "auto";
    string timerStartMode = "onTarget";

    json to_json()
    {
        auto seconds = std::chrono::duration_cast<std::chrono::seconds>(this->time.time_since_epoch()).count();

        json jStep;
        jStep["temperature"] = this->temperature;
        jStep["time"] = seconds;
        jStep["extendIfNeeded"] = this->extendIfNeeded;
        jStep["allowBoost"] = this->allowBoost;
        jStep["boil"] = this->boil;
        jStep["scheduleStepIndex"] = this->scheduleStepIndex;
        jStep["name"] = this->name;
        jStep["pumpMode"] = this->pumpMode;
        jStep["pumpOnSeconds"] = this->pumpOnSeconds;
        jStep["pumpOffSeconds"] = this->pumpOffSeconds;
        jStep["holdForConfirmation"] = this->holdForConfirmation;
        jStep["heatingProfile"] = this->heatingProfile;
        jStep["timerStartMode"] = this->timerStartMode;

        return jStep;
    };

protected:
private:
};

#endif /* _ExecutionStep_H_ */
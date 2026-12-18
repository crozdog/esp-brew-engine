#ifndef _MashStep_H_
#define _MashStep_H_

#include "nlohmann_json.hpp"
using namespace std;
using json = nlohmann::json;

class MashStep
{
public:
    uint index;
    string name;
    int temperature;
    int stepTime;
    int time;
    bool extendStepTimeIfNeeded; // if true, we extend the step time untit we reach our temperatue
    bool allowBoost;             // if true, we allow boost mode for this step
    bool boil = false;           // if true, use the boil PID profile and heaters

    json to_json()
    {

        json jStep;
        jStep["index"] = this->index;
        jStep["name"] = this->name;
        jStep["temperature"] = this->temperature;
        jStep["stepTime"] = this->stepTime;
        jStep["time"] = this->time;
        jStep["extendStepTimeIfNeeded"] = this->extendStepTimeIfNeeded;
        jStep["allowBoost"] = this->allowBoost;
        jStep["boil"] = this->boil;

        return jStep;
    }

    void from_json(const json &jsonData, bool defaultBoil = false)
    {
        this->index = jsonData["index"].get<int>();
        this->name = jsonData["name"].get<string>();
        this->temperature = jsonData["temperature"].get<int>();
        this->stepTime = jsonData["stepTime"].get<int>();
        this->time = jsonData["time"].get<int>();
        this->extendStepTimeIfNeeded = jsonData["extendStepTimeIfNeeded"].get<bool>();

        if (jsonData.contains("allowBoost"))
        {
            this->allowBoost = jsonData["allowBoost"].get<bool>();
        }
        else
        {
            this->allowBoost = false;
        }

        if (jsonData.contains("boil") && jsonData["boil"].is_boolean())
        {
            this->boil = jsonData["boil"].get<bool>();
        }
        else
        {
            this->boil = defaultBoil;
        }
    }

protected:
private:
};

#endif
